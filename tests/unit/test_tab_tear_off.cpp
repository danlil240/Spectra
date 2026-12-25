// A tab dragged out of its window.  The window manager must not get hold of the
// card on the cursor: it gives it the focus, and GLFW then reports the held
// button as released (GNOME: the drag ended as soon as it left the window).
// The windowed tests need a display (run under xvfb-run).

#include <gtest/gtest.h>

#if defined(SPECTRA_USE_IMGUI) && defined(SPECTRA_USE_GLFW)

    #include <spectra/app.hpp>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>

    #include <chrono>
    #include <cmath>
    #include <cstdlib>
    #include <memory>
    #include <optional>
    #include <thread>
    #include <vector>

    #include <imgui.h>

    #include "platform/wayland_tab_drag.hpp"
    #include "render/vulkan/window_context.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/figures/tab_drag_controller.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/window/window_manager.hpp"
    #include "ui/window/window_placement.hpp"

    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
    #ifdef SPECTRA_TEST_HAS_X11
        #define GLFW_EXPOSE_NATIVE_X11
        #include <GLFW/glfw3native.h>
    #endif

using namespace spectra;

namespace
{

class TabTearOff : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        const char* x = std::getenv("DISPLAY");
        if (!x || !*x)
            GTEST_SKIP() << "No X display (run under xvfb-run)";
        app_     = std::make_unique<App>(AppConfig{.headless = false, .socket_path = ""});
        auto& ax = app_->figure({.width = 640, .height = 480}).subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 0.0f});
        app_->init_runtime();
        if (!app_->backend() || app_->backend()->swapchain_width() == 0 || !app_->window_manager())
            GTEST_SKIP() << "No windowed Vulkan backend";
        app_->step();
        wm_ = app_->window_manager();
    }

    void TearDown() override
    {
        if (app_)
            app_->shutdown_runtime();
        app_.reset();
    }

    // What GLFW does when the source window loses the focus, or the user lets go.
    void report_release()
    {
        auto*              win      = static_cast<GLFWwindow*>(wm_->windows().front()->glfw_window);
        GLFWmousebuttonfun callback = glfwSetMouseButtonCallback(win, nullptr);
        glfwSetMouseButtonCallback(win, callback);
        ASSERT_NE(callback, nullptr);
        callback(win, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    }

    std::pair<int, int> step_until_drawn_at_its_size(WindowContext& wctx)
    {
        int fb_w = 0, fb_h = 0;
        for (int i = 0; i < 50; ++i)
        {
            app_->session()->redraw_tracker().mark_dirty("tear-off test");
            app_->step();
            glfwGetFramebufferSize(static_cast<GLFWwindow*>(wctx.glfw_window), &fb_w, &fb_h);
            if (i > 1 && wctx.swapchain.extent.width == static_cast<uint32_t>(fb_w)
                && wctx.swapchain.extent.height == static_cast<uint32_t>(fb_h))
                break;
        }
        return {fb_w, fb_h};
    }

    std::unique_ptr<App> app_;
    WindowManager*       wm_ = nullptr;
};

// The desktop's side of a drag on native Wayland.
class FakeWaylandDrag : public platform::WaylandTabDrag
{
   public:
    void set_dragging(bool) override {}
    bool left_button_down() const override { return down; }
    bool cursor_in(GLFWwindow* window, double& x, double& y) const override
    {
        x = cursor_x;
        y = cursor_y;
        return window && window == over;
    }
    bool cursor_from_pressed(GLFWwindow* window, double& x, double& y) const override
    {
        x = cursor_x;
        y = cursor_y;
        return window && window == pressed;
    }
    bool show_card(GLFWwindow* window, int, int y) override
    {
        card   = window;
        hold_y = y;
        return true;
    }
    void hide_card() override { card = nullptr; }
    bool can_show(GLFWwindow*) const override { return showable; }
    bool card_shown() const override { return card != nullptr; }
    void forget(GLFWwindow* window) override { forgotten = window; }

    bool        down      = true;
    bool        showable  = true;
    GLFWwindow* over      = nullptr;
    GLFWwindow* pressed   = nullptr;
    GLFWwindow* card      = nullptr;
    GLFWwindow* forgotten = nullptr;
    double      cursor_x  = 0.0;
    double      cursor_y  = 0.0;
    int         hold_y    = 0;
};

}   // namespace

