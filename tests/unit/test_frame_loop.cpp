// The frame loop of an app with open windows: when a window is drawn, at which
// size, and with what.  Needs a display (run under xvfb-run).

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <filesystem>
#include <iterator>
#include <memory>
#include <vector>

#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/window/window_manager.hpp"
#include "ui/workspace/document_session.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>
#endif

using namespace spectra;

#if defined(SPECTRA_USE_GLFW) && defined(SPECTRA_USE_IMGUI)

namespace
{

bool has_display()
{
    const char* x = std::getenv("DISPLAY");
    const char* w = std::getenv("WAYLAND_DISPLAY");
    return (x && *x) || (w && *w);
}

class FrameLoop : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!has_display())
            GTEST_SKIP() << "No display (run under xvfb-run)";
        app_     = std::make_unique<App>(AppConfig{.headless = false, .socket_path = ""});
        auto& ax = app_->figure({.width = 640, .height = 480}).subplot(1, 1, 1);
        line_ =
            &ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 0.0f});
        app_->init_runtime();
        if (!app_->backend() || app_->backend()->swapchain_width() == 0 || !app_->session()
            || !app_->window_manager())
            GTEST_SKIP() << "No windowed Vulkan backend";
        settle();
    }

    void TearDown() override
    {
        if (app_)
            app_->shutdown_runtime();
        app_.reset();
    }

    WindowContext& window() { return *app_->window_manager()->windows().front(); }

    // One event of the real key callback, then enough frames for what it opens.
    void key_event(int key, int action, int mods)
    {
        auto*      glfw = static_cast<GLFWwindow*>(window().glfw_window);
        const auto cb   = glfwSetKeyCallback(glfw, nullptr);
        glfwSetKeyCallback(glfw, cb);
        ASSERT_NE(cb, nullptr);
        cb(glfw, key, glfwGetKeyScancode(key), action, mods);
    }
    void press(int key, int mods = 0)
    {
        key_event(key, GLFW_PRESS, mods);
        key_event(key, GLFW_RELEASE, mods);
        for (int i = 0; i < 12; ++i)
        {
            app_->session()->redraw_tracker().mark_dirty("test");
            app_->step();
        }
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window().imgui_context));
    }
    // Name of the window with the keyboard; "" = the plot.
    static std::string focused()
    {
        const ImGuiWindow* w = ImGui::GetCurrentContext()->NavWindow;
        return w ? w->RootWindow->Name : "";
    }

    // Until nothing is left to draw.
    void settle()
    {
        for (int i = 0; i < 200; ++i)
        {
            app_->step();
            if (app_->session()->redraw_tracker().is_idle())
                return;
        }
        ADD_FAILURE() << "the window never comes to rest";
    }

    std::unique_ptr<App> app_;
    LineSeries*          line_ = nullptr;
};

}   // namespace

TEST_F(FrameLoop, AnUncoveredWindowKeepsItsSwapchain)
{
    const auto before     = window().swapchain.swapchain;
    window().needs_resize = true;   // what the expose event sets
    app_->session()->redraw_tracker().mark_dirty("test");
    app_->step();
    EXPECT_EQ(window().swapchain.swapchain, before);
}

TEST_F(FrameLoop, AWindowThatRestsAfterAResizeHasItsLastSize)
{
    auto* glfw = static_cast<GLFWwindow*>(window().glfw_window);
    for (int i = 0; i <= 20; ++i)
    {
        glfwSetWindowSize(glfw, 900 + 7 * i, 640 + 3 * i);
        app_->step();
    }
    settle();
    int w = 0;
    int h = 0;
    glfwGetFramebufferSize(glfw, &w, &h);
    EXPECT_EQ(w, 1040);
    EXPECT_EQ(h, 700);
    EXPECT_EQ(window().swapchain.extent.width, static_cast<uint32_t>(w));
    EXPECT_EQ(window().swapchain.extent.height, static_cast<uint32_t>(h));
    EXPECT_FALSE(window().swapchain_dirty || window().swapchain_invalidated);
}

