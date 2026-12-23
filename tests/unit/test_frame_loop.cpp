// The frame loop of an app with open windows: when a window is drawn, at which
// size, and with what.  Needs a display (run under xvfb-run).

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <vector>

#include "render/vulkan/vk_backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/window/window_manager.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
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
        line_    = &ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{0.0f, 1.0f, 0.0f});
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

#else

TEST(FrameLoop, NeedsGlfwAndImGui)
{
    GTEST_SKIP();
}

#endif
