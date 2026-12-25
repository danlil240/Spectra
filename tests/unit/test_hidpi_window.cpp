// A window with more pixels than units, as on a Wayland or macOS display with a
// scale: the interface keeps its size, plots are drawn where they are laid out
// and where the mouse finds them.  X11 has no such windows, so the GLFW calls
// that tell units from pixels are wrapped here (--wrap in tests/CMakeLists.txt).
// Needs a display (run under xvfb-run).

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

#include "render/backend.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/window/window_manager.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

using namespace spectra;

namespace
{
float g_pixels_per_unit = 1.0f;
float g_content_scale   = 1.0f;

int units(int pixels)
{
    return static_cast<int>(std::lround(static_cast<float>(pixels) / g_pixels_per_unit));
}

int pixels(int units)
{
    return units == GLFW_DONT_CARE
               ? units
               : static_cast<int>(std::lround(static_cast<float>(units) * g_pixels_per_unit));
}
}   // namespace

extern "C"
{
    void __real_glfwGetWindowSize(GLFWwindow* window, int* width, int* height);
    void __real_glfwSetWindowSize(GLFWwindow* window, int width, int height);
    void __real_glfwSetWindowSizeLimits(GLFWwindow* window, int minw, int minh, int maxw, int maxh);

    void __wrap_glfwGetWindowSize(GLFWwindow* window, int* width, int* height)
    {
        int w = 0;
        int h = 0;
        __real_glfwGetWindowSize(window, &w, &h);
        if (width)
            *width = units(w);
        if (height)
            *height = units(h);
    }

    void __wrap_glfwSetWindowSize(GLFWwindow* window, int width, int height)
    {
        __real_glfwSetWindowSize(window, pixels(width), pixels(height));
    }

    void __wrap_glfwSetWindowSizeLimits(GLFWwindow* window, int minw, int minh, int maxw, int maxh)
    {
        __real_glfwSetWindowSizeLimits(window,
                                       pixels(minw),
                                       pixels(minh),
                                       pixels(maxw),
                                       pixels(maxh));
    }

    void __wrap_glfwGetWindowContentScale(GLFWwindow* /*window*/, float* x, float* y)
    {
        if (x)
            *x = g_content_scale;
        if (y)
            *y = g_content_scale;
    }
}

namespace
{

constexpr int WINDOW_W = 1000;   // units
constexpr int WINDOW_H = 720;

struct Drawn
{
    int   left  = 1 << 30;
    int   right = -1;
    float row   = 0.0f;
    int   count = 0;
};

class HiDpiWindow : public ::testing::TestWithParam<float>
{
   protected:
    void SetUp() override
    {
        const char* x = std::getenv("DISPLAY");
        if (!x || !*x)
            GTEST_SKIP() << "No X display (run under xvfb-run)";
        g_pixels_per_unit = 1.0f;
        g_content_scale   = 1.0f;
        app_              = std::make_unique<App>(AppConfig{.headless = false, .socket_path = ""});
        Figure& figure    = app_->figure({.width = WINDOW_W, .height = WINDOW_H});
        level_line(figure, Color{1.0f, 0.0f, 1.0f});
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
        g_pixels_per_unit = 1.0f;
        g_content_scale   = 1.0f;
    }

    // A line across the axes at half their height.
    static void level_line(Figure& figure, const Color& color)
    {
        auto& ax = figure.subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.5f, 0.5f})
            .color(color)
            .width(4.0f);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
    }

    WindowContext& window() { return *app_->window_manager()->windows().front(); }
    GLFWwindow*    glfw() { return static_cast<GLFWwindow*>(window().glfw_window); }

    void settle()
    {
        app_->session()->redraw_tracker().mark_dirty("test");
        for (int i = 0; i < 200; ++i)
        {
            app_->step();
            if (app_->session()->redraw_tracker().is_idle())
                return;
        }
        ADD_FAILURE() << "the window never comes to rest";
    }

    // The display gets the scale: what GLFW does on Wayland, in its order.  The
    // content scale is reported while the framebuffer still has its old size.
    void scale_display(float scale)
    {
        g_content_scale          = scale;
        const auto content_scale = glfwSetWindowContentScaleCallback(glfw(), nullptr);
        glfwSetWindowContentScaleCallback(glfw(), content_scale);
        content_scale(glfw(), scale, scale);

        g_pixels_per_unit = scale;
        glfwSetWindowSize(glfw(), WINDOW_W, WINDOW_H);
        settle();
    }

    // Where the series of a colour is in the picture, in pixels.
    Drawn find(bool (*is_color)(const uint8_t* rgba))
    {
        Backend&             backend = *app_->backend();
        const uint32_t       w       = backend.swapchain_width();
        const uint32_t       h       = backend.swapchain_height();
        std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
        Drawn                drawn;
        if (!backend.readback_framebuffer(rgba.data(), w, h))
            return drawn;
        double rows = 0.0;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                if (is_color(&rgba[(static_cast<size_t>(y) * w + x) * 4]))
                {
                    drawn.left  = std::min(drawn.left, static_cast<int>(x));
                    drawn.right = std::max(drawn.right, static_cast<int>(x) + 1);
                    rows += y + 0.5;
                    ++drawn.count;
                }
        if (drawn.count > 0)
            drawn.row = static_cast<float>(rows / drawn.count);
        return drawn;
    }

    static bool magenta(const uint8_t* c) { return c[0] > 170 && c[1] < 90 && c[2] > 170; }
    static bool yellow(const uint8_t* c) { return c[0] > 170 && c[1] > 170 && c[2] < 90; }

    void expect_drawn_at(const Drawn& drawn, const Rect& units, float scale)
    {
        ASSERT_GT(drawn.count, 0) << "the series is not on screen";
        EXPECT_NEAR(static_cast<float>(drawn.left), units.x * scale, 2.0f);
        EXPECT_NEAR(static_cast<float>(drawn.right), (units.x + units.w) * scale, 2.0f);
        EXPECT_NEAR(drawn.row, (units.y + units.h * 0.5f) * scale, 2.0f);
    }

    std::unique_ptr<App> app_;
};

}   // namespace

