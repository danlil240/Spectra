// commands_app.cpp — App-level and window command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>

#include "ui/app/ros2_adapter_state.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/figures/figure_manager.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/theme/icons.hpp"
#endif

#ifdef SPECTRA_USE_GLFW
    #include "render/vulkan/window_context.hpp"
    #include "ui/window/window_manager.hpp"
#endif

#ifdef SPECTRA_USE_ROS2
    #if defined(__unix__) || defined(__APPLE__)
        #include <sys/types.h>
        #include <unistd.h>
    #endif
    #include <cstdlib>
    #include <thread>
#endif

// Help command needs process-launch primitives on every platform.
#ifdef SPECTRA_USE_IMGUI
    #ifdef __unix__
        #include <sys/types.h>
        #include <unistd.h>
    #endif
    #include <cstdlib>
    #include <thread>
#endif

#include <algorithm>
#include <string>

namespace spectra
{

#if defined(SPECTRA_USE_IMGUI) && defined(__unix__)
namespace
{

void sanitize_help_launcher_child_environment()
{
    constexpr const char* vars_to_unset[] = {"LD_LIBRARY_PATH",
                                             "LD_PRELOAD",
                                             "GIO_EXTRA_MODULES",
                                             "GIO_MODULE_DIR",
                                             "GTK_PATH",
                                             "GTK_EXE_PREFIX",
                                             "GTK_DATA_PREFIX",
                                             "GSETTINGS_SCHEMA_DIR",
                                             "GI_TYPELIB_PATH",
                                             "SNAP",
                                             "SNAP_NAME",
                                             "SNAP_REVISION",
                                             "SNAP_ARCH",
                                             "SNAP_INSTANCE_NAME",
                                             "SNAP_USER_DATA",
                                             "SNAP_USER_COMMON",
                                             "SNAP_LIBRARY_PATH"};

    for (const char* var : vars_to_unset)
    {
        unsetenv(var);
    }

    setenv("XDG_DATA_DIRS", "/usr/local/share:/usr/share", 1);
}

}   // namespace
#endif

std::vector<CommandDescriptor> make_app_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& ui_ctx      = ctx.ui_ctx;
    auto& cmd_palette = ui_ctx.cmd_palette;

    cmds.push_back({"app.command_palette",
                    "Command Palette",
                    "Ctrl+K",
                    "App",
                    static_cast<uint16_t>(ui::Icon::Search),
                    [&]() { cmd_palette.toggle(); }});

    // One Esc undoes one level, innermost first:
    //   1. the gesture in progress (box zoom / ROI / select drag, measurement
    //      being placed, annotation drag or pending annotation);
    //   2. the command palette, the shortcut sheet, or an ImGui popup / menu;
    //   3. finished tool results left on screen (measurement, ROI selection);
    //   4. the series selection;
    //   5. the active tool, back to Pan.
    // Only a series selection counts in step 4: the Inspector keeps a figure,
    // axes or series-browser context selected while it is open, and Esc can't
    // clear that, so it must not stop Esc from reaching step 5.
    cmds.push_back({"app.cancel",
                    "Cancel / Close",
                    "Escape",
                    "App",
                    0,
                    [&]()
                    {
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                        if (ui_ctx.input_handler.cancel_active_gesture())
                            return;
    #endif
                        if (cmd_palette.is_open())
                        {
                            cmd_palette.close();
                            return;
                        }
                        if (ui_ctx.imgui_ui && ui_ctx.imgui_ui->is_shortcut_sheet_open())
                        {
                            ui_ctx.imgui_ui->set_shortcut_sheet_open(false);
                            return;
                        }
                        if (ImGui::GetCurrentContext())
                        {
                            ImGuiContext& g = *ImGui::GetCurrentContext();
                            // A modal handles Esc itself (Settings closes; a
                            // confirm prompt wants an answer).
                            if (ImGui::GetTopMostPopupModal() != nullptr)
                                return;
                            // Text being typed: ImGui reverts and leaves the field.
                            if (ImGui::IsAnyItemActive())
                                return;
                            // Innermost popup: colour popover, combo list, menu.
                            if (g.OpenPopupStack.Size > 0)
                            {
                                ImGui::ClosePopupToLevel(g.OpenPopupStack.Size - 1, true);
                                return;
                            }
                        }
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                        if (ui_ctx.input_handler.dismiss_tool_results())
                            return;
    #endif
                        if (ui_ctx.imgui_ui && ui_ctx.imgui_ui->is_initialized()
                            && ui_ctx.imgui_ui->selection_context().type
                                   == ui::SelectionType::Series)
                        {
                            ui_ctx.imgui_ui->deselect_series();
                            return;
                        }
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                        if (ui_ctx.input_handler.tool_mode() != ToolMode::Pan)
                        {
                            ui_ctx.input_handler.set_tool_mode(ToolMode::Pan);
                            if (ui_ctx.imgui_ui)
                                ui_ctx.imgui_ui->set_interaction_mode(ToolMode::Pan);
                        }
    #endif
                    }});

