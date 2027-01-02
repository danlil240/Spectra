// Welcome screen (no figure open): the command palette opened with Ctrl+K /
// Tools > Command Palette is drawn, and the no-shell menus come from the shared
// menu model (issue #107). Needs a Vulkan device for ImGuiIntegration.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/figure_registry.hpp>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "render/renderer.hpp"
    #include "render/vulkan/vk_backend.hpp"
    #include "table_file_makers.hpp"
    #include "ui/animation/timeline_editor.hpp"
    #include "ui/commands/command_palette.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/app/window_ui_context_builder.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/series_clipboard.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data/csv_plot.hpp"
    #include "ui/data_sidebar/data_sidebar.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/docking/dock_system.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/input/input.hpp"
    #include "ui/native_dialog_policy.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/workspace/document_session.hpp"
    #include "ui/workspace/workspace_document.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/theme/theme.hpp"

using namespace spectra;

TEST(UiShellWelcomeGpu, CommandPaletteDrawsWithoutAFigure)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        CommandRegistry reg;
        bool            ran = false;
        reg.register_command("test.cmd", "Test Command", [&]() { ran = true; });
        CommandPalette palette;
        palette.set_command_registry(&reg);

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_command_registry(&reg);
        ui.set_command_palette(&palette);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        palette.open();   // what Ctrl+K (app.command_palette) does
        for (int frame = 0; frame < 2; ++frame)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_empty_ui();

            ImGuiWindow* w = ImGui::FindWindowByName("##command_palette");
            ASSERT_NE(w, nullptr) << "palette window was not drawn on the welcome screen";
            EXPECT_TRUE(w->Active);
            ImGui::EndFrame();
        }
        EXPECT_FALSE(ran);

        // No app shell is bound here: the menus came from the shared model.
        const auto names = ui.fallback_menu_bar().menu_names();
        ASSERT_FALSE(names.empty());
        EXPECT_EQ(names.front(), "File");
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// "Help", the last button of the tool bar, was cut off in windows without an app shell (those
// of the embed API): the buttons were scaled for one less.
TEST(UiShellWelcomeGpu, AllButtonsOfTheFallbackToolBarFit)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1000, 700));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure figure;
        figure.subplot(1, 1, 1);
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1000, 700));
        for (int frame = 0; frame < 3; ++frame)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 1000.0f;
            fi.display_h = 700.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(figure);
            ImGui::EndFrame();
        }
        const ImGuiWindow* rail = ImGui::FindWindowByName("##navrail");
        ASSERT_NE(rail, nullptr);
        EXPECT_GT(rail->ContentSize.y, 0.0f);
        EXPECT_LE(rail->ScrollMax.y, 1.0f);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

namespace
{

// The corners of the letters, icons and pictures in the windows whose name starts
// with `window` (null: the background): every four vertices that show an upright
// part of a texture.  A larger rounded frame has more corners, so frames are left out.
// From the window's corner if `from_window`: a dialog stays where it opened.
std::vector<ImVec2> picture_corners(const char* window, bool from_window = false)
{
    std::vector<const ImDrawList*> lists;
    ImVec2                         origin;
    if (!window)
        lists.push_back(ImGui::GetBackgroundDrawList(ImGui::GetMainViewport()));
    else
        for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && !w->Hidden && std::string_view(w->Name).starts_with(window))
            {
                lists.push_back(w->DrawList);
                if (from_window)
                    origin = w->Pos;
            }
    std::vector<ImVec2> out;
    for (const ImDrawList* drawn : lists)
    {
        for (int v = 0; v + 3 < drawn->VtxBuffer.Size;)
        {
            const ImDrawVert* q       = &drawn->VtxBuffer[v];
            const bool        picture = q[0].uv.x == q[3].uv.x && q[1].uv.x == q[2].uv.x
                                 && q[0].uv.x != q[1].uv.x && q[0].uv.y == q[1].uv.y
                                 && q[2].uv.y == q[3].uv.y && q[0].uv.y != q[3].uv.y;
            for (int corner = 0; picture && corner < 4; ++corner)
                out.emplace_back(q[corner].pos.x - origin.x, q[corner].pos.y - origin.y);
            v += picture ? 4 : 1;
        }
    }
    return out;
}

// Compares windows of 800 x 600 on displays at 100 % and 200 %.
struct ScaledWindows
{
    ImGuiIntegration& ui;
    Figure*           figure = nullptr;   // null: the start page
    const char*       menu   = nullptr;   // opened with a click
    bool              dialog = false;     // measured from its own corner

    std::vector<ImVec2> corners(const char* window, float scale) const
    {
        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w = 800.0f * scale;
        fi.display_h = 600.0f * scale;
        std::vector<ImVec2> out;
        const auto          frame = [&]()
        {
            ui.new_frame_headless(fi);
            if (figure)
            {
                ui.build_ui(*figure);
                const Rect canvas = ui.get_layout_manager().canvas_rect();
                for (const auto& axes : figure->axes())
                    axes->set_viewport(canvas);
            }
            else
                ui.build_empty_ui();
            out = picture_corners(window, dialog);
            ImGui::EndFrame();
        };
        ui.set_display_scale(scale);
        for (int i = 0; i < 4; ++i)
            frame();
        Rect button;
        if (menu && ui.menu_button_rect(menu, button))
        {
            fi.mouse_x = button.x + button.w * 0.5f;
            fi.mouse_y = button.y + button.h * 0.5f;
            frame();
            fi.mouse_down[0] = true;
            frame();
            fi.mouse_down[0] = false;
            for (int i = 0; i < 3; ++i)
                frame();
            const std::vector<ImVec2> open = out;
            ImGui::ClosePopupsExceptModals();
            ui.dismiss_automation_capture();
            return open;
        }
        return out;
    }

    // Compares what is left of `right`, a fraction of the width.
    void expect_doubled(const char* window, float right = 1.0f) const
    {
        SCOPED_TRACE(window ? window : "background");
        auto at_1 = corners(window, 1.0f);
        auto at_2 = corners(window, 2.0f);
        std::erase_if(at_1, [&](const ImVec2& p) { return p.x > right * 800.0f; });
        std::erase_if(at_2, [&](const ImVec2& p) { return p.x > right * 1600.0f; });
        ASSERT_FALSE(at_1.empty());
        ASSERT_EQ(at_1.size(), at_2.size()) << "another text, or a text cut off";
        ImVec2 off;
        for (size_t i = 0; i < at_1.size(); ++i)
        {
            off.x = std::max(off.x, std::abs(at_2[i].x - 2.0f * at_1[i].x));
            off.y = std::max(off.y, std::abs(at_2[i].y - 2.0f * at_1[i].y));
        }
        // Letters are spaced for the size they are drawn at, so the ends of a long
        // text are a few pixels off.
        EXPECT_LE(off.x, 20.0f);
        EXPECT_LE(off.y, 4.0f);
    }
};

}   // namespace

// On a display at 200 % the start page is the one at 100 % with twice the
// pixels: small texts, icons and logo too.
TEST(UiShellWelcomeGpu, TheStartPageHasTheScaleOfTheDisplay)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure           empty(FigureConfig{.width = 800, .height = 600});
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));

        const ScaledWindows page{.ui = ui};
        page.expect_doubled(nullptr);   // logo, title, hints and version
        page.expect_doubled("##welcome_start");
        page.expect_doubled("##welcome_recent");
        ScaledWindows{.ui = ui, .figure = &empty}.expect_doubled("##canvas_welcome");
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// So are the parts around a plot, and the hint in a plot without data.
TEST(UiShellWelcomeGpu, BarsMenusAndHintsHaveTheScaleOfTheDisplay)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));

        const ScaledWindows window{.ui = ui, .figure = &fig};
        // The chips on the left: the hint beside them shows as much as fits, and
        // the badge on the right may show the frame rate.
        window.expect_doubled("##AppShellStatusBar", 0.3f);
        window.expect_doubled("##commandbar");
        window.expect_doubled("##inspector_toggle");
        window.expect_doubled("##empty_axes_hint");
        ScaledWindows{.ui = ui, .figure = &fig, .menu = "Axes"}.expect_doubled("##Popup");
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// So are notifications, questions, the shortcut list and the timeline: their
// boxes kept the pixels of 100 % around text twice as large.
TEST(UiShellWelcomeGpu, DialogsToastsAndTimelineHaveTheScaleOfTheDisplay)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        ui::ToastQueue   toasts;
        DocumentSession  doc;
        CommandRegistry  reg;
        TimelineEditor   timeline;
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_command_registry(&reg);
        ui.set_toast_queue(&toasts);
        ui.set_document_session(&doc);
        ui.set_timeline_editor(&timeline);
        ui.set_reduced_motion(true);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));

        const ScaledWindows window{.ui = ui, .figure = &fig};
        const ScaledWindows dialog{.ui = ui, .figure = &fig, .dialog = true};
        const auto          id = toasts.push(ui::ToastKind::Info,
                                    "Restore unsaved changes?",
                                    "An untitled workspace (1 figure, autosaved 07:25)");
        toasts.set_lifetime(id, 0.0f);
        toasts.set_action(id, "Restore", []() {});
        window.expect_doubled("##spectra_toasts");
        toasts.dismiss(id);

        ui.set_timeline_visible(true);
        window.expect_doubled("##timeline_panel", 0.6f);
        ui.set_timeline_visible(false);

        ui.show_about("Spectra", "Plots");
        dialog.expect_doubled("About Spectra");

        doc.prompt().request(UnsavedChangesPrompt::Reason::Quit, true, []() {});
        dialog.expect_doubled("Unsaved Changes##spectra_doc");
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The app draws no frames while nothing moves: it must not stop while the
// timeline slides open, or the panel stays half as high and over the plot.
TEST(UiShellWelcomeGpu, FramesKeepComingUntilTheTimelineIsOpen)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        TimelineEditor   timeline;
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_timeline_editor(&timeline);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        const auto settle = [&](float width = 800.0f)
        {
            int frames = 0;
            do
            {
                ImGuiIntegration::HeadlessFrameInput fi{};
                fi.display_w = width;
                fi.display_h = 600.0f;
                ui.new_frame_headless(fi);
                ui.build_ui(fig);
                ImGui::EndFrame();
            } while (ui.has_active_chrome_animations() && ++frames < 200);
            EXPECT_LT(frames, 200);
            return ui.get_layout_manager().bottom_panel_height();
        };
        EXPECT_FLOAT_EQ(settle(), 0.0f);
        ui.set_timeline_visible(true);
        EXPECT_FLOAT_EQ(settle(), 175.0f);
        // Controls without room go into a second row, above the ruler.
        EXPECT_GT(settle(420.0f), 200.0f);
        EXPECT_FLOAT_EQ(settle(), 175.0f);
        ui.set_timeline_visible(false);
        EXPECT_FLOAT_EQ(settle(), 0.0f);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// A menu that is open is above the notifications.
