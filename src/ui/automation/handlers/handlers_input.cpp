// handlers_input.cpp — mouse, keyboard, scroll, text input handlers.

#include "../automation_handler.hpp"
#include "../automation_json.hpp"
#include "../automation_server.hpp"

#include <algorithm>
#include <format>

#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include <spectra/app.hpp>

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/input/input.hpp"
#endif
#ifdef SPECTRA_USE_GLFW
    #include <GLFW/glfw3.h>
#endif
#ifdef SPECTRA_USE_SDL3
    #include <SDL3/SDL.h>
#endif

#ifdef SPECTRA_USE_IMGUI
    #include "../automation_imgui_input.hpp"
    #include "imgui.h"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/ui_interaction_log.hpp"
#endif

namespace spectra
{

namespace
{
// Injected input must wake an idle window like real input does; otherwise it
// is only seen on the next frame something else asks for.
void wake_renderer(App* app, const char* reason)
{
    if (app)
    {
        if (auto* sess = app->session())
            sess->redraw_tracker().mark_dirty(reason);
    }
}

// Whether a click at (x, y) belongs to the UI (an open menu or popup, a panel,
// a modal, the command palette, the chrome around the plot) rather than the
// plot: the routing WindowManager::glfw_mouse_button_callback applies to real
// clicks.  An injected click jumps the pointer there without the frames a
// real pointer spends hovering, so ImGui's own hover state is stale and the
// point is hit-tested directly.
bool ui_owns_click(WindowUIContext* ui_ctx, double x, double y)
{
#ifdef SPECTRA_USE_IMGUI
    if (ui_ctx->cmd_palette.is_open())
        return true;
    if (!ui_ctx->imgui_ui || ui_ctx->input_handler.is_any_drag_active())
        return false;
    automation::ScopedImGuiContext scope(ui_ctx);
    if (!scope.active())
        return false;
    return ui_ctx->imgui_ui->wants_capture_mouse_at(static_cast<float>(x), static_cast<float>(y));
#else
    (void)ui_ctx;
    (void)x;
    (void)y;
    return false;
#endif
}

// A position in the window.
constexpr ParamSpec coordinate(const char* name)
{
    return {.name = name, .kind = ParamKind::Number, .required = true, .min = -1e6, .max = 1e6};
}

// The mouse buttons that ImGui knows.
constexpr ParamSpec kButton{.name     = "button",
                            .kind     = ParamKind::Int,
                            .required = false,
                            .min      = 0,
                            .max      = 4};
constexpr ParamSpec kModifiers{.name = "modifiers", .kind = ParamKind::Int, .required = false};
constexpr ParamSpec kSteps{.name     = "steps",
                           .kind     = ParamKind::Int,
                           .required = false,
                           .min      = 1,
                           .max      = 1000};
constexpr ParamSpec kScrollX{.name     = "dx",
                             .kind     = ParamKind::Number,
                             .required = false,
                             .min      = -1000,
                             .max      = 1000};
constexpr ParamSpec kScrollY{.name     = "dy",
                             .kind     = ParamKind::Number,
                             .required = false,
                             .min      = -1000,
                             .max      = 1000};
}   // namespace

std::vector<AutomationHandlerEntry> make_input_handlers()
{
    using Ctx                                     = AutomationContextFlag;
    const Ctx                           kWindowUi = Ctx::UiContext | Ctx::Windowing;
    std::vector<AutomationHandlerEntry> entries;

    entries.push_back(automation_handler(
        "mouse_move",
        "Move the mouse cursor to the specified position.",
        kWindowUi,
        {coordinate("x"), coordinate("y")},
        [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
        {
            double x = json_get_number(req.params_json, "x");
            double y = json_get_number(req.params_json, "y");
#ifdef SPECTRA_USE_IMGUI
            if (ui_ctx->imgui_ui)
            {
                ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
                ImGuiContext* win_ctx  = ui_ctx->imgui_ui->imgui_context();
                if (win_ctx)
                    ImGui::SetCurrentContext(win_ctx);
                ImGui::GetIO().AddMousePosEvent(static_cast<float>(x), static_cast<float>(y));
                if (win_ctx && prev_ctx != win_ctx)
                    ImGui::SetCurrentContext(prev_ctx);
            }
#endif
            ui_ctx->input_handler.on_mouse_move(x, y);
            wake_renderer(app, "mouse_move");
            req.response_json = json_ok(req.id);
        }));

    entries.push_back(
        automation_handler("mouse_click",
                           "Click at the specified position.",
                           kWindowUi,
                           {coordinate("x"), coordinate("y"), kButton, kModifiers},
                           [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
                           {
                               double x   = json_get_number(req.params_json, "x");
                               double y   = json_get_number(req.params_json, "y");
                               int    btn = json_get_int(req.params_json, "button", 0);
                               int    mod = json_get_int(req.params_json, "modifiers", 0);
#ifdef SPECTRA_USE_GLFW
                               if (auto* win = static_cast<GLFWwindow*>(ui_ctx->glfw_window))
                                   glfwSetCursorPos(win, x, y);
#elif defined(SPECTRA_USE_SDL3)
            if (auto* win = static_cast<SDL_Window*>(ui_ctx->glfw_window))
                SDL_WarpMouseInWindow(win, static_cast<float>(x), static_cast<float>(y));
#endif
                               const bool ui_click = ui_owns_click(ui_ctx, x, y);
#ifdef SPECTRA_USE_IMGUI
                               automation::inject_mouse_click(ui_ctx, x, y, btn);
#endif
                               // Like a real click: the press goes to the plot
                               // only when the UI does not own the point; the
                               // release always does (it ends any plot gesture).
                               if (!ui_click)
                                   ui_ctx->input_handler.on_mouse_button(btn, 1, mod, x, y);
                               ui_ctx->input_handler.on_mouse_button(btn, 0, mod, x, y);
                               ui::log_ui_action("mcp_click",
                                                 std::to_string(btn),
                                                 "ok",
                                                 std::format("x={:.0f} y={:.0f}", x, y));
                               wake_renderer(app, "mouse_click");
                               if (automation::tab_drag_active(ui_ctx))
                                   automation::cancel_tab_drag_capture(ui_ctx);
                               req.response_json = json_ok(req.id);
                           }));

    entries.push_back(
        automation_handler("mouse_drag",
                           "Drag the mouse from one position to another.",
                           kWindowUi,
                           {coordinate("x1"),
                            coordinate("y1"),
                            coordinate("x2"),
                            coordinate("y2"),
                            kButton,
                            kModifiers,
                            kSteps},
                           [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
                           {
                               double x1    = json_get_number(req.params_json, "x1");
                               double y1    = json_get_number(req.params_json, "y1");
                               double x2    = json_get_number(req.params_json, "x2");
                               double y2    = json_get_number(req.params_json, "y2");
                               int    btn   = json_get_int(req.params_json, "button", 0);
                               int    mod   = json_get_int(req.params_json, "modifiers", 0);
                               int    steps = json_get_int(req.params_json, "steps", 10);
                               if (steps < 2)
                                   steps = 2;

                               ui_ctx->input_handler.on_mouse_move(x1, y1);
                               ui_ctx->input_handler.on_mouse_button(btn, 1, mod, x1, y1);
                               for (int i = 1; i <= steps; ++i)
                               {
                                   double t  = static_cast<double>(i) / steps;
                                   double mx = x1 + (x2 - x1) * t;
                                   double my = y1 + (y2 - y1) * t;
                                   ui_ctx->input_handler.on_mouse_move(mx, my);
                               }
                               ui_ctx->input_handler.on_mouse_button(btn, 0, mod, x2, y2);
                               if (automation::tab_drag_active(ui_ctx))
                                   automation::cancel_tab_drag_capture(ui_ctx);
                               wake_renderer(app, "mouse_drag");
                               req.response_json = json_ok(req.id);
                           }));

    entries.push_back(
        automation_handler("scroll",
                           "Scroll at the specified position.",
                           kWindowUi,
                           {coordinate("x"), coordinate("y"), kScrollX, kScrollY},
                           [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
                           {
                               double x  = json_get_number(req.params_json, "x");
                               double y  = json_get_number(req.params_json, "y");
                               double dx = json_get_number(req.params_json, "dx", 0.0);
                               double dy = json_get_number(req.params_json, "dy", 1.0);
                               // Like a real wheel: over a menu or panel it
                               // goes to the UI only, not also to the plot.
                               const bool ui_scroll = ui_owns_click(ui_ctx, x, y);
#ifdef SPECTRA_USE_IMGUI
                               automation::inject_scroll(ui_ctx, x, y, dx, dy);
#endif
                               if (!ui_scroll)
                                   ui_ctx->input_handler.on_scroll(dx, dy, x, y);
                               wake_renderer(app, "scroll");
                               req.response_json = json_ok(req.id);
                           }));

    entries.push_back(
        automation_handler("key_press",
                           "Press and release a keyboard key.",
                           kWindowUi,
                           {{.name = "key", .kind = ParamKind::Int, .required = true}, kModifiers},
                           [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
                           {
                               int key = json_get_int(req.params_json, "key");
                               int mod = json_get_int(req.params_json, "modifiers", 0);
#ifdef SPECTRA_USE_IMGUI
                               automation::inject_key(ui_ctx, key, mod);
#endif
                               ui_ctx->input_handler.on_key(key, 1, mod);
                               ui_ctx->input_handler.on_key(key, 0, mod);
                               wake_renderer(app, "key_press");
                               req.response_json = json_ok(req.id);
                           }));

    entries.push_back(automation_handler(
        "text_input",
        "Inject text into the active ImGui text field.",
        Ctx::ImGui,
        {{.name = "text", .kind = ParamKind::String, .required = true}},
        [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
        {
#ifdef SPECTRA_USE_IMGUI
            std::string text = json_get_string(req.params_json, "text");
            // Into the window's own ImGui context, like mouse_move.
            ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
            ImGuiContext* win_ctx =
                ui_ctx && ui_ctx->imgui_ui ? ui_ctx->imgui_ui->imgui_context() : nullptr;
            if (win_ctx)
                ImGui::SetCurrentContext(win_ctx);
            if (ImGui::GetCurrentContext())
            {
                ImGui::GetIO().AddInputCharactersUTF8(text.c_str());
            }
            if (win_ctx && prev_ctx != win_ctx)
                ImGui::SetCurrentContext(prev_ctx);
            wake_renderer(app, "text_input");
            // Characters, not bytes: those that start one.
            const auto chars =
                std::count_if(text.begin(), text.end(), [](char c) { return (c & 0xC0) != 0x80; });
            req.response_json = json_ok(req.id, "{\"chars\":" + std::to_string(chars) + "}");
#else
            (void)app;
            (void)ui_ctx;
            req.response_json = json_error(req.id, "ImGui not available");
#endif
        }));

    entries.push_back(
        automation_handler("double_click",
                           "Double-click at the specified position.",
                           kWindowUi,
                           {coordinate("x"), coordinate("y"), kButton, kModifiers},
                           [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
                           {
                               double x   = json_get_number(req.params_json, "x");
                               double y   = json_get_number(req.params_json, "y");
                               int    btn = json_get_int(req.params_json, "button", 0);
                               int    mod = json_get_int(req.params_json, "modifiers", 0);
                               if (!ui_owns_click(ui_ctx, x, y))
                               {
                                   ui_ctx->input_handler.on_mouse_button(btn, 1, mod, x, y);
                                   ui_ctx->input_handler.on_mouse_button(btn, 0, mod, x, y);
                                   ui_ctx->input_handler.on_mouse_button(btn, 1, mod, x, y);
                                   ui_ctx->input_handler.on_mouse_button(btn, 0, mod, x, y);
                               }
                               wake_renderer(app, "double_click");
                               req.response_json = json_ok(req.id);
                           }));

    return entries;
}

}   // namespace spectra
