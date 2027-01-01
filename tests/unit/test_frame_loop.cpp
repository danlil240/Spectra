// The frame loop of an app with open windows: when a window is drawn, at which
// size, and with what.  Needs a display (run under xvfb-run).

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/frame.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <filesystem>
#include <iterator>
#include <memory>
#include <thread>
#include <vector>

#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/docking/dock_arrange.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/window/window_manager.hpp"
#include "ui/workspace/document_session.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
    #ifdef _WIN32
        #ifndef NOMINMAX
            #define NOMINMAX
        #endif
        #define GLFW_EXPOSE_NATIVE_WIN32
        #include <GLFW/glfw3native.h>
    #endif
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>
    #ifdef _WIN32
        #include <backends/imgui_impl_vulkan.h>
    #endif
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
        // Not a number of steps: with several windows one can take less than 1 ms,
        // and a new window fades in for some tenths of a second.
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(5))
        {
            app_->step();
            if (app_->session()->redraw_tracker().is_idle())
                return;
        }
        ADD_FAILURE() << "the window never comes to rest";
    }

    Figure& figure() { return *app_->figure_registry().get(window().active_figure_id); }

    WindowContext* open_second_window()
    {
        auto second = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
        second->subplot(1, 1, 1);
        return app_->window_manager()->create_window_with_ui(
            640,
            480,
            "second",
            app_->figure_registry().register_figure(std::move(second)));
    }

    // Gives the Topics panel a window of its own.
    ImGuiViewport* take_topics_out()
    {
        if (!window().ui_ctx->cmd_registry.execute("panel.toggle_topics"))
            return nullptr;
        settle();
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window().imgui_context));
        ImGuiWindow* topics = ImGui::FindWindowByName("Topics");
        if (!topics)
            return nullptr;
        ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), topics);
        app_->session()->redraw_tracker().mark_dirty("test");
        settle();
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window().imgui_context));
        for (ImGuiViewport* v : ImGui::GetPlatformIO().Viewports)
            if (v != ImGui::GetMainViewport() && v->RendererUserData)
                return v;
        return nullptr;
    }

    static int frames_of(const WindowContext& w)
    {
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(w.imgui_context));
        return ImGui::GetFrameCount();
    }

    // Counts its frames from here on.
    std::shared_ptr<int> animate(float fps)
    {
        auto ticks              = std::make_shared<int>(0);
        figure().anim_.fps      = fps;
        figure().anim_.on_frame = [ticks, this](Frame&)
        {
            ++*ticks;
            line_->set_y(std::vector<float>{0.0f, 0.1f * static_cast<float>(*ticks), 0.0f});
        };
        window().ui_ctx->timeline_editor.play();
        app_->session()->redraw_tracker().mark_dirty("test");
        for (int i = 0; i < 10; ++i)
            app_->step();
        *ticks = 0;
        return ticks;
    }

    // What the callback of an animation was told.  It is called while the animation
    // stands still too, so calls say nothing.
    struct Clock
    {
        float time     = 0.0f;
        float earliest = 1e9f;   // since it was torn off
        bool  paused   = true;
    };
    static std::shared_ptr<Clock> show_clock(Figure& fig)
    {
        auto clock = std::make_shared<Clock>();
        fig.animate()
            .fps(50.0f)
            .on_frame(
                [clock](Frame& f)
                {
                    clock->time     = f.elapsed_seconds();
                    clock->earliest = std::min(clock->earliest, clock->time);
                    clock->paused   = f.paused;
                })
            .play();
        return clock;
    }

    // A second tab without an animation, behind the one that is shown.
    void add_tab()
    {
        const FigureId shown = window().active_figure_id;
        FigureManager& figs  = *window().ui_ctx->fig_mgr;
        auto           still = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
        still->subplot(1, 1, 1);
        figs.add_figure(app_->figure_registry().register_figure(std::move(still)), FigureState{});
        figs.switch_to(shown);
        app_->session()->redraw_tracker().mark_dirty("test");
        app_->step();
        ASSERT_EQ(window().active_figure_id, shown);
        ASSERT_EQ(window().assigned_figures.size(), 2u);
    }

    // As a drag of its tab out of the first window.
    WindowContext* tear_off(FigureId id)
    {
        app_->session()->queue_detach({id, 400, 300, "A", 70, 60});
        app_->session()->redraw_tracker().mark_dirty("test");
        app_->step();
        for (WindowContext* w : app_->window_manager()->windows())
            if (w != &window() && w->active_figure_id == id)
                return w;
        return nullptr;
    }

    void run_for(double seconds)
    {
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::duration<double>(seconds))
            app_->step();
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