TEST(UiShellWelcomeGpu, NotificationsStayBelowAnOpenMenu)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        ui::ToastQueue toasts;
        toasts.set_lifetime(toasts.push(ui::ToastKind::Info, "3 points hidden"), 0.0f);
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_toast_queue(&toasts);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        // Place in the drawing order; -1: not drawn.
        const auto order = [](std::string_view name)
        {
            const auto& windows = ImGui::GetCurrentContext()->Windows;
            for (int i = 0; i < windows.Size; ++i)
                if (windows[i]->Active && std::string_view(windows[i]->Name).starts_with(name))
                    return i;
            return -1;
        };
        for (int frame = 0; frame < 6; ++frame)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            if (frame == 2)
                ImGui::OpenPopup("context menu");
            if (ImGui::BeginPopup("context menu"))
            {
                ImGui::MenuItem("Add Subplot Below");
                ImGui::EndPopup();
            }
            ui.build_ui(fig);
            if (frame > 3)
            {
                ASSERT_GE(order("##spectra_toasts"), 0);
                ASSERT_GE(order("##Popup"), 0);
                EXPECT_LT(order("##spectra_toasts"), order("##Popup"));
            }
            ImGui::EndFrame();
        }
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The column picker keeps its Plot button in view: in a small window, where
// the lists above it give way, and when the UI scale changes while it is open.
TEST(UiShellWelcomeGpu, TheColumnPickerKeepsItsButtonsInView)
{
    namespace fs = std::filesystem;
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    const fs::path file = fs::temp_directory_path() / "spectra_test_picker_view.csv";
    std::ofstream(file) << "t,a,b,c,d,e\n2,1,2,3,4,5\n1,2,3,4,5,6\n3,3,4,5,6,7\n";
    {
        Figure           fig(FigureConfig{.width = 800, .height = 600});
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));
        ui.request_csv_load(file.string());

        const auto show = [&](float w, float h, float scale)
        {
            SCOPED_TRACE(testing::Message() << w << " x " << h << " at " << scale);
            ui.set_display_scale(scale);
            ImGuiWindow* dialog = nullptr;
            for (int i = 0; i < 200 && (i < 4 || !dialog); ++i)
            {
                ImGuiIntegration::HeadlessFrameInput fi{};
                fi.display_w = w;
                fi.display_h = h;
                ui.new_frame_headless(fi);
                ui.build_ui(fig);
                dialog = ImGui::FindWindowByName("###csv_dialog");
                ImGui::EndFrame();
                if (!dialog)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            ASSERT_NE(dialog, nullptr) << "column picker not opened";
            EXPECT_GE(dialog->Pos.x, 0.0f);
            EXPECT_GE(dialog->Pos.y, 0.0f);
            EXPECT_LE(dialog->Pos.x + dialog->Size.x, w);
            EXPECT_LE(dialog->Pos.y + dialog->Size.y, h);
            // The lowest content is the row of buttons.
            EXPECT_LE(dialog->DC.CursorMaxPos.y, dialog->Pos.y + dialog->Size.y);
        };
        show(1440.0f, 864.0f, 1.0f);
        show(720.0f, 432.0f, 1.0f);
        show(1600.0f, 1200.0f, 2.0f);
        show(1600.0f, 1200.0f, 1.0f);
        const ImGuiWindow* dialog = ImGui::FindWindowByName("###csv_dialog");
        ASSERT_NE(dialog, nullptr);
        EXPECT_LT(dialog->Size.x, 700.0f) << "still as large as at 200 %";
    }
    std::error_code ec;
    fs::remove(file, ec);
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The windows with the results of an analysis leave the begin of the recording in view,
// and the legend; where the user put one, it stays.
TEST(UiShellWelcomeGpu, AnalysisWindowsOpenAtTheRightBesideTheLegend)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1440, 864));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure             fig(FigureConfig{.width = 1440, .height = 864});
        Axes&              axes = fig.subplot(1, 1, 1);
        std::vector<float> x{0.0f, 1.0f, 2.0f, 3.0f};
        for (const char* name : {"setpoint_C", "temp_C", "duty_pct"})
            axes.line(x, x).label(name);
        fig.legend().position = LegendPosition::TopRight;
        DataInteraction  data;
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1440, 864));
        ui.set_data_interaction(&data);
        data.set_theme_manager(&tm);

        const auto frames = [&](int count)
        {
            for (; count > 0; --count)
            {
                ImGuiIntegration::HeadlessFrameInput fi{};
                fi.display_w = 1440.0f;
                fi.display_h = 864.0f;
                ui.new_frame_headless(fi);
                ui.build_ui(fig);
                const Rect canvas = ui.get_layout_manager().canvas_rect();
                axes.set_viewport(
                    {canvas.x + 70.0f, canvas.y + 66.0f, canvas.w - 100.0f, canvas.h - 120.0f});
                ImGui::EndFrame();
            }
        };
        const auto shown = [](std::string_view name) -> const ImGuiWindow*
        {
            for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
                if (w->Active && std::string_view(w->Name).starts_with(name))
                    return w;
            return nullptr;
        };
        frames(4);
        const ImGuiWindow* legend = shown("##legend_");
        ASSERT_NE(legend, nullptr) << "no legend drawn";
        data.put_cursor_a(fig, axes, 1.0, nullptr);
        data.press_cursor(fig, axes, 900.0, 400.0, 1.0, true);
        data.end_cursor_drag(900.0, 400.0, true);
        ASSERT_TRUE(data.cursors_of(fig)->both());
        frames(4);
        const ImGuiWindow* cursors = shown("Cursors");
        ASSERT_NE(cursors, nullptr);

        const Rect canvas = ui.get_layout_manager().canvas_rect();
        const auto check  = [&](const char* title)
        {
            SCOPED_TRACE(title);
            frames(4);
            const ImGuiWindow* window = shown(title);
            ASSERT_NE(window, nullptr);
            const ImRect at = window->Rect();
            EXPECT_FALSE(at.Overlaps(legend->Rect()));
            EXPECT_FALSE(at.Overlaps(cursors->Rect()));
            EXPECT_GE(at.Min.x, canvas.x);
            EXPECT_GE(at.Min.y, canvas.y);
            EXPECT_LE(legend->Pos.x - at.Max.x, 20.0f) << "farther left than it must be";
        };
        ui.open_limits(nullptr);
        check("Limits");
        ui.events_panel().open(ui::EventsPanel::Tab::Find);
        check("Events");
        for (const char c : std::string_view("temp_C > 1"))
            ui.add_headless_char(static_cast<unsigned char>(c));
        frames(12);
        ASSERT_NE(shown("Events"), nullptr);
        bool  listed = false;
        auto& tables = ImGui::GetCurrentContext()->Tables;
        for (int i = 0; i < tables.GetMapSize(); ++i)
            if (const ImGuiTable* t = tables.TryGetMapData(i); t && t->ColumnsCount == 4)
                listed = true;
        EXPECT_TRUE(listed) << "no hits found";
        EXPECT_EQ(shown("Events")->ScrollMax.y, 0.0f) << "a scroll bar beside the one of the list";
        ui.open_time_shift(nullptr);
        check("Shift in Time");
        ui.open_statistics();
        check("Statistics");

        // Where the user puts it, it is the next time too.
        ImGui::SetWindowPos("Events", ImVec2(300.0f, 200.0f));
        ui.events_panel().set_open(false);
        frames(3);
        ui.events_panel().open(ui::EventsPanel::Tab::Find);
        frames(3);
        ASSERT_NE(shown("Events"), nullptr);
        EXPECT_EQ(shown("Events")->Pos.x, 300.0f);
        EXPECT_EQ(shown("Events")->Pos.y, 200.0f);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// A filter that no column matches says so, and Dear ImGui has nothing to complain about:
// its message covered the picker.
TEST(UiShellWelcomeGpu, AFilterWithoutAMatchIsNoErrorOfTheColumnPicker)
{
    namespace fs = std::filesystem;
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    const fs::path file = fs::temp_directory_path() / "spectra_test_picker_filter.csv";
    std::ofstream(file) << "t,a,b\n1,2,3\n2,3,4\n";
    {
        Figure           fig(FigureConfig{.width = 800, .height = 600});
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));
        ui.request_csv_load(file.string());
        // The errors Dear ImGui found in a frame with the picker.
        const auto errors = [&]
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 1440.0f;
            fi.display_h = 864.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            const int found = ImGui::GetCurrentContext()->ErrorCountCurrentFrame;
            ImGui::EndFrame();
            return found;
        };
        for (int i = 0; i < 200 && !ImGui::FindWindowByName("###csv_dialog"); ++i)
        {
            errors();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_NE(ImGui::FindWindowByName("###csv_dialog"), nullptr) << "picker not opened";
        EXPECT_EQ(errors(), 0) << "with columns in the list";
        ui.csv_picker().set_filter("no such column");
        ASSERT_TRUE(ui.csv_picker().listed().empty());
        for (int i = 0; i < 3; ++i)
            EXPECT_EQ(errors(), 0) << "frame " << i;
    }
    std::error_code ec;
    fs::remove(file, ec);
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The sheets of a workbook stand above the filter, which has the keyboard from the
// start: in a small window they must not be scrolled away for it.
TEST(UiShellWelcomeGpu, TheColumnPickerShowsTheSheetsOfAWorkbook)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    const std::string     rows = "<row><c><v>1</v></c><c><v>2</v></c></row>"
                                 "<row><c><v>2</v></c><c><v>4</v></c></row>";
    const test::TableFile book("tests.xlsx", test::xlsx({{"Run 1", rows}, {"Run 2", rows}}));
    {
        Figure           fig(FigureConfig{.width = 800, .height = 600});
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));
        ui.request_csv_load(book.path());
        ImGuiWindow* dialog = nullptr;
        for (int i = 0; i < 200 && (i < 8 || !dialog); ++i)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 720.0f;
            fi.display_h = 432.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            dialog = ImGui::FindWindowByName("###csv_dialog");
            ImGui::EndFrame();
            if (!dialog)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_NE(dialog, nullptr) << "column picker not opened";
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        ASSERT_NE(g.ActiveIdWindow, nullptr) << "nothing has the keyboard";
        const ImGuiWindow& content = *g.ActiveIdWindow;
        EXPECT_NE(&content, dialog);
        EXPECT_EQ(content.RootWindow, dialog->RootWindow);
        EXPECT_GT(content.ScrollMax.y, 0.0f) << "large enough for all of it: tests nothing";
        EXPECT_EQ(content.Scroll.y, 0.0f);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

namespace
{

// The column picker in a window of 1440 x 864, drawn and used as in the app.
class ColumnPickerGpu : public testing::Test
{
   protected:
    void SetUp() override
    {
        if (!backend_.init(true))
            GTEST_SKIP() << "No Vulkan device";
        ready_ = true;
        ASSERT_TRUE(backend_.create_offscreen_framebuffer(1600, 1200));
        ui::ThemeManager::set_current(&tm_);
        tm_.ensure_initialized();
        ui_ = std::make_unique<ImGuiIntegration>();
        ui_->set_theme_manager(&tm_);
        ASSERT_TRUE(ui_->init_headless(backend_, 1600, 1200));
        input_.display_w = 1440.0f;
        input_.display_h = 864.0f;
    }
    void TearDown() override
    {
        ui_.reset();
        ui::ThemeManager::set_current(nullptr);
        if (ready_)
            backend_.shutdown();
    }

    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            ui_->new_frame_headless(input_);
            ui_->build_ui(fig_);
            frame_h_ = ImGui::GetFrameHeight();
            line_h_  = ImGui::GetTextLineHeight();
            ImGui::EndFrame();
        }
    }

    // The window shown now with `part` in its name; with `scrolled_away`, also one that is
    // out of view.
    static ImGuiWindow* window(std::string_view part, bool scrolled_away = false)
    {
        for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && (scrolled_away || !w->Hidden)
                && std::string_view(w->Name).find(part) != std::string_view::npos)
                return w;
        return nullptr;
    }

    void open(const std::string& path)
    {
        ui_->request_csv_load(path);
        for (int i = 0; i < 200 && !window("##csv_y_cols"); ++i)
        {
            frames(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        frames(4);
        ASSERT_NE(window("##csv_y_cols"), nullptr) << "column picker not opened";
    }

    void click(float x, float y)
    {
        input_.mouse_x = x;
        input_.mouse_y = y;
        frames(2);
        input_.mouse_down[0] = true;
        frames(1);
        input_.mouse_down[0] = false;
        frames(4);
    }

    // The middle of the row with the x column, which stands above the filter; with
    // `below`, of what stands between them.
    float x_row(float below = 0.0f) const
    {
        return window("##csv_y_cols")->Pos.y - 2.0f * (frame_h_ + spacing()) - below
               + frame_h_ * 0.5f;
    }
    static float spacing() { return ImGui::GetStyle().ItemSpacing.y; }
    static float left() { return window("##csv_body")->Pos.x; }
    static float right() { return left() + window("##csv_body")->Size.x; }

    // Clicks entry `i` of the list that is open.
    void choose(int i)
    {
        const ImGuiWindow* list = window("##Combo_");
        ASSERT_NE(list, nullptr) << "no list is open";
        const ImVec2 first = list->DC.CursorStartPos;
        click(first.x + 20.0f,
              first.y + static_cast<float>(i) * (line_h_ + spacing()) + line_h_ * 0.5f);
    }

    void choose_formula()
    {
        click(left() + 150.0f, x_row());
        choose(2);
        ASSERT_EQ(ui_->csv_picker().x_source(), CsvXSource::Formula);
    }

    void insert_column(int i)
    {
        // The line with the first values is between the formula and the filter.
        click(right() - 20.0f, x_row(line_h_ + spacing()));
        choose(i);
    }

    // What must not move under the mouse: the corner, the list with all that is above
    // it, and the row of buttons, the lowest content.
    struct Places
    {
        ImVec2 corner;
        float  list    = 0.0f;
        float  buttons = 0.0f;
    };
    static Places places()
    {
        const ImGuiWindow* dialog = window("###csv_dialog");
        const ImGuiWindow* list   = window("##csv_y_cols", true);
        if (!dialog || !list)
            return {};
        return {dialog->Pos, list->Pos.y, dialog->DC.CursorMaxPos.y};
    }
    static void expect_same(const Places& now, const Places& before)
    {
        EXPECT_EQ(now.corner.x, before.corner.x);
        EXPECT_EQ(now.corner.y, before.corner.y);
        EXPECT_EQ(now.list, before.list);
        EXPECT_EQ(now.buttons, before.buttons);
    }

    // `columns` numbers in `rows` rows: the names, then the values.
    static std::string table(int columns, int rows = 4)
    {
        std::string text;
        for (int r = -1; r < rows; ++r)
            for (int c = 0; c < columns; ++c)
                text += (r < 0 ? "c" + std::to_string(c) : std::to_string(r * (c + 1)))
                        + (c + 1 < columns ? "," : "\n");
        return text;
    }
    static std::string sheet(int columns)
    {
        std::string text;
        for (int r = 1; r < 5; ++r)
        {
            text += "<row>";
            for (int c = 0; c < columns; ++c)
                text += "<c><v>" + std::to_string(r + c) + "</v></c>";
            text += "</row>";
        }
        return text;
    }

    VulkanBackend                        backend_;
    bool                                 ready_ = false;
    ui::ThemeManager                     tm_;
    Figure                               fig_{FigureConfig{.width = 800, .height = 600}};
    std::unique_ptr<ImGuiIntegration>    ui_;
    ImGuiIntegration::HeadlessFrameInput input_;
    float                                frame_h_ = 0.0f;
    float                                line_h_  = 0.0f;
};

}   // namespace