    // File > Exit. Closes every window this process owns through the same
    // deferred path as the title-bar close button (WindowManager::request_quit),
    // so figures are torn down and the main loop ends once no window is left.
    // No window closes until every unsaved-changes prompt is answered.
    // Without a window manager (single-window runtime) the session stops instead.
    {
        SessionRuntime* session = ctx.session;
    #ifdef SPECTRA_USE_GLFW
        WindowManager* quit_window_mgr = ctx.window_mgr;
    #else
        void* quit_window_mgr = nullptr;
    #endif
        cmds.push_back({"app.quit",
                        "Exit",
                        "Ctrl+Q",
                        "App",
                        static_cast<uint16_t>(ui::Icon::Close),
                        [session, quit_window_mgr]()
                        {
    #ifdef SPECTRA_USE_GLFW
                            if (quit_window_mgr && !quit_window_mgr->windows().empty())
                            {
                                quit_window_mgr->request_quit();
                                return;
                            }
    #else
                            (void)quit_window_mgr;
    #endif
                            if (session)
                                session->request_exit();
                        }});
    }

    #ifdef SPECTRA_USE_GLFW
    {
        auto& registry         = ctx.registry;
        auto& active_figure_id = *ctx.active_figure_id;
        auto& fig_mgr          = *ui_ctx.fig_mgr;
        auto* window_mgr       = ctx.window_mgr;

        cmds.push_back({"app.new_window",
                        "New Window",
                        "Ctrl+Shift+N",
                        "App",
                        static_cast<uint16_t>(ui::Icon::Plus),
                        [&, window_mgr]()
                        {
                            if (!window_mgr)
                                return;
                            // A new, empty figure in a new window (like a new
                            // window anywhere else); a copy of a figure is
                            // Duplicate in the tab menu.
                            const FigureId source_id = active_figure_id;
                            const Figure*  source    = registry.get(source_id);
                            const uint32_t w = source && source->width() ? source->width() : 800;
                            const uint32_t h = source && source->height() ? source->height() : 600;
                            FigureId       new_id = fig_mgr.create_figure();
                            if (new_id == INVALID_FIGURE_ID)
                                return;
                            std::string win_title = fig_mgr.get_title(new_id);
                            // Remove the new figure from the source FigureManager before handing
                            // it to the new window so the two windows never co-own one figure.
                            FigureState state = fig_mgr.remove_figure(new_id);
                            // create_figure() switched to the new figure and removing
                            // it activated the last tab, often a hidden one: this
                            // window keeps showing the figure it showed.
                            if (source_id != INVALID_FIGURE_ID)
                                fig_mgr.switch_to(source_id);
                            auto* new_wctx =
                                window_mgr->create_window_with_ui(w, h, win_title, new_id);
                            if (new_wctx && new_wctx->ui_ctx && new_wctx->ui_ctx->fig_mgr)
                            {
                                auto* new_fm          = new_wctx->ui_ctx->fig_mgr;
                                new_fm->state(new_id) = std::move(state);
                            }
                        }});

        // File > Close Window: closes this window and its figures (asking
        // about unsaved changes first), like its title-bar close button.  The
        // other windows stay open; closing the last one ends the app.
        cmds.push_back({"app.close_window",
                        "Close Window",
                        "Ctrl+Shift+W",
                        "App",
                        static_cast<uint16_t>(ui::Icon::Close),
                        [window_mgr, ui = &ui_ctx]()
                        {
                            if (!window_mgr)
                                return;
                            if (WindowContext* wctx = window_mgr->find_window_for(ui))
                                window_mgr->request_close(wctx->id);
                        }});

        cmds.push_back(
            {"figure.move_to_window",
             "Move Figure to Window",
             "Ctrl+Shift+M",
             "App",
             static_cast<uint16_t>(ui::Icon::Plus),
             [&, window_mgr]()
             {
                 if (fig_mgr.count() <= 1)
                 {
                     ui_ctx.toasts.info_replacing("figure.move_to_window",
                                                  "Nothing to move",
                                                  "This is the window's only figure; a window "
                                                  "keeps at least one");
                     return;
                 }
                 if (!window_mgr || window_mgr->windows().empty())
                     return;
                 auto* src_wctx = window_mgr->focused_window();
                 if (!src_wctx)
                     src_wctx = window_mgr->windows()[0];

                 FigureId fig_id = active_figure_id;
                 if (fig_id == INVALID_FIGURE_ID)
                     return;

                 WindowContext* target = nullptr;
                 for (auto* wctx : window_mgr->windows())
                 {
                     if (wctx != src_wctx && !wctx->is_preview && !wctx->is_panel && wctx->ui_ctx
                         && wctx->ui_ctx->fig_mgr)
                     {
                         target = wctx;
                         break;
                     }
                 }

                 if (target)
                 {
                     window_mgr->move_figure(fig_id, src_wctx->id, target->id);
                 }
                 else
                 {
                     Figure*     fig   = registry.get(fig_id);
                     uint32_t    w     = fig ? fig->width() : 800;
                     uint32_t    h     = fig ? fig->height() : 600;
                     std::string title = fig_mgr.get_title(fig_id);

                     FigureState state = fig_mgr.remove_figure(fig_id);

                     auto& pf = src_wctx->assigned_figures;
                     pf.erase(std::remove(pf.begin(), pf.end(), fig_id), pf.end());
                     if (src_wctx->active_figure_id == fig_id)
                         src_wctx->active_figure_id = pf.empty() ? INVALID_FIGURE_ID : pf.front();

                     auto* new_wctx = window_mgr->create_window_with_ui(w, h, title, fig_id);
                     if (new_wctx && new_wctx->ui_ctx && new_wctx->ui_ctx->fig_mgr)
                     {
                         auto* new_fm              = new_wctx->ui_ctx->fig_mgr;
                         new_fm->state(fig_id)     = std::move(state);
                         std::string correct_title = new_fm->get_title(fig_id);
                         if (new_fm->tab_bar())
                             new_fm->tab_bar()->set_tab_title(0, correct_title);
                     }
                 }
             }});
    }
    #endif   // SPECTRA_USE_GLFW