// An animation of 20 fps drew its window at every refresh of the display.
TEST_F(FrameLoop, AnAnimationIsDrawnAtItsOwnRate)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    const auto ticks  = animate(20.0f);
    const int  before = frames_of(window());
    const int  other  = frames_of(*second);
    const auto start  = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
        app_->step();
    EXPECT_NEAR(*ticks, 20, 4);
    EXPECT_LE(frames_of(window()) - before, *ticks + 3);
    EXPECT_LE(frames_of(*second) - other, 3);
}

// An animation that names no rate ran at 60 fps on a display of 120 Hz.
TEST_F(FrameLoop, AnAnimationWithoutARateFollowsTheDisplay)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    Figure& other = *app_->figure_registry().get(second->active_figure_id);
    other.axes_mut()[0]->line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    other.animate().on_frame([](Frame&) {}).play();
    second->ui_ctx->timeline_editor.play();
    const auto  ticks  = animate(AnimationBuilder::DISPLAY_RATE);
    const float hz     = app_->window_manager()->refresh_rate(window());
    const int   before = frames_of(window());
    const int   beside = frames_of(*second);
    const auto  start  = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
        app_->step();
    EXPECT_GE(hz, 24.0f);
    EXPECT_NEAR(*ticks, hz, hz * 0.15f);
    EXPECT_NEAR(frames_of(window()) - before, hz, hz * 0.15f);
    EXPECT_NEAR(frames_of(*second) - beside, hz, hz * 0.15f);
}

// The display is late with an image for one window: the animation in the other lost
// a frame each time, and both ran at 96 instead of 120 fps.
TEST_F(FrameLoop, AWindowThatWaitsForItsDisplayDoesNotHoldUpTheOther)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    Figure& other = *app_->figure_registry().get(second->active_figure_id);
    other.axes_mut()[0]->line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    other.animate().fps(50.0f).on_frame([](Frame&) {}).play();
    second->ui_ctx->timeline_editor.play();
    const auto ticks = animate(50.0f);

    // As if all images of the second window were still with the display.
    auto& vk = static_cast<VulkanBackend&>(*app_->backend());
    vkDeviceWaitIdle(vk.device());
    if (second->image_acquired)
        app_->step();
    vkDeviceWaitIdle(vk.device());
    ASSERT_FALSE(second->image_acquired);
    const VkFence held = second->in_flight_fences[second->current_flight_frame];
    ASSERT_EQ(vkResetFences(vk.device(), 1, &held), VK_SUCCESS);

    *ticks             = 0;
    const int  before  = frames_of(window());
    const int  waiting = frames_of(*second);
    const auto start   = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
        app_->step();
    const int drawn = frames_of(window()) - before;
    EXPECT_EQ(frames_of(*second), waiting) << "drawn without an image";

    ASSERT_EQ(vkQueueSubmit(vk.graphics_queue(), 0, nullptr, held), VK_SUCCESS);
    EXPECT_NEAR(*ticks, 50, 8);
    EXPECT_NEAR(drawn, 50, 8);

    // And is drawn again once it has one.
    const auto again = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - again < std::chrono::milliseconds(300))
        app_->step();
    EXPECT_GT(frames_of(*second), waiting + 5);
}

// A window on a slow display that is drawn all the time (a drag in its plot): the wait
// for that display must end when the animation on a faster one is due.
TEST_F(FrameLoop, AWindowOnASlowDisplayDoesNotSlowAnAnimationOnAFasterOne)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    const auto ticks = animate(50.0f);

    // As if the second window were on a display of 10 Hz that presenting does not wait for.
    const auto mode                = second->swapchain.present_mode;
    second->swapchain.present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
    second->refresh_rate           = 10.0f;
    second->refresh_rate_at        = std::chrono::steady_clock::now() + std::chrono::hours(1);
    second->ui_ctx->display_gate.clear();

    *ticks            = 0;
    const int  beside = frames_of(*second);
    const auto start  = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
    {
        app_->session()->redraw_tracker().mark_dirty("test", second->id);
        app_->step();
    }
    const int slow                 = frames_of(*second) - beside;
    second->swapchain.present_mode = mode;
    second->refresh_rate_at        = {};
    EXPECT_NEAR(*ticks, 50, 8);
    EXPECT_NEAR(slow, 10, 4);
}