// The list was three rows high in a window with lots of room: what was below was missed.
TEST_F(ColumnPickerGpu, ShowsUpToTenColumnsWhereThereIsRoom)
{
    const test::TableFile ten("ten.csv", table(11));   // x and ten others
    ASSERT_NO_FATAL_FAILURE(open(ten.path()));
    EXPECT_EQ(window("##csv_y_cols")->ScrollMax.y, 0.0f) << "columns below the fold";
    EXPECT_EQ(window("##csv_body")->ScrollMax.y, 0.0f);
    EXPECT_NE(window("##csv_preview"), nullptr);
    const float height = window("###csv_dialog")->Size.y;
    ui_->csv_picker().set_filter("c1");
    frames(3);
    EXPECT_EQ(window("###csv_dialog")->Size.y, height) << "the filter must not change it";
}

TEST_F(ColumnPickerGpu, ScrollsAmongManyColumns)
{
    const test::TableFile many("many.csv", table(30));
    ASSERT_NO_FATAL_FAILURE(open(many.path()));
    const auto rows_shown = []
    {
        const ImGuiWindow* list = window("##csv_y_cols");
        return list->Size.y / (list->ContentSize.y / 29.0f);
    };
    EXPECT_GE(rows_shown(), 10.0f);
    EXPECT_LE(rows_shown(), 11.0f);
    const auto expect_in_the_middle = [&]
    {
        const ImGuiWindow* dialog = window("###csv_dialog");
        EXPECT_NEAR(dialog->Pos.x + dialog->Size.x * 0.5f, input_.display_w * 0.5f, 1.0f);
        EXPECT_NEAR(dialog->Pos.y + dialog->Size.y * 0.5f, input_.display_h * 0.5f, 1.0f);
    };
    expect_in_the_middle();
    input_.display_w = 720.0f;
    input_.display_h = 432.0f;
    frames(4);
    EXPECT_GE(rows_shown(), 3.0f);
    expect_in_the_middle();
}

// The list of sheets took the room of the first rows.
TEST_F(ColumnPickerGpu, ShowsTheFirstRowsOfAWorkbook)
{
    const test::TableFile book(
        "book.xlsx",
        test::xlsx({{"Run 1", sheet(6)}, {"Run 2", sheet(6)}, {"Run 3", sheet(6)}}));
    ASSERT_NO_FATAL_FAILURE(open(book.path()));
    EXPECT_NE(window("##csv_preview"), nullptr) << "no first rows";
    EXPECT_EQ(window("##csv_y_cols")->ScrollMax.y, 0.0f);
}

// A line about the x column came above the list and pushed it, and what follows, down.
TEST_F(ColumnPickerGpu, StaysWhereItIsWhenALineAboutXAppears)
{
    const test::TableFile file("lines.csv",
                               "t,back,day\n1,3,03/04/2024\n2,2,02/04/2024\n3,1,01/04/2024\n");
    ASSERT_NO_FATAL_FAILURE(open(file.path()));
    for (const float height : {864.0f, 432.0f})
    {
        SCOPED_TRACE(height);
        input_.display_w = height == 864.0f ? 1440.0f : 720.0f;
        input_.display_h = height;
        ui_->csv_picker().set_x_col(0);
        frames(4);
        const Places before = places();
        const bool   rows   = window("##csv_preview") != nullptr;
        for (const int x : {1, 2, 0})
        {
            SCOPED_TRACE(x);
            ui_->csv_picker().set_x_col(x);
            EXPECT_EQ(ui_->csv_picker().x_in_order(), x == 0);
            EXPECT_EQ(ui_->csv_picker().x_date_ambiguous(), x == 2);
            for (int i = 0; i < 3; ++i)
            {
                frames(1);
                expect_same(places(), before);
            }
            EXPECT_EQ(window("##csv_preview") != nullptr, rows);
        }
    }
}

// The dialog was centred again for the row of the formula, which the title, and all
// between it and the formula, did not survive.
TEST_F(ColumnPickerGpu, KeepsItsCornerWhenRowsAreAdded)
{
    const test::TableFile file("rows.csv", table(6));
    ASSERT_NO_FATAL_FAILURE(open(file.path()));
    const Places before = places();
    ASSERT_NO_FATAL_FAILURE(choose_formula());
    const Places with_formula = places();
    EXPECT_EQ(with_formula.corner.y, before.corner.y);
    EXPECT_GT(with_formula.list, before.list);
    EXPECT_GT(with_formula.buttons, before.buttons) << "the dialog has room to grow";
    EXPECT_LE(with_formula.buttons, 864.0f);

    // An error longer than the line, as it is typed.
    ui_->csv_picker().edit_x_formula(std::string(200, 'n'));
    ASSERT_FALSE(ui_->csv_picker().x_error().empty());
    frames(3);
    expect_same(places(), with_formula);

    ui_->csv_picker().set_x_col(0);
    frames(3);
    EXPECT_EQ(places().corner.y, before.corner.y);
}

TEST_F(ColumnPickerGpu, ImportOptionsOpenWithoutMovingAnything)
{
    const test::TableFile file("options.csv", table(4));
    ASSERT_NO_FATAL_FAILURE(open(file.path()));
    const Places before = places();
    const float  row    = x_row() - frame_h_ * 0.5f - spacing() - 8.0f;
    click(left() + 40.0f, row);
    expect_same(places(), before);
    // The choices have taken the place of the button.
    click(left() + 120.0f, row);
    ASSERT_NO_FATAL_FAILURE(choose(1));
    EXPECT_EQ(ui_->csv_data().options.header_line, CsvOptions::NO_HEADER);
    EXPECT_EQ(places().corner.y, before.corner.y);
}

// Beside the list of sheets is the button, and the choices get a row of their own.
TEST_F(ColumnPickerGpu, ImportOptionsOfASheetOpenBelowIt)
{
    const test::TableFile book("book.xlsx", test::xlsx({{"One", sheet(4)}, {"Two", sheet(4)}}));
    ASSERT_NO_FATAL_FAILURE(open(book.path()));
    const Places before = places();
    const float  row    = x_row() - frame_h_ - spacing();
    click(right() - 40.0f, row);
    const Places now = places();
    EXPECT_EQ(now.corner.y, before.corner.y);
    EXPECT_FLOAT_EQ(now.list, before.list + frame_h_ + spacing());
    EXPECT_GT(now.buttons, before.buttons);
    EXPECT_NE(window("##csv_preview"), nullptr);
}

// Another sheet is read as a file is, which centred the dialog again.
TEST_F(ColumnPickerGpu, KeepsItsCornerForAnotherSheet)
{
    const test::TableFile book("book.xlsx", test::xlsx({{"Small", sheet(3)}, {"Large", sheet(9)}}));
    ASSERT_NO_FATAL_FAILURE(open(book.path()));
    const ImVec2 corner = window("###csv_dialog")->Pos;
    const float  height = window("###csv_dialog")->Size.y;
    ui_->read_csv_again({.table = ui_->csv_data().tables[1].name});
    frames(5);
    ASSERT_EQ(ui_->csv_data().num_cols, 9u);
    const ImGuiWindow* dialog = window("###csv_dialog");
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->Pos.x, corner.x);
    EXPECT_EQ(dialog->Pos.y, corner.y);
    EXPECT_GT(dialog->Size.y, height) << "more columns";
    EXPECT_LE(dialog->Pos.y + dialog->Size.y, 864.0f);
}

// The formula starts with the x column: what is typed replaces it, and a column from the
// list is added to it.
TEST_F(ColumnPickerGpu, TypingReplacesTheFormulaItStartsWith)
{
    const test::TableFile file("formula.csv", "t,a,b\n1,2,3\n2,3,4\n");
    ASSERT_NO_FATAL_FAILURE(open(file.path()));
    ASSERT_NO_FATAL_FAILURE(choose_formula());
    ASSERT_EQ(ui_->csv_picker().x_formula(), "t");
    ui_->add_headless_char('a');
    frames(3);
    EXPECT_EQ(ui_->csv_picker().x_formula(), "a");
    ASSERT_NO_FATAL_FAILURE(insert_column(2));
    EXPECT_EQ(ui_->csv_picker().x_formula(), "a + b");
    ui_->add_headless_char('2');
    frames(3);
    EXPECT_EQ(ui_->csv_picker().x_formula(), "a + b2") << "the cursor is after the column";

    ui_->csv_picker().set_x_col(0);
    frames(3);
    ASSERT_NO_FATAL_FAILURE(choose_formula());
    ASSERT_EQ(ui_->csv_picker().x_formula(), "t");
    ASSERT_NO_FATAL_FAILURE(insert_column(1));
    EXPECT_EQ(ui_->csv_picker().x_formula(), "t + a");
}

// The filter has the keyboard when the picker opens, and Enter plots also from there.  In
// the x formula it only ends the formula.
TEST_F(ColumnPickerGpu, EnterPlotsAsSoonAsItIsOpen)
{
    const auto enter = [this]
    {
        for (const bool down : {true, false})
        {
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, down);
            frames(3);
        }
    };
    const test::TableFile file("enter.csv", "t,a,b\n1,2,3\n2,3,4\n");
    ASSERT_NO_FATAL_FAILURE(open(file.path()));
    ASSERT_TRUE(ImGui::GetIO().WantTextInput) << "the filter does not have the keyboard";
    enter();
    EXPECT_FALSE(ui_->csv_dialog_open());

    ASSERT_NO_FATAL_FAILURE(open(file.path()));
    ASSERT_NO_FATAL_FAILURE(choose_formula());
    enter();
    EXPECT_TRUE(ui_->csv_dialog_open());
}