    // ─── ROS2 Adapter command ────────────────────────────────────────────
    #ifdef SPECTRA_USE_ROS2
    cmds.push_back(
        {"tools.ros2_adapter",
         "ROS2 Adapter",
         "",
         "Tools",
         static_cast<uint16_t>(ui::Icon::Wrench),
         []()
         {
        #if defined(__unix__) || defined(__APPLE__)
             pid_t pid = fork();
             if (pid == 0)
             {
                 execlp("spectra-ros", "spectra-ros", static_cast<char*>(nullptr));
                 _exit(127);
             }
             else if (pid > 0)
             {
                 SPECTRA_LOG_INFO("ros2_adapter",
                                  "Launched spectra-ros (pid=" + std::to_string(pid) + ")");
             }
             else
             {
                 SPECTRA_LOG_ERROR("ros2_adapter", "fork() failed — cannot launch spectra-ros");
                 spectra::ros2_adapter_set_error("Failed to fork() a child process.\n"
                                                 "Cannot launch spectra-ros.");
             }
        #elif defined(_WIN32)
             std::thread([]() { std::system("start spectra-ros"); }).detach();
        #else
             SPECTRA_LOG_ERROR("ros2_adapter", "Launching spectra-ros is not supported here");
             spectra::ros2_adapter_set_error("Launching spectra-ros is not supported on this "
                                             "platform.");
        #endif
         }});
    #endif   // SPECTRA_USE_ROS2

    // ─── Help: the in-app shortcut sheet (F1, and ? bound in the shortcut
    // manager), which links to the online documentation ──────────────────
    cmds.push_back({"help.shortcuts",
                    "Keyboard Shortcuts and Mouse Gestures",
                    "F1",
                    "App",
                    static_cast<uint16_t>(ui::Icon::Help),
                    [&]()
                    {
                        if (ui_ctx.imgui_ui)
                            ui_ctx.imgui_ui->set_shortcut_sheet_open(
                                !ui_ctx.imgui_ui->is_shortcut_sheet_open());
                    }});

    // ─── Help: open documentation in the system browser ─────────────────
    cmds.push_back(
        {"help.show",
         "Online Documentation",
         "",
         "App",
         static_cast<uint16_t>(ui::Icon::Help),
         []()
         {
             constexpr const char* url = "https://danlil240.github.io/Spectra/index.html";
    #if defined(_WIN32)
             std::thread([url]()
                         { std::system((std::string("start \"\" \"") + url + "\"").c_str()); })
                 .detach();
    #elif defined(__APPLE__)
             std::thread([url]() { std::system((std::string("open \"") + url + "\"").c_str()); })
                 .detach();
    #elif defined(__unix__)
             pid_t pid = fork();
             if (pid == 0)
             {
                 sanitize_help_launcher_child_environment();
                 execlp("xdg-open", "xdg-open", url, static_cast<char*>(nullptr));
                 _exit(127);
             }
             else if (pid < 0)
             {
                 SPECTRA_LOG_ERROR("help", "fork() failed — cannot open browser");
             }
    #else
             SPECTRA_LOG_WARN("help",
                              std::string("Opening a browser is not supported on this platform; "
                                          "see ")
                                  + url);
             return;
    #endif
             SPECTRA_LOG_INFO("help", std::string("Opening documentation: ") + url);
         }});

    // ─── Help > About Spectra (spectra-px4 and spectra-ros name themselves) ─
    cmds.push_back({"help.about",
                    "About Spectra",
                    "",
                    "App",
                    static_cast<uint16_t>(ui::Icon::Info),
                    [&]()
                    {
                        if (ui_ctx.imgui_ui)
                            ui_ctx.imgui_ui->show_about("Spectra",
                                                        "GPU-accelerated plotting of data files, "
                                                        "logs and live streams");
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