// Something changes all the time (a drag in the plot, a slider): the windows are
// drawn as often as the display shows a frame, also where presenting does not wait.
TEST_F(FrameLoop, WindowsAreNotDrawnMoreOftenThanTheDisplayShowsThem)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    if (window().swapchain.present_mode != VK_PRESENT_MODE_MAILBOX_KHR)
        GTEST_SKIP() << "Presenting waits for the display (a virtual one shows any number)";
    const float hz = app_->window_manager()->refresh_rate(window());
    for (const bool window_is_held : {false, true})
    {
        const int  before = frames_of(window());
        const int  beside = frames_of(*second);
        const auto start  = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
        {
            app_->session()->redraw_tracker().mark_dirty("test");
            if (window_is_held)
                app_->window_manager()->request_interactive_frame();
            else
                app_->step();
        }
        const int most = static_cast<int>(hz * 1.1f) + 2;
        EXPECT_LE(frames_of(window()) - before, most) << "held " << window_is_held;
        EXPECT_LE(frames_of(*second) - beside, most) << "held " << window_is_held;
        EXPECT_GE(frames_of(window()) - before, hz * 0.85f) << "held " << window_is_held;
        EXPECT_GE(frames_of(*second) - beside, hz * 0.85f) << "held " << window_is_held;
    }
}

// The program changes a figure that is at rest while another one is animated.
TEST_F(FrameLoop, WhatAProgramChangesBesideAnAnimationIsDrawn)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    const auto ticks = animate(60.0f);
    Axes&      other = *app_->figure_registry().get(second->active_figure_id)->axes_mut()[0];
    for (int i = 0; i < 8; ++i)
    {
        // At another point of the animation's frame each time.
        const int first = *ticks;
        while (*ticks < first + 5)
            app_->step();
        for (int more = 0; more < i % 4; ++more)
            app_->step();
        const int before = frames_of(*second);
        other.xlim(0.0, 2.0 + i);
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(60))
            app_->step();
        EXPECT_GT(frames_of(*second), before) << "change " << i;
    }
}

// The tab with the animation was dragged out of the window, whose timeline goes on.
TEST_F(FrameLoop, ATimelineThatShowsNothingLetsTheWindowRest)
{
    TimelineEditor& timeline = window().ui_ctx->timeline_editor;
    timeline.play();
    app_->session()->redraw_tracker().mark_dirty("test");
    settle();
    EXPECT_TRUE(timeline.is_playing());

    // Its playhead moves where it can be seen.
    window().ui_ctx->imgui_ui->set_timeline_visible(true);
    app_->session()->redraw_tracker().mark_dirty("test");
    const float playhead = timeline.playhead();
    for (int i = 0; i < 30; ++i)
        app_->step();
    EXPECT_FALSE(app_->session()->redraw_tracker().is_idle());
    EXPECT_GT(timeline.playhead(), playhead);
}