// Menus without room go into "More": whatever the width of the window, the last
// button of the menu bar ends inside it, also where the buttons are larger.
TEST(UiShellWelcomeGpu, TheMenuBarFitsANarrowWindowAtAnyScale)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1600, 1200));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1600, 1200));

        for (const float scale : {1.0f, 2.0f})
        {
            SCOPED_TRACE(scale);
            ui.set_display_scale(scale);
            int shortened = 0;
            for (float width = 420.0f; width <= 900.0f; width += 20.0f)
            {
                SCOPED_TRACE(width);
                ImGuiIntegration::HeadlessFrameInput fi{};
                fi.display_w = width * scale;
                fi.display_h = 600.0f * scale;
                for (int i = 0; i < 2; ++i)
                {
                    ui.new_frame_headless(fi);
                    ui.build_ui(fig);
                    ImGui::EndFrame();
                }
                Rect       last;
                const bool more = ui.menu_button_rect("More", last);
                shortened += more ? 1 : 0;
                ASSERT_TRUE(more || ui.menu_button_rect("Help", last));
                EXPECT_LE(last.x + last.w, fi.display_w);
            }
            EXPECT_GT(shortened, 0) << "no width was too narrow for all menus";
        }
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The rows of a menu are worked out only while it is open: the Plot menu alone
// asks about every series of the plot.
TEST(UiShellWelcomeGpu, AClosedMenuBuildsNoItems)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        int   built = 0;
        auto& bar   = ui.fallback_menu_bar();
        bar.menu("Axes").set_item_source(
            [&built]()
            {
                ++built;
                return std::vector<ImGuiIntegration::MenuItem>{ImGuiIntegration::MenuItem("Row")};
            });
        int asked = 0;
        bar.menu("Plot").add({.label   = "Counted",
                              .enabled = [&asked]()
                              {
                                  ++asked;
                                  return true;
                              }});

        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w = 800.0f;
        fi.display_h = 600.0f;
        auto frame   = [&]()
        {
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            ImGui::EndFrame();
        };
        for (int i = 0; i < 5; ++i)
            frame();
        EXPECT_EQ(built, 0);
        EXPECT_EQ(asked, 0);

        // Opened with a click, the menu has its rows.
        Rect button;
        ASSERT_TRUE(ui.menu_button_rect("Axes", button));
        fi.mouse_x = button.x + button.w * 0.5f;
        fi.mouse_y = button.y + button.h * 0.5f;
        frame();
        fi.mouse_down[0] = true;
        frame();
        fi.mouse_down[0] = false;
        frame();
        frame();
        EXPECT_GT(built, 0);
        EXPECT_EQ(asked, 0);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// A window that closes while its file dialog is open: the dialog's callback
// points into the window, so the request goes with it.
TEST(UiShellWelcomeGpu, ClosingAWindowCancelsItsFileDialog)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    const bool native_was = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    auto& dialogs = FileDialogService::instance();
    dialogs.cancel();
    {
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w = 800.0f;
        fi.display_h = 600.0f;
        ui.new_frame_headless(fi);
        dialogs.request(FileDialogRequest{}, [](const std::string&) {});
        ImGui::EndFrame();
        EXPECT_TRUE(dialogs.active());
    }
    EXPECT_FALSE(dialogs.active());
    dialogs.cancel();
    set_native_dialogs_enabled(native_was);
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// An add-on's panel that is shown before the window's first frame (a start
// layout): Dear ImGui aborted on the second frame, because docking was switched
// on during the first.
TEST(UiShellWelcomeGpu, PanelDockedInTheFirstFrameKeepsRunning)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui::shell::SpectraAppShell shell(&ui);
        ui.set_app_shell(&shell);
        ui::shell::PanelInfo info;
        info.id              = "ext.panel";
        info.title           = "Ext panel";
        info.slot            = ui::shell::DockSlot::Left;
        info.default_visible = true;
        info.share           = 0.5f;
        shell.panels().add(std::make_unique<ui::shell::CallbackPanel>(info,
                                                                      [](bool* open)
                                                                      {
                                                                          ImGui::Begin("Ext panel",
                                                                                       open);
                                                                          ImGui::End();
                                                                      }));
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        for (int frame = 0; frame < 3; ++frame)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_empty_ui();
            ImGui::EndFrame();
        }
        const ImGuiWindow* w = ImGui::FindWindowByName("Ext panel");
        ASSERT_NE(w, nullptr);
        EXPECT_TRUE(w->DockIsActive);
        // Half of the workspace, as the panel asks, not the 22% of the left slot.
        ASSERT_NE(w->DockNode, nullptr);
        const ImGuiDockNode* root = ImGui::DockNodeGetRootNode(w->DockNode);
        EXPECT_NEAR(w->DockNode->Size.x / root->Size.x, 0.5f, 0.02f);
        // The home screen has no nav rail: nothing is left free for one.
        EXPECT_EQ(root->Pos.x, 0.0f);

        // Settings and Help stay the last items of the rail, below those of add-ons.
        std::vector<ui::shell::NavItem> items;
        shell.spectra_nav_rail().build_items(items);
        ASSERT_GT(items.size(), 2u);
        const auto pinned = std::ranges::find_if(items, &ui::shell::NavItem::pin_bottom);
        EXPECT_TRUE(std::all_of(pinned,
                                items.end(),
                                [](const ui::shell::NavItem& item) { return item.pin_bottom; }));
        ui.set_app_shell(nullptr);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// With more panels than room the rail scrolls, but Settings and Help stay at its
// bottom edge.  They were below the end of the window then.
TEST(UiShellWelcomeGpu, SettingsAndHelpStayInViewWhenTheRailScrolls)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure           fig(FigureConfig{.width = 800, .height = 600});
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui::shell::SpectraAppShell shell(&ui);
        ui.set_app_shell(&shell);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        float      height = 600.0f;
        const auto frame  = [&](float y, bool down = false, float wheel = 0.0f)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w     = 800.0f;
            fi.display_h     = height;
            fi.mouse_x       = 30.0f;
            fi.mouse_y       = y;
            fi.mouse_down[0] = down;
            fi.mouse_wheel   = wheel;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            ImGui::EndFrame();
        };
        const auto rail = [] { return ImGui::FindWindowByName("##navrail"); };
        // Where the rail reacts as this item: top and bottom, or 0 and 0 if nowhere.
        const auto item = [&](ImGuiID id)
        {
            ImVec2 range(0.0f, 0.0f);
            for (float y = rail()->Pos.y; y < height; y += 4.0f)
            {
                frame(y);
                frame(y);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame != id)
                    continue;
                range = ImVec2(range.y > 0.0f ? range.x : y, y);
            }
            return range;
        };
        const auto button = [&](const char* label)
        {
            std::vector<ui::shell::NavItem> items;
            shell.spectra_nav_rail().build_items(items);
            const std::string id  = std::ranges::find(items, label, &ui::shell::NavItem::label)->id;
            const ImGuiID     row = ImHashStr(id.c_str(), 0, rail()->ID);
            return item(ImHashStr("##btn", 0, ImHashStr(label, 0, row)));
        };
        const auto rail_bottom = [&] { return rail()->Pos.y + rail()->Size.y; };

        // The plain app fits: nothing scrolls, Help is the last item.
        height = 1000.0f;
        for (int i = 0; i < 3; ++i)
            frame(-1.0f);
        ASSERT_NE(rail(), nullptr);
        EXPECT_EQ(rail()->ScrollMax.y, 0.0f);
        EXPECT_GT(button("Help").x, button("Settings").y);
        EXPECT_LT(button("Help").y, rail_bottom());

        for (int i = 0; i < 20; ++i)
        {
            ui::shell::PanelInfo info;
            info.id    = "ext.panel" + std::to_string(i);
            info.title = "Ext " + std::to_string(i);
            info.slot  = ui::shell::DockSlot::Left;
            shell.panels().add(std::make_unique<ui::shell::CallbackPanel>(info, [](bool*) {}));
        }
        for (const float h : {900.0f, 600.0f, 300.0f})
        {
            SCOPED_TRACE(h);
            height = h;
            for (int i = 0; i < 3; ++i)
                frame(-1.0f);
            for (int i = 0; i < 60; ++i)
                frame(rail()->Pos.y + 20.0f, false, 5.0f);
            EXPECT_GT(rail()->ScrollMax.y, 0.0f);
            EXPECT_EQ(rail()->Scroll.y, 0.0f);

            const ImVec2 settings = button("Settings");
            const ImVec2 help     = button("Help");
            EXPECT_GE(settings.y - settings.x, 24.0f);
            EXPECT_GE(help.y - help.x, 24.0f);
            EXPECT_GT(help.x, settings.y);
            EXPECT_LT(help.y, rail_bottom());
            EXPECT_GT(button("Select").y, 0.0f);
            EXPECT_EQ(button("Ext 19").y, 0.0f);
            // The arrow is the last thing the rail draws: it ends above Settings.
            EXPECT_LE(rail()->DrawList->VtxBuffer.back().pos.y, settings.x);

            // It has a row of its own, and a click on it shows more.
            const ImVec2 down = item(ImHashStr("##rail_down", 0, rail()->ID));
            EXPECT_GE(down.y - down.x, 8.0f);
            EXPECT_LT(down.y, settings.x);
            EXPECT_EQ(item(ImHashStr("##rail_up", 0, rail()->ID)).y, 0.0f);
            frame((down.x + down.y) * 0.5f, true);
            frame((down.x + down.y) * 0.5f, false);
            frame(-1.0f);
            EXPECT_GT(rail()->Scroll.y, 30.0f);
            EXPECT_GT(item(ImHashStr("##rail_up", 0, rail()->ID)).y, 0.0f);

            // The last add-on panel comes into view above Settings, which does not move.
            for (int i = 0; i < 60; ++i)
                frame(rail()->Pos.y + 20.0f, false, -5.0f);
            const ImVec2 last = button("Ext 19");
            EXPECT_GE(last.y - last.x, 24.0f);
            EXPECT_LT(last.y, settings.x);
            EXPECT_EQ(button("Settings").x, settings.x);
            EXPECT_EQ(button("Help").y, help.y);
            const ui::shell::Panel* panel = shell.panels().find("ext.panel19");
            const bool              shown = panel->visible();
            frame((last.x + last.y) * 0.5f, true);
            frame((last.x + last.y) * 0.5f, false);
            EXPECT_NE(panel->visible(), shown);
        }

        // A taller window needs less of the scrolling, and gives it back.
        height = 1600.0f;
        for (int i = 0; i < 4; ++i)
            frame(-1.0f);
        EXPECT_EQ(rail()->ScrollMax.y, 0.0f);
        EXPECT_EQ(rail()->Scroll.y, 0.0f);

        // Next to nothing fits above them: then they scroll with the others.
        height = 170.0f;
        for (int i = 0; i < 3; ++i)
            frame(-1.0f);
        ASSERT_GT(rail()->Size.y, 40.0f);
        for (int i = 0; i < 60; ++i)
            frame(rail()->Pos.y + 20.0f, false, 5.0f);
        EXPECT_GT(button("Select").y, 0.0f);
        for (int i = 0; i < 60; ++i)
            frame(rail()->Pos.y + 20.0f, false, -5.0f);
        EXPECT_GT(button("Help").y, 0.0f);
        ui.set_app_shell(nullptr);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// A panel that asks for half of the window (the ROS 2 scene) gets it too when