// The wait for the display comes before the input is read, not between reading it
// and drawing, so a pan stays closer to the pointer.
TEST_F(FrameLoop, TheNextImageIsThereBeforeTheInputIsRead)
{
    settle();
    window().resize_time = std::chrono::steady_clock::now();
    app_->session()->redraw_tracker().mark_dirty("test");
    app_->step();
    EXPECT_FALSE(window().image_acquired) << "the next size would replace it";

    window().resize_time = {};
    app_->session()->redraw_tracker().mark_dirty("test");
    app_->step();
    EXPECT_TRUE(window().image_acquired);

    // An image that is not drawn into after all.
    glfwSetWindowSize(static_cast<GLFWwindow*>(window().glfw_window), 900, 700);
    settle();
    EXPECT_EQ(window().swapchain.extent.width, 900u);
    EXPECT_FALSE(window().image_acquired) << "kept while the window rests";
}

// Windows keeps the event loop to itself while a window is dragged; the frames
// drawn meanwhile show data that arrives.
TEST_F(FrameLoop, AFrameDuringAWindowDragShowsNewData)
{
    line_->set_thread_safe(true);
    settle();
    line_->append(3.0f, 1.0f);
    ASSERT_EQ(line_->x_data().size(), 3u);
    app_->window_manager()->request_interactive_frame();
    EXPECT_EQ(line_->x_data().size(), 4u);
}

// Live data of a tab behind another one kept the window drawing at the full
// frame rate.
TEST_F(FrameLoop, DataForAHiddenTabIsStoredWithoutAFrame)
{
    line_->set_thread_safe(true);
    auto&          figs   = *window().ui_ctx->fig_mgr;
    const FigureId live   = window().active_figure_id;
    const FigureId front  = figs.create_figure({.width = 640, .height = 480});
    const auto     append = [&]
    {
        const size_t n = line_->x_data().size();
        line_->append(static_cast<float>(n), 1.0f);
        app_->step();
        EXPECT_EQ(line_->x_data().size(), n + 1);
        return !app_->session()->redraw_tracker().is_idle();
    };
    const auto show = [&](FigureId id)
    {
        figs.queue_switch(id);
        app_->session()->redraw_tracker().mark_dirty("test");
        app_->step();
        settle();
        EXPECT_EQ(window().active_figure_id, id);
    };
    show(front);
    EXPECT_FALSE(append());
    show(live);
    EXPECT_TRUE(append());
    settle();

    // Both on screen.
    ASSERT_NE(window().ui_ctx->dock_system.split_figure_right(front, live), nullptr);
    show(front);
    EXPECT_TRUE(append());
}

// The legend, data tips, cursor and plugin overlays are drawn where the plot is
// in the same frame, also while a resize or a panel moves it.
TEST_F(FrameLoop, OverlaysAreDrawnWhereThePlotIsInTheSameFrame)
{
    Rect overlay{};
    app_->window_manager()->overlay_registry().register_overlay(
        "test",
        [&overlay](const OverlayDrawContext& c)
        { overlay = Rect{c.viewport_x, c.viewport_y, c.viewport_w, c.viewport_h}; });
    const auto& ax    = *app_->figure_registry().get(window().active_figure_id)->axes()[0];
    const auto  check = [&](const char* what)
    {
        const Rect first = ax.viewport();
        bool       moved = false;
        for (int i = 0; i < 30; ++i)
        {
            app_->session()->redraw_tracker().mark_dirty("test");
            app_->step();
            const Rect vp = ax.viewport();
            moved         = moved || vp.w != first.w;
            ASSERT_FLOAT_EQ(overlay.x, vp.x) << what << ", frame " << i;
            ASSERT_FLOAT_EQ(overlay.w, vp.w) << what << ", frame " << i;
            ASSERT_FLOAT_EQ(overlay.h, vp.h) << what << ", frame " << i;
        }
        EXPECT_TRUE(moved) << what;
    };
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("panel.toggle_inspector"));
    check("inspector");
    glfwSetWindowSize(static_cast<GLFWwindow*>(window().glfw_window), 1100, 800);
    check("resize");
    app_->window_manager()->overlay_registry().unregister_overlay("test");
}

// A program with its own loop around step().
TEST_F(FrameLoop, WhatAProgramChangesBetweenStepsIsDrawn)
{
    const RedrawTracker& tracker = app_->session()->redraw_tracker();
    line_->append(3.0f, 1.0f);
    app_->step();
    EXPECT_FALSE(tracker.is_idle()) << "new samples";
    settle();
    app_->figure_registry().get(window().active_figure_id)->axes_mut()[0]->xlim(0.0, 2.0);
    app_->step();
    EXPECT_FALSE(tracker.is_idle()) << "new limits";
    settle();   // nothing more changes: it rests again
}