TEST_F(TabTearOff, AReleaseWithTheButtonStillDownDoesNotEndTheDrag)
{
    std::optional<bool> down = true;
    wm_->set_left_button_query([&] { return down; });
    wm_->begin_mouse_release_tracking();
    wm_->request_preview_window(280, 200, 900, 300, "Figure 1");
    wm_->process_deferred_preview();
    // A busy desktop moves the focus late.
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    report_release();
    EXPECT_TRUE(wm_->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT)) << "the tab fell off the cursor";

    down = false;
    report_release();
    EXPECT_FALSE(wm_->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT));
    wm_->end_mouse_release_tracking();
}

// Through XWayland at 200 % the title did not fit in its strip.
TEST_F(TabTearOff, TheTitleStripGrowsWithTheDisplayScale)
{
    auto  owned = std::make_unique<FakeWaylandDrag>();
    auto* drag  = owned.get();
    wm_->set_wayland_drag(std::move(owned));
    for (const float scale : {1.0f, 2.0f})
    {
        for (WindowContext* wctx : wm_->windows())
            wctx->ui_ctx->imgui_ui->set_display_scale(scale);
        wm_->request_preview_window(280, 200, 900, 300, "Figure 1");
        wm_->process_deferred_preview();
        WindowContext* preview = wm_->preview_window();
        ASSERT_NE(preview, nullptr);
        // Its new size first: with that the scale is read from the display again.
        step_until_drawn_at_its_size(*preview);
        preview->ui_ctx->imgui_ui->set_display_scale(scale);
        app_->session()->redraw_tracker().mark_dirty("tear-off test");
        app_->step();

        // The line below the title reaches the right edge of the card.
        ImGuiContext* current = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(preview->imgui_context));
        const ImDrawData* drawn = ImGui::GetDrawData();
        ASSERT_NE(drawn, nullptr);
        const auto line_at = [&](float y)
        {
            for (const ImDrawList* list : drawn->CmdLists)
                for (const ImDrawVert& v : list->VtxBuffer)
                    if (std::abs(v.pos.y - y) < 1.5f && v.pos.x > drawn->DisplaySize.x - 4.0f)
                        return true;
            return false;
        };
        const float strip = static_cast<float>(TEAR_OFF_CARD_TITLE_H) * scale;
        EXPECT_TRUE(line_at(strip)) << "at " << scale;
        EXPECT_EQ(line_at(28.0f), scale == 1.0f);
        ImGui::SetCurrentContext(current);

        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
        wm_->request_preview_window(280, 200, 900, 300, "Figure 1");
        wm_->process_deferred_preview();
        EXPECT_EQ(drag->hold_y, static_cast<int>(strip) / 2) << "held elsewhere than by its title";
        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
    }
}

// Figure::axes() has no axes where the plot is 3D: the card of a figure whose
// first plot is 3D ended the program.
TEST_F(TabTearOff, TheCardShowsTheFirst2DPlotOfAMixedFigure)
{
    wm_->set_left_button_query([] { return std::optional<bool>(true); });
    WindowUIContext& ui  = *wm_->windows().front()->ui_ctx;
    auto*            tab = ui.imgui_ui->tab_drag_controller();
    ASSERT_NE(tab, nullptr);
    for (const int cell_3d : {1, 2})
    {
        SCOPED_TRACE(cell_3d);
        const FigureId id  = ui.fig_mgr->create_figure(FigureConfig{});
        Figure*        fig = app_->figure_registry().get(id);
        ASSERT_NE(fig, nullptr);
        fig->axes_mut().clear();
        fig->subplot3d(1, 2, cell_3d)
            .line3d(std::vector<float>{0.0f, 1.0f},
                    std::vector<float>{0.0f, 1.0f},
                    std::vector<float>{0.0f, 1.0f});
        fig->subplot(1, 2, 3 - cell_3d)
            .line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f})
            .color(Color{1.0f, 0.0f, 1.0f});

        // Held, with the card open.
        wm_->begin_mouse_release_tracking();
        tab->on_mouse_down(1, id, 300.0f, 60.0f);
        ASSERT_EQ(tab->dragged_figure(), id);
        wm_->request_preview_window(280, 200, 900, 300, "Figure 2");
        wm_->process_deferred_preview();
        WindowContext* preview = wm_->preview_window();
        ASSERT_NE(preview, nullptr);
        app_->session()->redraw_tracker().mark_dirty("tear-off test");
        app_->step();
        ASSERT_EQ(tab->dragged_figure(), id);

        ImGuiContext* current = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(preview->imgui_context));
        const ImDrawData* drawn = ImGui::GetDrawData();
        ASSERT_NE(drawn, nullptr);
        int line = 0;
        for (const ImDrawList* list : drawn->CmdLists)
            for (const ImDrawVert& v : list->VtxBuffer)
                line += (v.col & IM_COL32(255, 255, 255, 0)) == IM_COL32(255, 0, 255, 0) ? 1 : 0;
        EXPECT_GT(line, 0) << "the 2D plot's line is not on the card";
        ImGui::SetCurrentContext(current);

        tab->cancel();
        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
    }
}