// another panel is on that side already: one registered before it and shown in
// the same frame, or one of an earlier layout.
TEST(UiShellWelcomeGpu, ASideGrowsForAPanelThatAsksForMore)
{
    for (const bool same_frame : {true, false})
    {
        SCOPED_TRACE(same_frame ? "same frame" : "later");
        VulkanBackend backend;
        if (!backend.init(true))
            GTEST_SKIP() << "No Vulkan device";
        ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
        ui::ThemeManager tm;
        ui::ThemeManager::set_current(&tm);
        tm.ensure_initialized();
        {
            ImGuiIntegration ui;
            ui.set_theme_manager(&tm);
            ui::shell::SpectraAppShell shell(&ui);
            ui.set_app_shell(&shell);
            const auto add = [&](const char* title, bool visible, float share)
            {
                ui::shell::PanelInfo info;
                info.id              = title;
                info.title           = title;
                info.slot            = ui::shell::DockSlot::Right;
                info.default_visible = visible;
                info.share           = share;
                shell.panels().add(
                    std::make_unique<ui::shell::CallbackPanel>(info,
                                                               [title](bool* open)
                                                               {
                                                                   ImGui::Begin(title, open);
                                                                   ImGui::End();
                                                               }));
            };
            add("Small", true, 0.0f);
            add("Large", same_frame, 0.5f);
            ASSERT_TRUE(ui.init_headless(backend, 800, 600));
            const auto frames = [&](int count)
            {
                for (int i = 0; i < count; ++i)
                {
                    ImGuiIntegration::HeadlessFrameInput fi{};
                    fi.display_w = 800.0f;
                    fi.display_h = 600.0f;
                    ui.new_frame_headless(fi);
                    ui.build_empty_ui();
                    ImGui::EndFrame();
                }
            };
            const auto share = [](const char* title)
            {
                const ImGuiWindow* w = ImGui::FindWindowByName(title);
                if (!w || !w->DockNode)
                    return 0.0f;
                return w->DockNode->Size.x / ImGui::DockNodeGetRootNode(w->DockNode)->Size.x;
            };
            frames(3);
            if (!same_frame)
            {
                EXPECT_LT(share("Small"), 0.4f);
                shell.panels().find("Large")->set_visible(true);
                frames(3);
            }
            EXPECT_NEAR(share("Large"), 0.5f, 0.02f);
            ui.set_app_shell(nullptr);
        }
        ui::ThemeManager::set_current(nullptr);
        backend.shutdown();
    }
}

namespace
{
// Whether the UI paints anything over the point `p` in the frame just rendered.
bool paints_over(const ImDrawData& data, const ImVec2& p)
{
    for (const ImDrawList* list : data.CmdLists)
        for (const ImDrawCmd& cmd : list->CmdBuffer)
        {
            const ImVec4& clip = cmd.ClipRect;
            if (p.x < clip.x || p.y < clip.y || p.x >= clip.z || p.y >= clip.w)
                continue;
            for (unsigned int i = 0; i + 2 < cmd.ElemCount; i += 3)
            {
                const auto vertex = [&](unsigned int k) -> const ImDrawVert&
                {
                    const auto at = static_cast<int>(cmd.IdxOffset + i + k);
                    return list->VtxBuffer[static_cast<int>(cmd.VtxOffset) + list->IdxBuffer[at]];
                };
                const ImDrawVert& a = vertex(0);
                const ImDrawVert& b = vertex(1);
                const ImDrawVert& c = vertex(2);
                if (((a.col | b.col | c.col) & IM_COL32_A_MASK) != 0
                    && ImTriangleContainsPoint(a.pos, b.pos, c.pos, p))
                    return true;
            }
        }
    return false;
}
}   // namespace

// The ROS 2 scene is drawn under the UI, in a docked panel without a
// background.  The dock area and the start page painted over it.
TEST(UiShellWelcomeGpu, NothingIsPaintedOverASceneInADockedPanel)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1280, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui::shell::SpectraAppShell shell(&ui);
        ui.set_app_shell(&shell);
        const auto add = [&](const char* title, ui::shell::DockSlot slot, float opacity)
        {
            ui::shell::PanelInfo info;
            info.id              = title;
            info.title           = title;
            info.slot            = slot;
            info.default_visible = true;
            info.share           = 0.3f;
            shell.panels().add(std::make_unique<ui::shell::CallbackPanel>(
                info,
                [title, opacity](bool* open)
                {
                    ImVec4 background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
                    background.w      = opacity;
                    ImGui::PushStyleColor(ImGuiCol_WindowBg, background);
                    ImGui::Begin(title, open);
                    ImGui::End();
                    ImGui::PopStyleColor();
                }));
        };
        add("Scene", ui::shell::DockSlot::Right, 0.0f);
        add("Usual", ui::shell::DockSlot::Left, 1.0f);
        ASSERT_TRUE(ui.init_headless(backend, 1280, 600));
        for (int frame = 0; frame < 4; ++frame)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 1280.0f;   // room for a panel on each side
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_empty_ui();
            ImGui::Render();
        }
        const auto painted = [](const char* title)
        {
            const ImGuiWindow* w = ImGui::FindWindowByName(title);
            return w && w->DockIsActive
                   && paints_over(*ImGui::GetDrawData(), w->InnerRect.GetCenter());
        };
        ASSERT_TRUE(ImGui::FindWindowByName("Scene")->DockIsActive);
        EXPECT_FALSE(painted("Scene"));
        EXPECT_TRUE(painted("Usual"));   // the check sees what a panel paints
        ui.set_app_shell(nullptr);
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The "Restore unsaved work?" prompt after a crash: Esc did nothing (only a
// click or Enter closed it).  Esc now puts the question off: the prompt closes,
// a notification with a Restore button takes its place, and the autosave is
// kept (QA S6-10).
TEST(UiShellWelcomeGpu, EscPutsTheRestorePromptOffAndKeepsTheAutosave)
{
    namespace fs = std::filesystem;
    if (DocumentSession::process_alive(999997))
        GTEST_SKIP() << "test pid is in use";
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    const fs::path dir = fs::temp_directory_path() / "spectra_test_recovery_esc";
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::ofstream(dir / "autosave-999997-aaaa.spectra", std::ios::binary)
        << WorkspaceDocument::encode({"{}", {}});

    {
        ui::ToastQueue  toasts;
        DocumentSession doc;
        doc.set_toasts(&toasts);
        doc.set_open_fn([](const std::string&, size_t&) { return true; });
        doc.enable_autosave(dir.string());

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_toast_queue(&toasts);
        ui.set_document_session(&doc);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        const char* kPopup = "Restore Unsaved Work##spectra_recovery";
        bool        open   = false;
        auto        frame  = [&]()
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_empty_ui();
            open = ImGui::IsPopupOpen(kPopup);
            ImGui::EndFrame();
        };
        frame();
        frame();
        ASSERT_TRUE(open) << "the restore prompt was not shown";
        ASSERT_TRUE(doc.recovery_pending());

        constexpr int kEscape = 256;   // GLFW_KEY_ESCAPE
        ui.add_headless_key_event(kEscape, true);
        frame();
        ui.add_headless_key_event(kEscape, false);
        frame();
        frame();
        EXPECT_FALSE(open) << "Esc left the restore prompt open";
        EXPECT_TRUE(doc.recovery_pending()) << "Esc must not discard the autosave";
        ASSERT_FALSE(doc.recovery_files().empty());
        EXPECT_TRUE(fs::exists(doc.recovery_files().front()));
        bool offered = false;
        for (const auto& t : toasts.toasts())
            offered = offered || t.action_label == "Restore";
        EXPECT_TRUE(offered) << "no Restore notification after Esc";
    }

    fs::remove_all(dir);
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Transforms > FFT... puts the spectrum in a new subplot with a Frequency
// axis.  Its dialog had a "Plot in new subplot" box; unticked, the FFT copy
// went onto the time axes (x 0..100 Hz drawn over 0..20 s).  The box is gone:
// if it is there, the test unticks it as a user would (QA S5-21).
TEST(UiShellWelcomeGpu, FftNeverGoesOnTheTimeAxes)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        Figure             fig(FigureConfig{.width = 800, .height = 600});
        Axes&              ax = fig.subplot(1, 1, 1);
        std::vector<float> x(256), y(256);
        for (size_t i = 0; i < x.size(); ++i)
        {
            x[i] = 0.01f * static_cast<float>(i);
            y[i] = std::sin(2.0f * 3.14159265f * 10.0f * x[i]);
        }
        ax.line(x, y);

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        ImGuiWindow* dialog = nullptr;
        auto         frame  = [&](float mx, float my, bool down)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w     = 800.0f;
            fi.display_h     = 600.0f;
            fi.mouse_x       = mx;
            fi.mouse_y       = my;
            fi.mouse_down[0] = down;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            dialog = ImGui::FindWindowByName("FFT Parameters##xform_params");
            ImGui::EndFrame();
        };
        // Where the dialog item with `label` is, by hovering over the dialog.
        auto find = [&](const char* label, float& fx, float& fy)
        {
            const ImGuiID id   = ImHashStr(label, 0, dialog->ID);
            const float   step = ImGui::GetFontSize() * 0.5f;
            const ImRect  r    = dialog->InnerRect;
            for (float yy = r.Min.y + 2.0f; yy < r.Max.y; yy += step)
                for (float xx = r.Min.x + 4.0f; xx < r.Max.x; xx += step)
                {
                    frame(xx, yy, false);
                    frame(xx, yy, false);
                    if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == id)
                    {
                        fx = xx;
                        fy = yy;
                        return true;
                    }
                }
            return false;
        };
        auto click = [&](float cx, float cy)
        {
            frame(cx, cy, true);
            frame(cx, cy, false);
            frame(cx, cy, false);
        };

        frame(-1.0f, -1.0f, false);
        ui.apply_menu_transform("FFT");
        frame(-1.0f, -1.0f, false);
        frame(-1.0f, -1.0f, false);
        ASSERT_TRUE(dialog != nullptr && dialog->Active);

        float bx = 0.0f;
        float by = 0.0f;
        if (find("Plot in new subplot (Frequency axis)", bx, by))
            click(bx, by);
        ASSERT_TRUE(find("Apply", bx, by)) << "the Apply button was not found";
        click(bx, by);

        EXPECT_EQ(ax.series().size(), 1u) << "the FFT went onto the time axes";
        ASSERT_EQ(fig.axes().size(), 2u);
        EXPECT_EQ(fig.axes()[1]->xlabel(), "Frequency (Hz)");
        EXPECT_EQ(fig.axes()[1]->series().size(), 1u);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The Custom Formula dialog while a formula is typed: what is below the field keeps its