TEST_F(FrameLoop, AStepWithNothingToDrawTakesNoLongerThanAFrame)
{
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i)
        app_->step();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
}

TEST_F(FrameLoop, ATextFieldWithTheFocusOnlyBlinks)
{
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("app.command_palette"));
    app_->session()->redraw_tracker().mark_dirty("test");
    auto* context = static_cast<ImGuiContext*>(window().imgui_context);
    ImGui::SetCurrentContext(context);
    const auto run = [&](std::chrono::milliseconds time)
    {
        const int  first = ImGui::GetFrameCount();
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < time)
            app_->step();
        ImGui::SetCurrentContext(context);
        return ImGui::GetFrameCount() - first;
    };
    run(std::chrono::milliseconds(700));   // the palette opens
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    const int frames = run(std::chrono::seconds(1));
    EXPECT_GE(frames, 3) << "the caret does not blink";
    EXPECT_LE(frames, 12) << "drawn all the time";
}

// Ctrl+B opens the Data sidebar with the caret in its search field; the next
// Ctrl+B has to close it.
TEST_F(FrameLoop, ShortcutsWorkWhileATextFieldHasTheFocus)
{
    auto*      glfw = static_cast<GLFWwindow*>(window().glfw_window);
    const auto cb   = glfwSetKeyCallback(glfw, nullptr);
    glfwSetKeyCallback(glfw, cb);
    ASSERT_NE(cb, nullptr);
    const auto press = [&](int key)
    {
        cb(glfw, key, glfwGetKeyScancode(key), GLFW_PRESS, GLFW_MOD_CONTROL);
        cb(glfw, key, glfwGetKeyScancode(key), GLFW_RELEASE, GLFW_MOD_CONTROL);
        for (int i = 0; i < 30; ++i)
        {
            app_->session()->redraw_tracker().mark_dirty("test");
            app_->step();
        }
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window().imgui_context));
        return ImGui::GetIO().WantTextInput;
    };
    auto&      ui      = *window().ui_ctx;
    const auto sidebar = [&] { return ui.app_shell->panel_visible("core.data"); };
    ASSERT_FALSE(sidebar());
    EXPECT_TRUE(press(GLFW_KEY_B)) << "the search field has no focus";
    ASSERT_TRUE(sidebar());
    // Ctrl+A is the field's; Ctrl+T is not.
    press(GLFW_KEY_A);
    const size_t figures = ui.fig_mgr->count();
    press(GLFW_KEY_T);
    EXPECT_EQ(ui.fig_mgr->count(), figures + 1);
    press(GLFW_KEY_B);
    EXPECT_FALSE(sidebar());
}

// ─── The keyboard alone: menus and panels ────────────────────────────────────

TEST_F(FrameLoop, F10AndAltOpenTheMenusAndTheArrowsWalkThroughThem)
{
    const auto& imgui = *window().ui_ctx->imgui_ui;
    const auto  menu  = [&] { return imgui.open_menu_label(); };
    press(GLFW_KEY_F10);
    ASSERT_EQ(menu(), "File");
    EXPECT_NE(ImGui::GetCurrentContext()->NavId, 0u) << "no row is chosen";
    EXPECT_TRUE(ImGui::GetCurrentContext()->NavCursorVisible);
    press(GLFW_KEY_RIGHT);
    EXPECT_EQ(menu(), "Edit");
    press(GLFW_KEY_LEFT);
    press(GLFW_KEY_LEFT);   // round to the last one
    EXPECT_FALSE(menu().empty());
    EXPECT_NE(menu(), "File");
    press(GLFW_KEY_RIGHT);
    EXPECT_EQ(menu(), "File");
    press(GLFW_KEY_F10);
    EXPECT_EQ(menu(), "");

    press(GLFW_KEY_LEFT_ALT);
    EXPECT_EQ(menu(), "File");
    press(GLFW_KEY_LEFT_ALT);
    EXPECT_EQ(menu(), "");
    press(GLFW_KEY_LEFT_ALT);
    press(GLFW_KEY_ESCAPE);
    EXPECT_EQ(menu(), "");

    // The shortcuts of the plot work again.
    const bool grid = app_->figure_registry().get(window().active_figure_id)->axes()[0]
                          ->grid_enabled();
    press(GLFW_KEY_G);
    EXPECT_NE(
        app_->figure_registry().get(window().active_figure_id)->axes()[0]->grid_enabled(),
        grid);
}