// Every message of a window drag drew all windows, each after a wait for its
// display, and the animation in one of them stuttered.
TEST_F(FrameLoop, AWindowDragDrawsOnlyWhatChanges)
{
    WindowContext* second = open_second_window();
    ASSERT_NE(second, nullptr);
    settle();
    const auto ticks = animate(20.0f);
    const int  first = frames_of(window());
    const int  other = frames_of(*second);
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
    {
        app_->window_manager()->request_interactive_frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_NEAR(*ticks, 20, 4);
    EXPECT_LE(frames_of(window()) - first, *ticks + 3);
    EXPECT_LE(frames_of(*second) - other, 3);
}

    #ifdef _WIN32
// Windows sends no messages while the user holds the title bar and does not move.
TEST_F(FrameLoop, AnAnimationGoesOnWhileAWindowIsHeld)
{
    settle();
    const HWND  hwnd  = glfwGetWin32Window(static_cast<GLFWwindow*>(window().glfw_window));
    const auto  ticks = animate(AnimationBuilder::DISPLAY_RATE);
    const float hz    = app_->window_manager()->refresh_rate(window());
    SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
    {
        MSG msg;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }
    SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
    EXPECT_GE(*ticks, hz * 0.85f);
}

// After a press on the title bar Windows waits half a second for the mouse to move
// before it says that the window is held, and an animation stood still until then.
TEST_F(FrameLoop, AnAnimationGoesOnFromThePressOnATitleBar)
{
    settle();
    const HWND  hwnd  = glfwGetWin32Window(static_cast<GLFWwindow*>(window().glfw_window));
    const auto  ticks = animate(AnimationBuilder::DISPLAY_RATE);
    const float hz    = app_->window_manager()->refresh_rate(window());
    RECT        frame{};
    ASSERT_TRUE(GetWindowRect(hwnd, &frame));

    // Windows looks at the button, which nobody holds here.
    BYTE keys[256]{};
    ASSERT_TRUE(GetKeyboardState(keys));
    const BYTE button = std::exchange(keys[VK_LBUTTON], BYTE{0x80});
    ASSERT_TRUE(SetKeyboardState(keys));

    std::atomic<bool> released{false};
    std::jthread      mouse(
        [&released, hwnd]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            PostMessageW(hwnd, WM_LBUTTONUP, 0, 0);
            for (int i = 0; i < 100 && !released; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (released)
                return;
            std::fputs("The press on the title bar never ended\n", stderr);
            std::_Exit(1);   // nothing else ends Windows' wait
        });
    // Returns when the button is released.
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(frame.left + 100, frame.top + 10));
    released = true;

    keys[VK_LBUTTON] = button;
    SetKeyboardState(keys);
    EXPECT_GE(*ticks, 0.4f * hz * 0.75f);
}

// NVIDIA's driver held the whole app for up to 5 s when a panel's window did not
// present like the Spectra window.
TEST_F(FrameLoop, APanelWindowPresentsLikeTheSpectraWindow)
{
    ImGuiViewport* panel = take_topics_out();
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(ImGui_ImplVulkanH_GetWindowDataFromViewport(panel)->PresentMode,
              window().swapchain.present_mode);
}