// place, whatever the formula is, and everything but the list of functions is in view.
TEST(UiShellWelcomeGpu, TheFormulaDialogStaysInPlaceWhileTyping)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(1440, 864));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    for (const int plots : {1, 2})
    {
        SCOPED_TRACE(testing::Message() << plots << " plots");
        const std::vector<float> t{0.0f, 1.0f, 2.0f};
        Figure                   fig(FigureConfig{.width = 1440, .height = 864});
        Axes&                    ax = fig.subplot(plots, 1, 1);
        ax.line(t, std::vector<float>{60.0f, 60.0f, 60.0f}).label("setpoint_C");
        ax.line(t, std::vector<float>{25.0f, 40.0f, 61.0f}).label("temp_C");
        ax.line(t, std::vector<float>{0.0f, 100.0f, 50.0f}).label("duty_pct");
        if (plots == 2)
            fig.subplot(2, 1, 2).line(t, t).label("error");

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 1440, 864));
        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w     = 1440.0f;
        fi.display_h     = 864.0f;
        const auto frame = [&]
        {
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            const ImGuiID under_mouse = ImGui::GetCurrentContext()->HoveredId;
            ImGui::EndFrame();
            return under_mouse;
        };

        struct Places
        {
            float targets = 0.0f, output = 0.0f, name = 0.0f, functions = 0.0f;
        };
        // Where each field begins: the mouse goes down over the dialog.  The bottom of it
        // for a field that is not there.
        const auto places = [&](const char* formula)
        {
            Places out;
            ui.close_transform_dialog();
            frame();
            ui.open_transform_dialog();
            for (int i = 0; i < 4; ++i)
                frame();
            ImGui::GetIO().AddInputCharactersUTF8(formula);
            for (int i = 0; i < 4; ++i)
                frame();
            ImGuiWindow* body = nullptr;
            for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            {
                // Not the windows inside it, which have its name in theirs.
                const std::string_view title = w->Name;
                const size_t           at    = title.find("/##xform_body");
                if (w->Active && at != title.npos && title.find('/', at + 1) == title.npos)
                    body = w;
            }
            EXPECT_NE(body, nullptr) << "dialog not opened";
            if (!body)
                return out;
            EXPECT_EQ(body->ScrollMax.y, 0.0f) << "not all of it is in view";
            const ImGuiID targets   = body->GetID("##xform_targets");
            const ImGuiID name      = body->GetID("##xform_name");
            const ImGuiID functions = body->GetID("Functions and variables");
            const ImGuiID output    = ImHashStr("Same plot", 0, body->GetID("Same plot"));
            fi.mouse_x              = body->Pos.x + 40.0f;
            const auto is_at        = [&](ImGuiID id, float y)
            {
                fi.mouse_y = y;
                return frame() == id;
            };
            float y = body->Pos.y;
            for (const auto& [id, place] : {std::pair{targets, &out.targets},
                                            std::pair{output, &out.output},
                                            std::pair{name, &out.name},
                                            std::pair{functions, &out.functions}})
            {
                while (y < body->Pos.y + body->Size.y && !is_at(id, y))
                    y += 8.0f;
                float top = y;
                while (top > body->Pos.y && is_at(id, top - 1.0f))
                    top -= 1.0f;
                *place = top;
            }
            fi.mouse_x = fi.mouse_y = -FLT_MAX;
            return out;
        };

        const Places empty = places("");
        EXPECT_GT(empty.targets, 0.0f);
        EXPECT_GT(empty.output, empty.targets);
        EXPECT_GT(empty.name, empty.output);
        EXPECT_GT(empty.functions, empty.name);
        for (const char* formula : {"y *",                   // no formula yet
                                    "setpoi",                // a name begun: a long message
                                    "y * 2",                 // on each series
                                    "setpoint_C - temp_C",   // one result: no choice of series
                                    "deriv(y)",              // asks for the unit of x
                                    "deriv(temp_C) * 1.5",   // the same for one result
                                    "sqrt(temp_C - 50)"})    // the preview tells of gaps
        {
            SCOPED_TRACE(formula);
            const Places now = places(formula);
            EXPECT_EQ(now.targets, empty.targets);
            EXPECT_EQ(now.output, empty.output);
            EXPECT_EQ(now.name, empty.name);
            EXPECT_EQ(now.functions, empty.functions);
        }
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Custom Formula... is above the long list of transforms, not below it.
TEST(UiShellWelcomeGpu, TransformsMenuHasTheCustomFormulaAboveTheTransforms)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1);
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        ImGuiIntegration::HeadlessFrameInput fi{};
        ui.new_frame_headless(fi);
        ui.build_ui(fig);
        ImGui::EndFrame();

        std::vector<std::string> labels;
        for (const auto& item : ui.transforms_menu_items())
            labels.push_back(item.label);
        const auto formula = std::find(labels.begin(), labels.end(), "Custom Formula...");
        ASSERT_NE(formula, labels.end());
        ASSERT_GE(formula - labels.begin(), 2);
        ASSERT_GE(labels.end() - formula, 3);
        EXPECT_EQ(*(formula - 2), "Replace Source");
        EXPECT_EQ(*(formula - 1), "") << "a separator";
        EXPECT_EQ(*(formula + 1), "Combine Selected Series");
        EXPECT_EQ(*(formula + 2), "Math");
        EXPECT_EQ(std::count(labels.begin(), labels.end(), "Custom Formula..."), 1);
        EXPECT_FALSE(labels.back().empty()) << "a separator with nothing below";
    }
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// With nothing selected and two series in the plot, a Transforms menu item
// does not transform both; with one selected it transforms that one (QA S2-08).
TEST(UiShellWelcomeGpu, MenuTransformNeedsASelectionWhenThePlotHasSeveralSeries)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        Figure  fig(FigureConfig{.width = 800, .height = 600});
        Axes&   ax = fig.subplot(1, 1, 1);
        Series& a =
            ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 4.0f});
        ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{3.0f, 2.0f, 1.0f});

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        auto frame = [&]()
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            ImGui::EndFrame();
        };

        frame();
        ui.apply_menu_transform("Negate");
        frame();
        EXPECT_EQ(ax.series().size(), 2u) << "nothing selected: no series may be transformed";

        ui.select_series(&fig, &ax, 0, &a, 0);
        frame();
        ui.apply_menu_transform("Negate");
        frame();
        EXPECT_EQ(ax.series().size(), 3u) << "the selected series gets one copy";

        // The same as a command, which says why it cannot run.
        CommandRegistry reg;
        ui.set_command_registry(&reg);
        frame();
        const Command* negate = reg.find("transform.negate");
        ASSERT_NE(negate, nullptr);
        EXPECT_EQ(negate->unavailable_reason(), "");
        EXPECT_EQ(reg.find("transform.combine.ratio")->unavailable_reason(),
                  "Select exactly two series first");
        EXPECT_TRUE(reg.execute("transform.negate"));
        frame();
        EXPECT_EQ(ax.series().size(), 4u);
        ui.set_command_registry(nullptr);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Transforms > Combine makes one series from the selected ones, and the output
// choice in the menu puts it, or any other transform, in a new subplot below
// the source, in its column.
TEST(UiShellWelcomeGpu, TransformsMenuCombinesAndPlotsInANewSubplot)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        const std::vector<float> x{0.0f, 1.0f, 2.0f};
        Figure                   fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 2, 1).line(x, x);
        Axes&   ax = fig.subplot(1, 2, 2);
        Series& a  = ax.line(x, std::vector<float>{5.0f, 5.0f, 5.0f}).label("a");
        Series& b  = ax.line(x, std::vector<float>{1.0f, 2.0f, 3.0f}).label("b");

        UndoManager      undo;
        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_undo_manager(&undo);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        auto frame = [&]()
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            ImGui::EndFrame();
        };
        // What a click on the menu row does; false when it is disabled.
        auto run = [&](const std::string& label)
        {
            const auto items = ui.transforms_menu_items();
            for (const auto& it : items)
            {
                if (it.label == label && it.callback)
                    return it.callback(), true;
                for (const auto& child : it.children)
                    if (child.label == label && child.callback)
                        return child.callback(), true;
            }
            return false;
        };

        frame();
        ui.select_series(&fig, &ax, 1, &a, 0);
        frame();
        EXPECT_FALSE(run("Sum")) << "one series selected";

        ui.selection_context().add_series(&fig, &ax, &ax, 1, &b, 1);
        EXPECT_TRUE(run("a - b"));
        ASSERT_EQ(ax.series().size(), 3u);
        EXPECT_EQ(ax.series()[2]->label(), "a - b");

        EXPECT_TRUE(run("New Subplot"));
        EXPECT_EQ(ui.transform_output(), SeriesTransformMode::NewSubplot);
        EXPECT_TRUE(run("Negate"));
        ASSERT_EQ(fig.axes().size(), 4u);
        EXPECT_EQ(fig.grid_cols(), 2);
        ASSERT_NE(fig.axes()[3], nullptr) << "below the source, in its column";
        EXPECT_EQ(fig.axes()[3]->series().size(), 2u);
        EXPECT_EQ(ax.series().size(), 3u);

        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(fig.grid_rows(), 1);
        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(ax.series().size(), 2u);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Show Spectrum / Show Spectrogram are in the Transforms menu, enabled with
// exactly one target (the selected series, else the only one of the plot), and
// run the command (S5-14).
TEST(UiShellWelcomeGpu, TransformsMenuOffersShowSpectrumForTheSelectedSeries)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        Figure  fig(FigureConfig{.width = 800, .height = 600});
        Axes&   ax = fig.subplot(1, 1, 1);
        Series& a =
            ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 4.0f});
        ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{3.0f, 2.0f, 1.0f});

        CommandRegistry reg;
        int             spectra_run = 0;
        reg.register_command("data.show_spectrum", "Show Spectrum", [&]() { ++spectra_run; });
        reg.register_command("data.show_spectrogram", "Show Spectrogram", []() {});

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_command_registry(&reg);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        auto frame = [&]()
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            ImGui::EndFrame();
        };
        auto find =
            [](const std::vector<ImGuiIntegration::MenuItem>& items, const std::string& label)
        {
            const ImGuiIntegration::MenuItem* found = nullptr;
            for (const auto& it : items)
                if (it.label == label)
                    found = &it;
            return found;
        };

        frame();
        auto        items    = ui.transforms_menu_items();
        const auto* spectrum = find(items, "Show Spectrum");
        ASSERT_NE(spectrum, nullptr);
        EXPECT_FALSE(spectrum->callback) << "nothing selected: the item is disabled";
        ASSERT_TRUE(spectrum->tooltip);
        EXPECT_NE(spectrum->tooltip().find("Select one"), std::string::npos);
        EXPECT_NE(find(items, "Show Spectrogram"), nullptr);

        ui.select_series(&fig, &ax, 0, &a, 0);
        frame();
        items    = ui.transforms_menu_items();
        spectrum = find(items, "Show Spectrum");
        ASSERT_NE(spectrum, nullptr);
        ASSERT_TRUE(spectrum->callback);
        spectrum->callback();
        EXPECT_EQ(spectra_run, 1);

        // The only series of a plot needs no selection, as for the transforms.
        Figure  one(FigureConfig{.width = 800, .height = 600});
        Series& only = one.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f},
                                                 std::vector<float>{0.0f, 1.0f});
        ui.selection_context().clear();
        ImGuiIntegration::HeadlessFrameInput fi{};
        fi.display_w = 800.0f;
        fi.display_h = 600.0f;
        ui.new_frame_headless(fi);
        ui.build_ui(one);
        ImGui::EndFrame();
        items    = ui.transforms_menu_items();
        spectrum = find(items, "Show Spectrum");
        ASSERT_NE(spectrum, nullptr);
        ASSERT_TRUE(spectrum->callback);
        const auto targets = ui.transform_targets();
        ASSERT_EQ(targets.targets.size(), 1u);
        EXPECT_EQ(targets.targets.front().series, &only);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Transforms > Scale... (and Offset, Clamp, FFT) asks for its parameters in a