TEST_F(FrameLoop, AltWithAnythingElseOpensNoMenu)
{
    const auto& imgui = *window().ui_ctx->imgui_ui;
    key_event(GLFW_KEY_LEFT_ALT, GLFW_PRESS, 0);
    press(GLFW_KEY_LEFT_SHIFT, GLFW_MOD_ALT);
    key_event(GLFW_KEY_LEFT_ALT, GLFW_RELEASE, GLFW_MOD_ALT);
    press(GLFW_KEY_LEFT_CONTROL);
    EXPECT_FALSE(imgui.is_menu_open());

    // In the palette's search field Alt is no command either.
    press(GLFW_KEY_K, GLFW_MOD_CONTROL);
    ASSERT_TRUE(ImGui::GetIO().WantTextInput);
    press(GLFW_KEY_LEFT_ALT);
    EXPECT_FALSE(imgui.is_menu_open());
    EXPECT_TRUE(window().ui_ctx->cmd_palette.is_open());
}

// The choice went into the submenu on the way and never came past it.
TEST_F(FrameLoop, ArrowsPassASubmenuAndRightOpensIt)
{
    const auto& imgui = *window().ui_ctx->imgui_ui;
    const auto  depth = [] { return ImGui::GetCurrentContext()->OpenPopupStack.Size; };
    press(GLFW_KEY_F10);
    while (imgui.open_menu_label() != "View")
    {
        ASSERT_TRUE(imgui.is_menu_open());
        press(GLFW_KEY_RIGHT);
        ASSERT_NE(imgui.open_menu_label(), "File") << "no View menu";
    }
    int opened = 0;
    for (int row = 0; row < 40 && opened == 0; ++row)
    {
        ASSERT_EQ(depth(), 1) << "row " << row;
        press(GLFW_KEY_RIGHT);
        if (depth() == 2)
            ++opened;
        else   // that went to the next menu: back, and one row further
        {
            press(GLFW_KEY_LEFT);
            ASSERT_EQ(imgui.open_menu_label(), "View");
            for (int i = 0; i <= row; ++i)
                press(GLFW_KEY_DOWN);
        }
    }
    ASSERT_EQ(opened, 1) << "no submenu in View";
    press(GLFW_KEY_LEFT);
    EXPECT_EQ(depth(), 1);
    EXPECT_EQ(imgui.open_menu_label(), "View");
    press(GLFW_KEY_DOWN);
    EXPECT_EQ(depth(), 1);
    press(GLFW_KEY_ESCAPE);
    EXPECT_FALSE(imgui.is_menu_open());
}

TEST_F(FrameLoop, F6GoesThroughThePanelsAndBackToThePlot)
{
    auto&       ui    = *window().ui_ctx;
    const auto& imgui = *ui.imgui_ui;
    ASSERT_TRUE(ui.cmd_registry.execute("panel.toggle_inspector"));
    ASSERT_TRUE(ui.cmd_registry.execute("panel.toggle_data_sidebar"));
    ASSERT_TRUE(ui.cmd_registry.execute("panel.toggle_timeline"));
    settle();
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window().imgui_context));
    ImGui::FocusWindow(nullptr);

    press(GLFW_KEY_F6);
    EXPECT_EQ(focused(), "##data_sidebar");
    EXPECT_TRUE(ImGui::GetIO().WantTextInput) << "the search field has the caret";
    press(GLFW_KEY_F6);
    EXPECT_EQ(focused(), "##timeline_panel");
    press(GLFW_KEY_F6);
    EXPECT_EQ(focused(), "##inspector");
    EXPECT_TRUE(ImGui::GetCurrentContext()->NavCursorVisible);
    const ImGuiID first = ImGui::GetCurrentContext()->NavId;
    EXPECT_NE(first, 0u);
    press(GLFW_KEY_TAB);
    EXPECT_NE(ImGui::GetCurrentContext()->NavId, first);

    // The letters are the panel's now, and so is Delete.
    Axes&      ax   = *app_->figure_registry().get(window().active_figure_id)->axes()[0];
    const bool grid = ax.grid_enabled();
    press(GLFW_KEY_G);
    press(GLFW_KEY_DELETE);
    EXPECT_EQ(ax.grid_enabled(), grid);
    EXPECT_EQ(ax.series().size(), 1u);

    press(GLFW_KEY_F6);
    EXPECT_FALSE(imgui.panel_has_keys());
    EXPECT_EQ(focused(), "");
    press(GLFW_KEY_G);
    EXPECT_NE(ax.grid_enabled(), grid);

    press(GLFW_KEY_F6, GLFW_MOD_SHIFT);
    EXPECT_EQ(focused(), "##inspector");
    press(GLFW_KEY_ESCAPE);
    EXPECT_FALSE(imgui.panel_has_keys());
    EXPECT_EQ(focused(), "");
}

