// Welcome screen (no figure open): the command palette opened with Ctrl+K /
// Tools > Command Palette is drawn, and the no-shell menus come from the shared
// menu model (issue #107). Needs a Vulkan device for ImGuiIntegration.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/figure.hpp>
    #include <spectra/figure_registry.hpp>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "render/renderer.hpp"
    #include "render/vulkan/vk_backend.hpp"
    #include "ui/commands/command_palette.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/app/window_ui_context_builder.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/shell/menu_bar.hpp"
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
        auto&          line  = ax.line(std::vector<float>{0.0f, 1.0f, 2.0f},
                                 std::vector<float>{0.0f, 1.0f, 4.0f});
        Figure*        fig   = owned.get();
        FigureId       id    = registry.register_figure(std::move(owned));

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
        Figure fig2(FigureConfig{.width = 800, .height = 600});
        Axes&   ax2 = fig2.subplot(1, 1, 1);
        Series& s2  = ax2.line(std::vector<float>{0.0f, 1.0f, 2.0f},
                              std::vector<float>{3.0f, 2.0f, 1.0f});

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

#endif   // SPECTRA_USE_IMGUI