// dialog of its own.  It was drawn only while Plot > Plot Function... was open,
// so from the menu the item did nothing (QA recheck S5-R1).
TEST(UiShellWelcomeGpu, TransformParamsDialogOpensFromMenuAlone)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        fig.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f, 2.0f},
                                  std::vector<float>{0.0f, 1.0f, 4.0f});

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        for (int frame = 0; frame < 3; ++frame)
        {
            if (frame == 1)
                ui.apply_menu_transform("Scale");   // what the menu item does

            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            EXPECT_FALSE(ui.is_plot_overlay_dialog_open());

            ImGuiWindow* w = ImGui::FindWindowByName("Scale Parameters##xform_params");
            if (frame == 0)
                EXPECT_TRUE(w == nullptr || !w->Active);
            else
            {
                // EXPECT, not ASSERT: the frame must still end below.
                EXPECT_NE(w, nullptr) << "Scale parameters dialog was not drawn";
                EXPECT_TRUE(w != nullptr && w->Active);
            }
            ImGui::EndFrame();
        }
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// A click on the Factor field's -/+ step button only changes the number.
// ImGui::InputFloat returns true for a step click even with EnterReturnsTrue,
// so one click applied Scale to every series and closed the dialog (QA
// branch recheck B-N2).  Enter in the field still applies, also when the
// value was set with the step buttons rather than typed.
TEST(UiShellWelcomeGpu, TransformStepButtonDoesNotApply)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        Figure fig(FigureConfig{.width = 800, .height = 600});
        Axes&  ax = fig.subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 4.0f});
        // True once Scale was applied: a copy was added or the line changed.
        auto applied = [&]
        {
            if (ax.series().size() != 1)
                return true;
            const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
            return line == nullptr || line->y_data()[2] != 4.0f;
        };

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        const char*  kTitle = "Scale Parameters##xform_params";
        ImGuiWindow* dialog = nullptr;
        auto         frame  = [&](float mx, float my, bool down)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w     = 800.0f;
            fi.display_h     = 600.0f;
            fi.mouse_x       = mx;
            fi.mouse_y       = my;
            fi.mouse_down[0] = down;
            ui.new_frame_headless(fi);
            ui.build_ui(fig);
            dialog = ImGui::FindWindowByName(kTitle);
            ImGui::EndFrame();
        };

        frame(-1.0f, -1.0f, false);
        ui.apply_menu_transform("Scale");
        frame(-1.0f, -1.0f, false);
        frame(-1.0f, -1.0f, false);
        ASSERT_TRUE(dialog != nullptr && dialog->Active);

        // The "+" button ends the Factor row: InputFloat pushes the label's ID
        // and submits "-" then "+" at the right end of the item width.
        const ImGuiID plus_id = ImHashStr("+", 0, ImHashStr("Factor", 0, dialog->ID));
        const float   frame_h = ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2.0f;
        float         px      = -1.0f;
        float         py      = -1.0f;
        const ImRect  r       = dialog->InnerRect;
        bool          found   = false;
        for (float y = r.Min.y + 2.0f; !found && y < r.Max.y; y += frame_h * 0.5f)
            for (float x = r.Max.x - 4.0f; !found && x > r.Min.x; x -= frame_h * 0.5f)
            {
                frame(x, y, false);
                frame(x, y, false);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == plus_id)
                {
                    found = true;
                    px    = x;
                    py    = y;
                }
            }
        ASSERT_TRUE(found) << "the Factor + button was not found";

        frame(px, py, true);
        frame(px, py, false);
        frame(px, py, false);
        EXPECT_TRUE(dialog != nullptr && dialog->Active) << "a step click closed the dialog";
        EXPECT_FALSE(applied()) << "a step click applied the transform";

        // Click into the field and press Enter: that applies (and closes).
        frame(r.Min.x + 30.0f, py, true);
        frame(r.Min.x + 30.0f, py, false);
        EXPECT_FALSE(applied());
        ui.add_headless_key_event(257, true);
        frame(-1.0f, -1.0f, false);
        ui.add_headless_key_event(257, false);
        frame(-1.0f, -1.0f, false);
        EXPECT_TRUE(applied()) << "Enter did not apply Scale";
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Esc (app.cancel) puts the Zoom tool back to Pan.  The open Inspector keeps
// a figure / axes / series-browser context selected, and Esc took that for a
// series selection to clear: it cleared nothing and returned before resetting
// the tool, so Zoom stuck after the Inspector had been opened (QA recheck
// S4-R2).  A real series selection is still cleared first.
TEST(UiShellWelcomeGpu, EscLeavesZoomWhileTheInspectorIsOpen)
{
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        FigureRegistry registry;
        auto           owned = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        auto&          ax    = owned->subplot(1, 1, 1);
        auto&          line =
            ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 4.0f});
        Figure*  fig = owned.get();
        FigureId id  = registry.register_figure(std::move(owned));

        Renderer       renderer(backend, tm);
        SessionRuntime session(backend, renderer, registry);
        Figure*        active_figure    = fig;
        FigureId       active_figure_id = id;

        WindowUIContextBuildOptions options;
        options.registry                 = &registry;
        options.theme_mgr                = &tm;
        options.initial_figure_id        = id;
        options.active_figure            = &active_figure;
        options.active_figure_id         = &active_figure_id;
        options.session                  = &session;
        options.create_imgui_integration = true;
        auto ui_ctx                      = build_window_ui_context(options);
        ASSERT_NE(ui_ctx, nullptr);
        ASSERT_NE(ui_ctx->imgui_ui, nullptr);
        auto& ui = *ui_ctx->imgui_ui;
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        // While the Inspector is open it selects the figure (or the axes or the
        // series browser) every frame, by the section shown.
        ui.selection_context().select_figure(fig);
        EXPECT_NE(ui.selection_context().type, ui::SelectionType::None);
        EXPECT_NE(ui.selection_context().type, ui::SelectionType::Series);

        auto& input = ui_ctx->input_handler;
        input.set_tool_mode(ToolMode::BoxZoom);
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("app.cancel"));
        EXPECT_EQ(input.tool_mode(), ToolMode::Pan);

        // With a series selected, the first Esc clears it, the second leaves Zoom.
        input.set_tool_mode(ToolMode::BoxZoom);
        ui.select_series_no_toggle(fig, &ax, 0, &line, 0);
        ASSERT_EQ(ui.selection_context().type, ui::SelectionType::Series);
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("app.cancel"));
        EXPECT_NE(ui.selection_context().type, ui::SelectionType::Series);
        EXPECT_EQ(input.tool_mode(), ToolMode::BoxZoom);
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("app.cancel"));
        EXPECT_EQ(input.tool_mode(), ToolMode::Pan);

        // The Statistics window closes when it has the focus, before the tool changes.
        input.set_tool_mode(ToolMode::BoxZoom);
        ui.open_statistics();
        ImGuiIntegration::HeadlessFrameInput in{};
        in.display_w     = 800.0f;
        in.display_h     = 600.0f;
        const auto frame = [&]
        {
            ui.new_frame_headless(in);
            ui.build_ui(*fig);
            ImGui::EndFrame();
        };
        frame();
        ImGui::SetWindowFocus("Statistics");
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("app.cancel"));
        EXPECT_FALSE(ui.statistics_panel().is_open());
        EXPECT_EQ(input.tool_mode(), ToolMode::BoxZoom);
        ui.open_statistics();
        frame();
        ImGui::SetWindowFocus(nullptr);
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("app.cancel"));
        EXPECT_TRUE(ui.statistics_panel().is_open());
        EXPECT_EQ(input.tool_mode(), ToolMode::Pan);

        ui_ctx.reset();
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
    #else
    GTEST_SKIP() << "No windowing backend";
    #endif
}

// A series selected on one figure stays with that figure.  Switching to
// another tab left it selected, so Show Spectrum and Delete Series on the
// new tab acted on the series of the hidden one (QA S5-05, S5-06).
TEST(UiShellWelcomeGpu, SeriesSelectionIsDroppedWhenAnotherFigureIsActive)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        Figure fig1(FigureConfig{.width = 800, .height = 600});
        fig1.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f, 2.0f},
                                   std::vector<float>{0.0f, 1.0f, 4.0f});
        Figure  fig2(FigureConfig{.width = 800, .height = 600});
        Axes&   ax2 = fig2.subplot(1, 1, 1);
        Series& s2 =
            ax2.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{3.0f, 2.0f, 1.0f});

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        auto frame = [&](Figure& active)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = 800.0f;
            fi.display_h = 600.0f;
            ui.new_frame_headless(fi);
            ui.build_ui(active);
            ImGui::EndFrame();
        };

        // Select the line on the second figure (its tab is active).
        frame(fig2);
        ui.select_series(&fig2, &ax2, 0, &s2, 0);
        frame(fig2);
        EXPECT_EQ(ui.selection_context().type, ui::SelectionType::Series)
            << "the selection must stay while its own figure is active";
        EXPECT_EQ(ui.selection_context().series, &s2);

        // Switch to the first figure's tab: nothing is selected there.
        frame(fig1);
        EXPECT_EQ(ui.selection_context().type, ui::SelectionType::None);
        EXPECT_TRUE(ui.selection_context().selected_series.empty());
        EXPECT_EQ(ui.selection_context().series, nullptr);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

namespace
{

// Records where the sidebar asked it to plot.
class RecordingProvider : public ui::data_sidebar::DataProvider
{
   public:
    std::string_view id() const override { return "test"; }
    std::string_view title() const override { return "Test"; }
    void             list_sources(std::vector<ui::data_sidebar::DataSource>&) override {}
    ui::data_sidebar::PlotResult plot_field(uint64_t,
                                            uint64_t,
                                            const ui::data_sidebar::PlotTarget& t) override
    {
        targets.push_back(t);
        return {true, "Plotted", nullptr};
    }
    std::vector<ui::data_sidebar::PlotTarget> targets;
};

}   // namespace