TEST_P(HiDpiWindow, TheInterfaceKeepsItsSize)
{
    const float scale = GetParam();
    scale_display(scale);
    ASSERT_EQ(window().swapchain.extent.width, static_cast<uint32_t>(pixels(WINDOW_W)));
    // The picture is scaled by the pixels already.
    EXPECT_FLOAT_EQ(window().ui_ctx->imgui_ui->display_scale(), 1.0f);

    // A tab torn out of it gets a window of the size it has here.
    const Figure& figure = *app_->figure_registry().get(window().active_figure_id);
    EXPECT_EQ(app_->window_manager()->new_window_size(&figure, &window()),
              std::pair(static_cast<uint32_t>(WINDOW_W), static_cast<uint32_t>(WINDOW_H)));
    EXPECT_EQ(figure.width(), static_cast<uint32_t>(WINDOW_W));
    EXPECT_EQ(figure.height(), static_cast<uint32_t>(WINDOW_H));

    scale_display(1.0f);
    EXPECT_FLOAT_EQ(window().ui_ctx->imgui_ui->display_scale(), 1.0f);
    EXPECT_EQ(figure.width(), static_cast<uint32_t>(WINDOW_W));
}

TEST_P(HiDpiWindow, ThePlotIsDrawnWhereTheMouseFindsIt)
{
    const float scale = GetParam();
    scale_display(scale);
    const Figure& figure = *app_->figure_registry().get(window().active_figure_id);
    const Rect    axes   = figure.axes()[0]->viewport();
    EXPECT_GT(axes.w, WINDOW_W * 0.8f);
    const Drawn drawn = find(magenta);
    expect_drawn_at(drawn, axes, scale);

    // The pointer on the pixel a quarter along the line.
    const auto moved = glfwSetCursorPosCallback(glfw(), nullptr);
    glfwSetCursorPosCallback(glfw(), moved);
    moved(glfw(),
          (drawn.left + (drawn.right - drawn.left) * 0.25) / scale,
          static_cast<double>(drawn.row) / scale);
    const CursorReadout& readout = window().ui_ctx->input_handler.cursor_readout();
    ASSERT_TRUE(readout.valid);
    EXPECT_NEAR(readout.data_x, 0.25, 0.005);
    EXPECT_NEAR(readout.data_y, 0.5, 0.005);
}

TEST_P(HiDpiWindow, SplitPanesAreDrawnWhereTheyAreLaidOut)
{
    const float scale = GetParam();
    scale_display(scale);
    auto second = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    level_line(*second, Color{1.0f, 1.0f, 0.0f});
    const Figure& right = *second;
    const Figure& left  = *app_->figure_registry().get(window().active_figure_id);
    window().ui_ctx->fig_mgr->add_figure(app_->figure_registry().register_figure(std::move(second)),
                                         FigureState{});
    settle();
    ASSERT_TRUE(window().ui_ctx->cmd_registry.execute("view.split_right"));
    settle();
    ASSERT_TRUE(window().ui_ctx->dock_system.is_split());

    expect_drawn_at(find(magenta), left.axes()[0]->viewport(), scale);
    expect_drawn_at(find(yellow), right.axes()[0]->viewport(), scale);
}

// A video or a screenshot of the window reads the copies that its frames leave
// before they are shown.
TEST_P(HiDpiWindow, AFrameLeavesACopyOfWhatTheWindowShows)
{
    scale_display(GetParam());
    Backend&             backend = *app_->backend();
    const uint32_t       w       = backend.swapchain_width();
    const uint32_t       h       = backend.swapchain_height();
    std::vector<uint8_t> copy(static_cast<size_t>(w) * h * 4);
    std::vector<uint8_t> shown(copy.size());
    EXPECT_FALSE(backend.read_window_copy(copy.data(), w, h));   // nobody asked before
    for (const char* title : {"one", "two", "three"})
    {
        SCOPED_TRACE(title);
        app_->figure_registry().get(window().active_figure_id)->axes()[0]->title(title);
        settle();
        ASSERT_TRUE(backend.read_window_copy(copy.data(), w, h));
        ASSERT_TRUE(backend.readback_framebuffer(shown.data(), w, h));
        EXPECT_TRUE(copy == shown);
    }
    EXPECT_FALSE(window().frame_copies.empty());

    // Nobody reads any more.
    window().copy_frames_until = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    settle();
    EXPECT_TRUE(window().frame_copies.empty());
    EXPECT_FALSE(backend.read_window_copy(copy.data(), w, h));
}

INSTANTIATE_TEST_SUITE_P(Scales, HiDpiWindow, ::testing::Values(1.0f, 1.5f, 2.0f));