// Dragging the only tab out made a new window without the open panels and
// closed the old one.
TEST_F(FrameLoop, TheOnlyTabTakesItsWindowAlong)
{
    const uint32_t id   = window().id;
    auto*          glfw = static_cast<GLFWwindow*>(window().glfw_window);
    int            w    = 0;
    int            h    = 0;
    glfwGetWindowSize(glfw, &w, &h);
    app_->session()->queue_detach({window().active_figure_id, 400, 300, "A", 70, 60});
    app_->session()->redraw_tracker().mark_dirty("test");
    app_->step();
    settle();
    ASSERT_EQ(app_->window_manager()->windows().size(), 1u);
    ASSERT_EQ(window().id, id);
    int x  = 0;
    int y  = 0;
    int w2 = 0;
    int h2 = 0;
    glfwGetWindowPos(glfw, &x, &y);
    glfwGetWindowSize(glfw, &w2, &h2);
    EXPECT_EQ(x, 70);
    EXPECT_EQ(y, 60);
    EXPECT_EQ(w2, w);
    EXPECT_EQ(h2, h);
}

// Two displays of different scale: each window is drawn at its own.
TEST_F(FrameLoop, EachWindowHasTheScaleOfItsDisplay)
{
    auto figure = std::make_unique<Figure>(FigureConfig{.width = 900, .height = 700});
    figure->subplot(1, 1, 1);
    const Figure&  shown = *figure;
    WindowManager& wm    = *app_->window_manager();
    WindowContext* second =
        wm.create_window_with_ui(900,
                                 700,
                                 "second",
                                 app_->figure_registry().register_figure(std::move(figure)));
    ASSERT_NE(second, nullptr);
    settle();
    ui::ThemeManager& theme = *window().ui_ctx->theme_mgr;
    const auto        look  = [&](const WindowContext& w)
    {
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(w.imgui_context));
        return std::pair{ImGui::GetStyle().FontScaleMain, theme.ui_scale()};
    };
    const float margin = shown.axes()[0]->viewport().x;

    second->ui_ctx->imgui_ui->set_display_scale(2.0f);
    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_EQ(look(window()), std::pair(1.0f, 1.0f));
    EXPECT_EQ(look(*second), std::pair(2.0f, 2.0f));
    EXPECT_GT(shown.axes()[0]->viewport().x, margin * 1.5f) << "the plot's margins and text";
    // A tab torn out of it gets a window that is not scaled twice.
    EXPECT_EQ(wm.new_window_size(&shown, second), std::pair(450u, 350u));
    EXPECT_EQ(wm.new_window_size(&shown, &window()), std::pair(900u, 700u));

    // The setting goes on top of it, and is saved without it.
    look(*second);
    theme.set_ui_scale(1.25f);
    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_EQ(look(window()), std::pair(1.25f, 1.25f));
    EXPECT_EQ(look(*second), std::pair(2.5f, 2.5f));
    EXPECT_FLOAT_EQ(theme.user_ui_scale(), 1.25f);
    theme.set_ui_scale(1.0f);
}

// Lines and markers of a plot too, where the display's scale is not the backend's.
TEST_F(FrameLoop, PlotLinesHaveTheScaleOfTheDisplay)
{
    // Below its smallest size at 200 % the window would grow, and a new size brings
    // the scale of the display back that the test runs on.
    glfwSetWindowSize(static_cast<GLFWwindow*>(window().glfw_window), 900, 700);
    for (int i = 0; i < 200 && window().pending_width != 900u; ++i)
        app_->step();
    ASSERT_EQ(window().pending_width, 900u);
    settle();

    ASSERT_EQ(app_->backend()->pixel_scale(), 1.0f);
    EXPECT_EQ(app_->renderer()->stroke_scale(), window().ui_ctx->imgui_ui->display_scale());
    window().ui_ctx->imgui_ui->set_display_scale(2.0f);
    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_EQ(app_->renderer()->stroke_scale(), 2.0f);

    // The setting is for the interface only.
    ui::ThemeManager& theme = *window().ui_ctx->theme_mgr;
    theme.set_ui_scale(1.25f);
    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_EQ(app_->renderer()->stroke_scale(), 2.0f);
    theme.set_ui_scale(1.0f);
}