// A Data-panel field dropped on the plot of a pane that is not the active
// one is plotted there, not into the active pane's figure (QA S2-02).
TEST(UiShellWelcomeGpu, DataFieldDropLandsInThePaneUnderTheMouse)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        // Figure 0 is active in the left pane, figure 1 is in the right one.
        Figure left(FigureConfig{.width = 800, .height = 600});
        Axes&  left_ax = left.subplot(1, 1, 1);
        left_ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
        Figure right(FigureConfig{.width = 800, .height = 600});
        Axes&  right_ax = right.subplot(1, 1, 1);
        right_ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{1.0f, 0.0f});

        ui::data_sidebar::DataSidebar sidebar;
        auto*                         provider = static_cast<RecordingProvider*>(
            sidebar.model().add_provider(std::make_unique<RecordingProvider>()));
        sidebar.model().set_target_provider(
            [&]
            {
                ui::data_sidebar::PlotTarget t;   // the active figure's plot
                t.axes      = &left_ax;
                t.figure_id = 0;
                return t;
            });

        DockSystem dock;
        dock.split_right(1, 0.5f);

        // The window's input handler follows the active figure.
        InputHandler input;
        input.set_figure(&left);

        ImGuiIntegration ui;
        ui.set_theme_manager(&tm);
        ui.set_input_handler(&input);
        ui.set_data_sidebar(&sidebar);
        ui.set_dock_system(&dock);
        series_ops::Host host;
        host.figure_ids = [] { return std::vector<FigureId>{0, 1}; };
        host.figure     = [&](FigureId id) -> Figure* {
            return id == 0 ? &left : id == 1 ? &right : nullptr;
        };
        ui.set_series_ops_host(host);
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        std::vector<ui::data_sidebar::DataFieldDragPayload> payload(1);
        payload[0].source_key = 7;
        payload[0].field_key  = 9;

        Rect canvas{};
        auto frame = [&](float mx, float my, bool down, bool drag)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w     = 800.0f;
            fi.display_h     = 600.0f;
            fi.mouse_x       = mx;
            fi.mouse_y       = my;
            fi.mouse_down[0] = down;
            ui.new_frame_headless(fi);
            if (drag
                && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern
                                              | ImGuiDragDropFlags_SourceNoPreviewTooltip))
            {
                ImGui::SetDragDropPayload(ui::data_sidebar::DATA_FIELD_DRAG_TYPE,
                                          payload.data(),
                                          payload.size() * sizeof(payload[0]));
                ImGui::EndDragDropSource();
            }
            ui.build_ui(left);
            ImGui::EndFrame();
            canvas = ui.get_layout_manager().canvas_rect();
            // Lay the panes and their plots out the way the window does.
            dock.update_layout(canvas);
            for (const SplitPane* pane : dock.split_view().all_panes())
            {
                Rect b = pane->content_bounds();
                (pane->figure_index() == 0 ? left_ax : right_ax)
                    .set_viewport(Rect{b.x + 20.0f, b.y + 20.0f, b.w - 40.0f, b.h - 40.0f});
            }
        };

        frame(-1.0f, -1.0f, false, false);
        ASSERT_GT(canvas.w, 100.0f);
        const SplitPane* right_pane = dock.split_view().pane_for_figure(1);
        ASSERT_NE(right_pane, nullptr);
        const Rect  rb = right_pane->content_bounds();
        const float mx = rb.x + rb.w * 0.5f;
        const float my = rb.y + rb.h * 0.5f;

        const auto spot = ui.canvas_spot_at(left, mx, my);
        EXPECT_EQ(spot.figure, &right);
        EXPECT_EQ(spot.axes, static_cast<AxesBase*>(&right_ax));

        frame(mx, my, true, true);
        frame(mx, my, true, true);
        frame(mx, my, false, false);   // release: the drop

        ASSERT_EQ(provider->targets.size(), 1u) << "the field was not dropped";
        EXPECT_EQ(provider->targets[0].axes, &right_ax)
            << "plotted into the active pane's figure, not the one under the mouse";
        EXPECT_EQ(provider->targets[0].figure_id, 1u);

        // Several fields at once.
        payload.push_back(payload[0]);
        payload[1].field_key = 10;
        frame(mx, my, false, false);
        frame(mx, my, true, true);
        frame(mx, my, true, true);
        frame(mx, my, false, false);
        ASSERT_EQ(provider->targets.size(), 3u);
        EXPECT_EQ(provider->targets[1].axes, &right_ax);
        EXPECT_EQ(provider->targets[2].axes, &right_ax);
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// The commands make the spectrum of one curve: with more selected they say of which.
TEST(UiShellWelcomeGpu, ASpectrumOfSeveralSelectedCurvesSaysWhichOneItIsOf)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    {
        FigureRegistry registry;
        auto           owned = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        Axes&          ax    = owned->subplot(1, 1, 1);
        std::vector<float> x(256);
        std::vector<float> y(256);
        for (size_t i = 0; i < x.size(); ++i)
        {
            x[i] = 0.01f * static_cast<float>(i);
            y[i] = std::sin(x[i]);
        }
        Series&        speed   = ax.line(x, y).label("speed");
        Series&        current = ax.line(x, y).label("current");
        Figure*        fig     = owned.get();
        const FigureId id      = registry.register_figure(std::move(owned));

        Renderer       renderer(backend, tm);
        SessionRuntime session(backend, renderer, registry);
        Figure*        active_figure    = fig;
        FigureId       active_figure_id = id;

        WindowUIContextBuildOptions options;
        options.registry                 = &registry;
        options.theme_mgr                = &tm;
        options.initial_figure_id        = id;
        options.active_figure            = &active_figure;
        options.active_figure_id         = &active_figure_id;
        options.session                  = &session;
        options.create_imgui_integration = true;
        auto ui_ctx                      = build_window_ui_context(options);
        ASSERT_NE(ui_ctx, nullptr);
        ASSERT_NE(ui_ctx->imgui_ui, nullptr);
        auto& ui = *ui_ctx->imgui_ui;
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        ImGuiIntegration::HeadlessFrameInput in{};
        in.display_w = 800.0f;
        in.display_h = 600.0f;
        ui.new_frame_headless(in);
        ui.build_ui(*fig);
        ImGui::EndFrame();

        auto& toasts = ui_ctx->toasts;
        for (const char* command : {"data.show_spectrum", "data.show_spectrogram"})
        {
            SCOPED_TRACE(command);
            auto& selection = ui.selection_context();
            selection.select_series(fig, &ax, 0, &current, 1);
            toasts.clear();
            ASSERT_TRUE(ui_ctx->cmd_registry.execute(command));
            EXPECT_TRUE(toasts.empty()) << toasts.toasts().back().title;

            selection.add_series(fig, &ax, &ax, 0, &speed, 0);
            const size_t figures = registry.all_ids().size();
            ASSERT_TRUE(ui_ctx->cmd_registry.execute(command));
            EXPECT_EQ(registry.all_ids().size(), figures);   // the tab it has already
            ASSERT_EQ(toasts.size(), 1u);
            const ui::Toast& toast = toasts.toasts().front();
            EXPECT_EQ(toast.kind, ui::ToastKind::Info);
            EXPECT_NE(toast.title.find(" of current"), std::string::npos) << toast.title;
            EXPECT_NE(toast.detail.find("one curve at a time"), std::string::npos) << toast.detail;
        }

        ui_ctx.reset();
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Two plots of heater.csv are two tabs of their own name, which follow the file that takes
// its place.  Ctrl+click on a legend entry selects the curve, with Shift one more.
TEST(UiShellWelcomeGpu, TabsOfOneFileHaveANumberAndLegendEntriesSelect)
{
    namespace fs = std::filesystem;
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    const fs::path dir = fs::temp_directory_path() / "spectra_test_numbered_tabs";
    fs::create_directories(dir);
    const std::string heater = (dir / "heater.csv").string();
    const std::string run2   = (dir / "run2.csv").string();
    std::ofstream(heater) << "t,v,w\n0,1,5\n1,2,6\n2,4,7\n";
    std::ofstream(run2) << "t,v,w\n0,3,5\n1,2,4\n2,1,3\n";

    {
        FigureRegistry registry;
        const FigureId id = registry.register_figure(
            std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600}));
        registry.get(id)->subplot(1, 1, 1);

        Renderer       renderer(backend, tm);
        SessionRuntime session(backend, renderer, registry);
        Figure*        active_figure    = registry.get(id);
        FigureId       active_figure_id = id;

        WindowUIContextBuildOptions options;
        options.registry                 = &registry;
        options.theme_mgr                = &tm;
        options.initial_figure_id        = id;
        options.active_figure            = &active_figure;
        options.active_figure_id         = &active_figure_id;
        options.session                  = &session;
        options.create_imgui_integration = true;
        auto ui_ctx                      = build_window_ui_context(options);
        ASSERT_NE(ui_ctx, nullptr);
        ASSERT_NE(ui_ctx->imgui_ui, nullptr);
        auto& ui  = *ui_ctx->imgui_ui;
        auto& mgr = *ui_ctx->fig_mgr;
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));
        ImGui::GetIO().ConfigMacOSXBehaviors = false;   // Ctrl is Ctrl
        ImGuiIntegration::HeadlessFrameInput in{};
        in.display_w     = 800.0f;
        in.display_h     = 600.0f;
        const auto frame = [&]()
        {
            Figure& shown = *mgr.active_figure();
            ui.new_frame_headless(in);
            ui.build_ui(shown);
            const Rect canvas = ui.get_layout_manager().canvas_rect();
            for (const auto& axes : shown.axes())
                axes->set_viewport(canvas);
            ImGui::EndFrame();
            ui_ctx->dock_system.update_layout(canvas);   // as the window does
        };

        CsvPlotRequest request;
        request.path   = heater;
        request.data   = std::make_shared<const CsvData>(parse_csv(heater));
        request.y_cols = {1, 2};
        request.layout = CsvPlotLayout::NewFigure;
        for (int i = 0; i < 3; ++i)
            ui.csv_plot_callback()(request);
        const auto titles = [&]()
        {
            std::vector<std::string> out;
            for (const FigureId f : mgr.figure_ids())
                out.push_back(mgr.get_title(f));
            return out;
        };
        using Titles = std::vector<std::string>;
        ASSERT_EQ(titles(), (Titles{"heater", "heater (2)", "heater (3)"}));
        mgr.set_title(mgr.figure_ids()[1], "heater cold");   // typed

        ui.replace_csv_file(heater, run2);
        for (int i = 0; i < 500 && titles()[0] == "heater"; ++i)
        {
            frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const Titles replaced{"run2", "heater cold", "run2 (2)"};
        EXPECT_EQ(titles(), replaced);
        ASSERT_TRUE(ui_ctx->undo_mgr.undo());
        EXPECT_EQ(titles(), (Titles{"heater", "heater cold", "heater (3)"}));
        ASSERT_TRUE(ui_ctx->undo_mgr.redo());
        EXPECT_EQ(titles(), replaced);

        // The legend of the tab in front.
        Figure& shown           = *mgr.active_figure();
        shown.legend().visible  = true;
        shown.legend().position = LegendPosition::TopLeft;
        const auto& series      = shown.axes()[0]->series();
        ASSERT_EQ(series.size(), 2u);
        for (int i = 0; i < 4; ++i)
            frame();
        const std::string legend =
            ui_ctx->data_interaction->legend().window_name(reinterpret_cast<uintptr_t>(&shown), 0);
        const ImGuiWindow* box = ImGui::FindWindowByName(legend.c_str());
        ASSERT_NE(box, nullptr);
        constexpr int SHIFT = 1;
        constexpr int CTRL  = 2;
        const auto    click = [&](int row, int mods)
        {
            in.mouse_x = box->Pos.x + box->Size.x * 0.5f;
            in.mouse_y = box->Pos.y + box->Size.y * (row == 0 ? 0.3f : 0.7f);
            ui.add_headless_key_event(static_cast<int>(ImGuiKey_None), false, mods);
            frame();
            in.mouse_down[0] = true;
            frame();
            in.mouse_down[0] = false;
            frame();
            frame();
        };
        const auto selected = [&]()
        {
            std::vector<const Series*> out;
            for (const auto& entry : ui.selection_context().selected_series)
                out.push_back(entry.series);
            return out;
        };
        using Selected  = std::vector<const Series*>;
        const Series* a = series[0].get();
        const Series* b = series[1].get();
        click(0, CTRL);
        EXPECT_EQ(selected(), Selected{a});
        click(1, CTRL);
        EXPECT_EQ(selected(), Selected{b}) << "only the one clicked";
        EXPECT_EQ(ui.selection_context().series_index, 1);
        click(0, CTRL | SHIFT);
        EXPECT_EQ(selected(), (Selected{b, a}));
        click(0, CTRL | SHIFT);
        EXPECT_EQ(selected(), Selected{b});
        click(1, CTRL);   // as on the curve: once more takes it back
        EXPECT_TRUE(selected().empty());
        EXPECT_TRUE(a->visible());
        EXPECT_TRUE(b->visible());

        ui_ctx.reset();
    }

    std::error_code ec;
    fs::remove_all(dir, ec);
    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

// Figure::axes() has no axes where the plot is 3D, and all_axes() none where it is
// 2D: what goes to "the first plot" did nothing in a figure with both.
TEST(UiShellWelcomeGpu, TheFirstPlotOfAMixedFigureTakesWhatHasNoPlotOfItsOwn)
{
    VulkanBackend backend;
    if (!backend.init(true))
        GTEST_SKIP() << "No Vulkan device";
    ASSERT_TRUE(backend.create_offscreen_framebuffer(800, 600));

    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        const int       cell_2d = 3 - cell_3d;
        FigureRegistry  registry;
        SeriesClipboard clipboard;
        auto            owned = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        Figure*         fig   = owned.get();
        Axes3D&         in3d  = fig->subplot3d(1, 2, cell_3d);
        Axes&           in2d  = fig->subplot(1, 2, cell_2d);
        const FigureId  id    = registry.register_figure(std::move(owned));

        Renderer       renderer(backend, tm);
        SessionRuntime session(backend, renderer, registry);
        Figure*        active_figure    = fig;
        FigureId       active_figure_id = id;

        WindowUIContextBuildOptions options;
        options.registry                 = &registry;
        options.theme_mgr                = &tm;
        options.initial_figure_id        = id;
        options.active_figure            = &active_figure;
        options.active_figure_id         = &active_figure_id;
        options.session                  = &session;
        options.series_clipboard         = &clipboard;
        options.create_imgui_integration = true;
        auto ui_ctx                      = build_window_ui_context(options);
        ASSERT_NE(ui_ctx, nullptr);
        ASSERT_NE(ui_ctx->imgui_ui, nullptr);
        auto& ui = *ui_ctx->imgui_ui;
        ASSERT_TRUE(ui.init_headless(backend, 800, 600));

        // Paste goes to the first plot of either kind.
        AxesBase& first = cell_3d == 1 ? static_cast<AxesBase&>(in3d) : in2d;
        Figure    source;
        clipboard.copy(source.subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f},
                                                    std::vector<float>{0.0f, 1.0f}));
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("series.paste"));
        EXPECT_EQ(first.series().size(), 1u);
        EXPECT_EQ(in2d.series().size() + in3d.series().size(), 1u);

        // A line at y = 0 and the 2D axes settings need a 2D one.
        const size_t before = in2d.series().size();
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("plot.hline_zero"));
        EXPECT_EQ(in2d.series().size(), before + 1);
        EXPECT_TRUE(ui_ctx->cmd_registry.execute("axes.edit_properties"));
        EXPECT_EQ(ui.selection_context().axes, &in2d);
        EXPECT_EQ(ui.selection_context().axes_index, cell_2d - 1);

        // So does a field let go over the 3D plot.
        std::vector<Axes*> dropped;
        ui.add_canvas_drop_target("TEST_DROP",
                                  [&](const void*, size_t, Axes* ax) { dropped.push_back(ax); });
        const auto frame = [&](float x, float y, bool down)
        {
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w     = 800.0f;
            fi.display_h     = 600.0f;
            fi.mouse_x       = x;
            fi.mouse_y       = y;
            fi.mouse_down[0] = down;
            ui.new_frame_headless(fi);
            if (down
                && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern
                                              | ImGuiDragDropFlags_SourceNoPreviewTooltip))
            {
                ImGui::SetDragDropPayload("TEST_DROP", &id, sizeof(id));
                ImGui::EndDragDropSource();
            }
            ui.build_ui(*fig);
            ImGui::EndFrame();
        };
        frame(-1.0f, -1.0f, false);
        const Rect canvas = ui.get_layout_manager().canvas_rect();
        const Rect half{canvas.x, canvas.y, canvas.w * 0.5f, canvas.h};
        in3d.set_viewport(half);
        in2d.set_viewport(Rect{half.x + half.w, half.y, half.w, half.h});
        const float x = half.x + half.w * 0.5f;
        const float y = half.y + half.h * 0.5f;
        frame(x, y, true);
        frame(x, y, true);
        frame(x, y, false);
        EXPECT_EQ(dropped, std::vector<Axes*>{&in2d});

        ui_ctx.reset();
    }

    ui::ThemeManager::set_current(nullptr);
    backend.shutdown();
}

#endif   // SPECTRA_USE_IMGUI