// The window of a panel that was docked again lives for a few frames more than
// Dear ImGui's viewport, which its window procedure reads for every message.
TEST_F(FrameLoop, AClosedPanelWindowForgetsItsViewport)
{
    ImGuiViewport* panel = take_topics_out();
    ASSERT_NE(panel, nullptr);
    const HWND hwnd = static_cast<HWND>(panel->PlatformHandleRaw);
    ASSERT_EQ(GetPropA(hwnd, "IMGUI_VIEWPORT"), panel);

    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("panel.toggle_topics"));
    app_->session()->redraw_tracker().mark_dirty("test");
    int left_over = 0;
    for (int i = 0; i < 200 && IsWindow(hwnd); ++i)
    {
        app_->step();
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window().imgui_context));
        const auto& open = ImGui::GetPlatformIO().Viewports;
        if (!IsWindow(hwnd) || std::find(open.begin(), open.end(), panel) != open.end())
            continue;
        ++left_over;
        EXPECT_NE(GetPropA(hwnd, "IMGUI_VIEWPORT"), panel) << "a deleted viewport";
    }
    EXPECT_FALSE(IsWindow(hwnd));
    EXPECT_GE(left_over, 1);
}
    #endif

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
    const bool grid =
        app_->figure_registry().get(window().active_figure_id)->axes()[0]->grid_enabled();
    press(GLFW_KEY_G);
    EXPECT_NE(app_->figure_registry().get(window().active_figure_id)->axes()[0]->grid_enabled(),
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
    ASSERT_TRUE(ui.cmd_registry.execute("panel.toggle_data"));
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

// The clock of an animation is the timeline of its window, and that of a new window
// stood still: an animated tab dragged out of its window froze.
TEST_F(FrameLoop, AnAnimationGoesOnInTheWindowItIsDraggedTo)
{
    const FigureId id    = window().active_figure_id;
    const auto     clock = show_clock(figure());
    add_tab();
    window().ui_ctx->timeline_editor.play();
    run_for(0.3);
    ASSERT_GT(clock->time, 0.1f);

    const float before    = clock->time;
    clock->earliest       = before + 1.0f;
    WindowContext* second = tear_off(id);
    ASSERT_NE(second, nullptr);
    run_for(0.3);
    EXPECT_FALSE(clock->paused);
    EXPECT_GT(clock->time, before + 0.1f);
    EXPECT_GE(clock->earliest, before) << "it began again";

    // And back, next to the tab that stayed.
    const float there = clock->time;
    app_->session()->queue_move({.figure_id = id, .target_window_id = window().id});
    app_->session()->redraw_tracker().mark_dirty("test");
    app_->step();
    run_for(0.3);
    ASSERT_EQ(window().active_figure_id, id);
    EXPECT_FALSE(clock->paused);
    EXPECT_GT(clock->time, there + 0.1f);
}

TEST_F(FrameLoop, APausedAnimationStaysPausedInItsNewWindow)
{
    const FigureId id    = window().active_figure_id;
    const auto     clock = show_clock(figure());
    add_tab();
    TimelineEditor& timeline = window().ui_ctx->timeline_editor;
    timeline.set_loop_mode(LoopMode::PingPong);
    timeline.set_playback_speed(2.0f);
    timeline.play();
    run_for(0.3);
    timeline.pause();
    run_for(0.1);
    const float at = clock->time;
    ASSERT_GT(at, 0.1f);

    WindowContext* second = tear_off(id);
    ASSERT_NE(second, nullptr);
    run_for(0.2);
    EXPECT_TRUE(clock->paused);
    EXPECT_FLOAT_EQ(clock->time, at);
    TimelineEditor& moved = second->ui_ctx->timeline_editor;
    EXPECT_EQ(moved.playback_state(), PlaybackState::Paused);
    EXPECT_EQ(moved.loop_mode(), LoopMode::PingPong);
    EXPECT_FLOAT_EQ(moved.playback_speed(), 2.0f);
}

// A window can play an animation in a pane beside a figure without one that has the
// focus: a paused animation that joins them stopped it.
TEST_F(FrameLoop, APausedAnimationDoesNotStopThatOfAnotherPane)
{
    const FigureId   id    = window().active_figure_id;
    const auto       clock = show_clock(figure());
    WindowUIContext& ui    = *window().ui_ctx;
    add_tab();
    const auto ids = ui.fig_mgr->figure_ids();
    ASSERT_EQ(ids.size(), 2u);
    const FigureId still = ids[0] == id ? ids[1] : ids[0];
    ui.timeline_editor.play();
    dock_arrange::arrange(ui.dock_system, ids, dock_arrange::Mode::SideBySide, still);
    ui.fig_mgr->switch_to(still);
    run_for(0.3);
    ASSERT_EQ(window().active_figure_id, still);
    ASSERT_FALSE(clock->paused);

    auto       other       = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    const auto other_clock = show_clock(*other);
    other->subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    const FigureId joins = app_->figure_registry().register_figure(std::move(other));
    WindowContext* second =
        app_->window_manager()->create_window_with_ui(640, 480, "second", joins);
    ASSERT_NE(second, nullptr);
    run_for(0.2);
    second->ui_ctx->timeline_editor.pause();
    run_for(0.1);
    ASSERT_TRUE(other_clock->paused);

    app_->session()->queue_move({.figure_id = joins, .target_window_id = window().id});
    app_->session()->redraw_tracker().mark_dirty("test");
    app_->step();
    const float before = clock->time;
    run_for(0.3);
    ASSERT_EQ(window().active_figure_id, joins);
    EXPECT_FALSE(clock->paused);
    EXPECT_GT(clock->time, before + 0.1f);
}

// Only the first window of an app played its animation.
TEST_F(FrameLoop, AWindowThatOpensWithAnAnimationPlaysIt)
{
    auto       animated = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    const auto clock    = show_clock(*animated);
    animated->subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    ASSERT_NE(app_->window_manager()->create_window_with_ui(
                  640,
                  480,
                  "second",
                  app_->figure_registry().register_figure(std::move(animated))),
              nullptr);
    run_for(0.4);
    EXPECT_FALSE(clock->paused);
    EXPECT_GT(clock->time, 0.1f);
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