// The title bar that Spectra draws itself on the window of a detached panel.
TEST_F(FrameLoop, APanelWindowHasTheScaleOfItsDisplay)
{
    ImVec2         content;
    ImVec2         padding;
    WindowManager& wm    = *app_->window_manager();
    WindowContext* panel = wm.create_panel_window(640,
                                                  480,
                                                  "panel",
                                                  [&]
                                                  {
                                                      content = ImGui::GetWindowPos();
                                                      padding = ImGui::GetStyle().WindowPadding;
                                                  });
    ASSERT_NE(panel, nullptr);
    const auto id    = panel->id;
    const auto frame = [&]
    {
        app_->session()->redraw_tracker().mark_dirty("test");
        app_->step();
    };
    panel->ui_ctx->imgui_ui->set_display_scale(1.0f);
    frame();
    frame();
    EXPECT_EQ(content.y, 32.0f);
    EXPECT_EQ(padding.x, 8.0f);

    panel->ui_ctx->imgui_ui->set_display_scale(2.0f);
    frame();
    frame();
    EXPECT_EQ(content.y, 64.0f);
    EXPECT_EQ(padding.x, 16.0f);

    // The close button takes clicks where it is drawn: here it is 576..632 by
    // 4..60, and at 100 % it would be 608..636 by 2..30.
    const auto open = [&]
    {
        const auto& all = wm.windows();
        return std::any_of(all.begin(), all.end(), [&](const auto* w) { return w->id == id; });
    };
    const auto mouse = [&](bool down)
    {
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(panel->imgui_context));
        ImGui::GetIO().AddMousePosEvent(590.0f, 50.0f);
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        frame();
    };
    mouse(false);
    ASSERT_TRUE(open());
    for (int i = 0; i < 3 && open(); ++i)
        mouse(true);
    settle();
    EXPECT_FALSE(open());
}

// Each window is drawn for what happens in it.
TEST_F(FrameLoop, WhatHappensInOneWindowDoesNotDrawTheOther)
{
    auto  figure = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    auto& other  = figure->subplot(1, 1, 1);
    auto& live   = other.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    live.set_thread_safe(true);
    WindowManager& wm = *app_->window_manager();
    WindowContext* second =
        wm.create_window_with_ui(640,
                                 480,
                                 "second",
                                 app_->figure_registry().register_figure(std::move(figure)));
    ASSERT_NE(second, nullptr);
    settle();

    struct Frames
    {
        int first  = 0;
        int second = 0;
    };
    const auto count = [](const WindowContext& w)
    {
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(w.imgui_context));
        return ImGui::GetFrameCount();
    };
    const auto drawn_by = [&](const std::function<void()>& change)
    {
        const Frames before{count(window()), count(*second)};
        change();
        settle();
        return Frames{count(window()) - before.first, count(*second) - before.second};
    };
    drawn_by([] {});   // what is left of opening the window

    Frames drawn = drawn_by(
        [&]
        {
            auto*      glfw  = static_cast<GLFWwindow*>(window().glfw_window);
            const auto moved = glfwSetCursorPosCallback(glfw, nullptr);
            glfwSetCursorPosCallback(glfw, moved);
            moved(glfw, 300.0, 200.0);
        });
    EXPECT_GT(drawn.first, 0) << "pointer over the first window";
    EXPECT_EQ(drawn.second, 0) << "pointer over the first window";

    drawn = drawn_by([&] { live.append(2.0f, 1.0f); });
    EXPECT_EQ(drawn.first, 0) << "samples in the second window";
    EXPECT_GT(drawn.second, 0) << "samples in the second window";

    // What is done in one window and changes the other shows there too.
    bool changed = false;
    wm.overlay_registry().register_overlay("test",
                                           [&](const OverlayDrawContext&)
                                           {
                                               if (!std::exchange(changed, true))
                                                   other.xlim(0.0, 0.5);
                                           });
    drawn = drawn_by([&] { app_->session()->redraw_tracker().mark_dirty("test", window().id); });
    wm.overlay_registry().unregister_overlay("test");
    EXPECT_TRUE(changed);
    EXPECT_GT(drawn.second, 0) << "changed by the first window";
}