// Another shape than the last card: its picture was cut off or smeared.
TEST_F(TabTearOff, TheCardIsDrawnAtTheSizeOfItsWindow)
{
    for (const auto& [w, h] : {std::pair{320u, 192u}, std::pair{240u, 240u}})
    {
        wm_->request_preview_window(w, h, 900, 300, "Figure 1");
        wm_->process_deferred_preview();
        WindowContext* preview = wm_->preview_window();
        ASSERT_NE(preview, nullptr);
        const auto [fb_w, fb_h] = step_until_drawn_at_its_size(*preview);
        EXPECT_GE(fb_w, static_cast<int>(w));
        EXPECT_EQ(preview->swapchain.extent.width, static_cast<uint32_t>(fb_w));
        EXPECT_EQ(preview->swapchain.extent.height, static_cast<uint32_t>(fb_h));
        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
    }
}

// Nothing to ask (Windows): the release counts.
TEST_F(TabTearOff, AReleaseCountsWhereTheButtonCannotBeAsked)
{
    wm_->set_left_button_query([]() -> std::optional<bool> { return std::nullopt; });
    wm_->begin_mouse_release_tracking();
    report_release();
    EXPECT_FALSE(wm_->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT));
    wm_->end_mouse_release_tracking();
}

// Shown as a window of its own the card would take the focus, and be anywhere.
TEST_F(TabTearOff, OnWaylandTheDesktopNeverSeesTheCardAsAWindow)
{
    auto  owned = std::make_unique<FakeWaylandDrag>();
    auto* drag  = owned.get();
    wm_->set_wayland_drag(std::move(owned));
    EXPECT_FALSE(wm_->preview_on_screen());
    for (int i = 0; i < 2; ++i)   // the window is used again for the next drag
    {
        wm_->request_preview_window(280, 200, 900, 300, "Figure 1");
        wm_->process_deferred_preview();
        WindowContext* preview = wm_->preview_window();
        ASSERT_NE(preview, nullptr);
        auto* card = static_cast<GLFWwindow*>(preview->glfw_window);
        EXPECT_EQ(drag->card, card);
        EXPECT_EQ(glfwGetWindowAttrib(card, GLFW_VISIBLE), GLFW_FALSE);
        EXPECT_TRUE(wm_->preview_on_screen());
        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
        EXPECT_EQ(drag->card, nullptr);
        EXPECT_FALSE(wm_->preview_on_screen()) << "a frame for it can block";
    }
}

// GNOME 46 shows no card that was in another window before.
TEST_F(TabTearOff, OnWaylandAnotherWindowGetsANewCard)
{
    auto  owned = std::make_unique<FakeWaylandDrag>();
    auto* drag  = owned.get();
    wm_->set_wayland_drag(std::move(owned));
    const auto card_of_a_drag = [&]
    {
        wm_->request_preview_window(280, 200, 900, 300, "Figure 1");
        wm_->process_deferred_preview();
        const WindowContext* preview = wm_->preview_window();
        const uint32_t       id      = preview ? preview->id : 0;
        EXPECT_NE(drag->card, nullptr);
        app_->step();
        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
        return id;
    };
    const uint32_t first = card_of_a_drag();
    ASSERT_NE(first, 0u);
    EXPECT_EQ(card_of_a_drag(), first) << "making one takes time";
    drag->showable        = false;
    const uint32_t second = card_of_a_drag();
    EXPECT_NE(second, 0u);
    EXPECT_NE(second, first);
}