// The pointer leaves the bar and the wheel turns before the next frame.
TEST_F(FrameLoop, AWheelStepRightAfterLeavingAPanelZoomsThePlot)
{
    auto* glfw = static_cast<GLFWwindow*>(window().glfw_window);
    glfwFocusWindow(glfw);
    settle();
    Axes&       ax     = *app_->figure_registry().get(window().active_figure_id)->axes_mut()[0];
    const Rect  vp     = ax.viewport();
    const auto  before = ax.x_limits();
    const float cx     = vp.x + vp.w * 0.5f;
    const float cy     = vp.y + vp.h * 0.5f;
    glfwSetCursorPos(glfw, cx, cy);
    settle();
    double x = 0.0;
    double y = 0.0;
    glfwGetCursorPos(glfw, &x, &y);
    if (std::abs(x - cx) > 2.0 || std::abs(y - cy) > 2.0)
        GTEST_SKIP() << "the display does not let the pointer be moved";

    const auto moved = glfwSetCursorPosCallback(glfw, nullptr);
    glfwSetCursorPosCallback(glfw, moved);
    const auto wheel = glfwSetScrollCallback(glfw, nullptr);
    glfwSetScrollCallback(glfw, wheel);
    moved(glfw, 60.0, 8.0);   // on the bar at the top
    app_->step();
    ASSERT_TRUE(window().ui_ctx->imgui_ui->wants_capture_mouse());
    wheel(glfw, 0.0, 1.0);
    settle();
    const auto after = ax.x_limits();
    EXPECT_LT(after.max - after.min, before.max - before.min);
}

// Images the closed window still renders are finished in the background: the
// other windows do not stand still for them.
TEST_F(FrameLoop, ClosingAWindowDoesNotWaitForItsImages)
{
    namespace fs = std::filesystem;
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("app.new_window"));
    settle();
    WindowManager& wm = *app_->window_manager();
    ASSERT_EQ(wm.window_count(), 2u);
    WindowContext& closing = *wm.windows().back();

    const fs::path dir = fs::temp_directory_path() / "spectra_frame_loop_exports";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto written = [&dir]
    { return std::distance(fs::directory_iterator(dir), fs::directory_iterator()); };
    for (int i = 0; i < 4; ++i)
        closing.ui_ctx->export_dialog.start_export(
            *app_->figure_registry().get(closing.active_figure_id),
            {},
            (dir / (std::to_string(i) + ".png")).string());
    wm.destroy_window(closing.id);
    EXPECT_LT(written(), 4);
    app_->shutdown_runtime();
    EXPECT_EQ(written(), 4);
    fs::remove_all(dir);
}

// Making a device can stop the drawing of every window for some frames.
TEST_F(FrameLoop, AnImageIsRenderedOnTheDeviceOfTheWindow)
{
    auto&         windows = *static_cast<VulkanBackend*>(app_->backend());
    VulkanBackend image;
    const bool    shared = image.share_device(windows);
    ASSERT_TRUE(image.init(true));
    EXPECT_EQ(image.device() == windows.device(), shared);
    EXPECT_NE(image.graphics_queue(), windows.graphics_queue());
    ASSERT_TRUE(image.create_offscreen_framebuffer(64, 64));
    image.shutdown();

    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_FALSE(windows.is_device_lost());
    if (!shared)
        GTEST_SKIP() << "The device has one graphics queue: an image gets its own device";
}

TEST_F(FrameLoop, AFigureDeletedWhileItsImageIsRenderedIsStillWritten)
{
    const auto png = std::filesystem::temp_directory_path() / "spectra_frame_loop_deleted.png";
    std::filesystem::remove(png);
    WindowUIContext& ui = *window().ui_ctx;
    app_->figure_registry().get(window().active_figure_id)->save_png(png.string());
    app_->step();   // starts the render
    ui.fig_mgr->queue_close_keep_window(ui.fig_mgr->active_index());
    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_EQ(ui.fig_mgr->count(), 0u);
    app_->shutdown_runtime();
    EXPECT_TRUE(std::filesystem::exists(png));
    std::filesystem::remove(png);
}

#else

TEST(FrameLoop, NeedsGlfwAndImGui)
{
    GTEST_SKIP();
}

#endif