TEST_F(TabTearOff, OnWaylandOnlyTheMouseItselfEndsTheDrag)
{
    auto  owned = std::make_unique<FakeWaylandDrag>();
    auto* drag  = owned.get();
    wm_->set_wayland_drag(std::move(owned));
    wm_->begin_mouse_release_tracking();
    report_release();   // GLFW's, as the focus moved
    EXPECT_TRUE(wm_->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT)) << "the tab fell off the cursor";
    drag->down = false;
    drag->on_released();
    EXPECT_FALSE(wm_->is_mouse_button_held(GLFW_MOUSE_BUTTON_LEFT));
    wm_->end_mouse_release_tracking();
}

// GLFW keeps the last place the mouse had in each window: a drop outside of all
// of them would go to one it was over before.
TEST_F(TabTearOff, OnWaylandTheCursorIsInOneWindowOnly)
{
    auto  owned = std::make_unique<FakeWaylandDrag>();
    auto* drag  = owned.get();
    wm_->set_wayland_drag(std::move(owned));
    WindowContext* other = wm_->create_window(320, 240, "Other");
    ASSERT_NE(other, nullptr);
    WindowContext* source = wm_->windows().front();
    drag->pressed         = static_cast<GLFWwindow*>(source->glfw_window);
    drag->cursor_x        = -300.0;
    drag->cursor_y        = 40.0;

    double x = 0.0, y = 0.0;
    EXPECT_TRUE(wm_->drag_cursor_in(*source, x, y)) << "how far outside is known here";
    EXPECT_DOUBLE_EQ(x, -300.0);
    EXPECT_FALSE(wm_->drag_cursor_in(*other, x, y));

    drag->over     = static_cast<GLFWwindow*>(other->glfw_window);
    drag->cursor_x = 100.0;
    EXPECT_TRUE(wm_->drag_cursor_in(*other, x, y));
    EXPECT_DOUBLE_EQ(x, 100.0);
    EXPECT_FALSE(wm_->drag_cursor_in(*source, x, y));

    auto* closed = static_cast<GLFWwindow*>(other->glfw_window);
    wm_->destroy_window(other->id);
    EXPECT_EQ(drag->forgotten, closed) << "its surface would be used after it is gone";
}

    #ifdef SPECTRA_TEST_HAS_X11
TEST_F(TabTearOff, TheWindowManagerLeavesThePreviewAlone)
{
        #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
    if (glfwGetPlatform() != GLFW_PLATFORM_X11)
        GTEST_SKIP() << "Not on X11";
        #endif
    const auto unmanaged = [](GLFWwindow* win)
    {
        XWindowAttributes a{};
        XGetWindowAttributes(glfwGetX11Display(), glfwGetX11Window(win), &a);
        return a.override_redirect != False;
    };
    // Twice: the window is used again for the next drag.
    for (int drag = 0; drag < 2; ++drag)
    {
        wm_->request_preview_window(280, 200, 900, 300, "Figure 1");
        wm_->process_deferred_preview();
        WindowContext* preview = wm_->preview_window();
        ASSERT_NE(preview, nullptr);
        EXPECT_TRUE(unmanaged(static_cast<GLFWwindow*>(preview->glfw_window)));
        wm_->request_destroy_preview();
        wm_->process_deferred_preview();
    }
    EXPECT_FALSE(unmanaged(static_cast<GLFWwindow*>(wm_->windows().front()->glfw_window)));
}
    #endif

// The new window opens where the tab was let go: its tab is under the cursor.
TEST(TabTearOffDrop, OpensWithTheTabUnderTheCursor)
{
    WindowManager     windows;
    TabDragController drag;
    drag.set_window_manager(&windows);
    windows.begin_mouse_release_tracking();   // stands for a held button: there is no window
    float x = 0.0f, y = 0.0f;
    drag.set_on_drop_outside(
        [&](FigureId, float sx, float sy)
        {
            x = sx;
            y = sy;
        });

    drag.on_mouse_down(1, 7, 300.0f, 60.0f);
    ASSERT_TRUE(drag.is_active());
    drag.set_drop_anchor(110.0f, 60.0f);
    drag.update(340.0f, 60.0f, true, 840.0f, 460.0f);
    ASSERT_TRUE(drag.is_dragging());
    drag.update(-200.0f, 100.0f, false, 300.0f, 500.0f);
    EXPECT_FALSE(drag.is_active());
    EXPECT_FLOAT_EQ(x, 190.0f);
    EXPECT_FLOAT_EQ(y, 440.0f);
}

#else

TEST(TabTearOff, SkippedWithoutWindows)
{
    GTEST_SKIP() << "ImGui or GLFW not enabled";
}

#endif
