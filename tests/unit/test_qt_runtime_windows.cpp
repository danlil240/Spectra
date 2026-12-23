// Qt adapter with several windows, windows that are deleted without detach_window(), and a
// window that is being resized.
//
// Needs a Qt platform with Vulkan support (xcb under xvfb-run) and a Vulkan ICD (lavapipe
// in CI); skips when Vulkan or a window surface is unavailable.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtGui/QGuiApplication>
#include <QtGui/QWindow>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "adapters/qt/qt_runtime.hpp"
#include "render/pixel_scale.hpp"
#include "ui/input/input.hpp"

namespace
{

using spectra::adapters::qt::QtRuntime;

class QtRuntimeWindows : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!rt_.init())
            GTEST_SKIP() << "QtRuntime::init() failed (no Vulkan-capable Qt platform/ICD)";
        std::vector<float> x{0.0f, 1.0f, 2.0f}, y{0.0f, 1.0f, 0.0f};
        fig_.subplot(1, 1, 1).line(x, y);
    }

    std::unique_ptr<QWindow> shown_window()
    {
        auto w = std::make_unique<QWindow>();
        w->setSurfaceType(QSurface::VulkanSurface);
        w->resize(400, 300);
        w->show();
        const auto start = std::chrono::steady_clock::now();
        while (!w->isExposed()
               && std::chrono::steady_clock::now() - start < std::chrono::seconds(3))
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        return w;
    }

    bool attach(QWindow& w)
    {
        const double dpr = w.devicePixelRatio();
        return w.isExposed()
               && rt_.attach_window(&w,
                                    spectra::framebuffer_extent(w.width(), dpr),
                                    spectra::framebuffer_extent(w.height(), dpr));
    }

    bool renders(QWindow& w)
    {
        for (int i = 0; i < 20; ++i)
        {
            if (rt_.render_window(&w, fig_))
                return true;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        return false;
    }

    spectra::Figure fig_;
    QtRuntime       rt_;
};

TEST_F(QtRuntimeWindows, ADeletedWindowIsDetached)
{
    auto first = shown_window();
    if (!attach(*first))
        GTEST_SKIP() << "no window surface";
    ASSERT_TRUE(renders(*first));

    QWindow* const gone = first.get();
    first.reset();   // no detach_window()
    EXPECT_FALSE(rt_.has_window(gone));

    // The runtime goes on with another window.
    auto second = shown_window();
    ASSERT_TRUE(attach(*second));
    EXPECT_TRUE(renders(*second));
    second.reset();
    rt_.shutdown();
}

#ifdef SPECTRA_USE_IMGUI
// A host detaches a hidden canvas and attaches it again; its input handler goes on
// with the same hover state.
TEST_F(QtRuntimeWindows, ADetachedWindowCanBeAttachedAgain)
{
    auto                  w = shown_window();
    spectra::InputHandler input;
    input.set_figure(&fig_);
    rt_.set_input_handler(w.get(), &input);
    if (!attach(*w))
        GTEST_SKIP() << "no window surface";
    input.on_mouse_move(200.0, 150.0);
    ASSERT_TRUE(renders(*w));

    rt_.detach_window(w.get());
    EXPECT_FALSE(rt_.has_window(w.get()));
    input.on_mouse_move(210.0, 150.0);   // Qt can still send events
    rt_.set_input_handler(w.get(), &input);
    ASSERT_TRUE(attach(*w));
    for (int i = 0; i < 3; ++i)
    {
        input.on_mouse_move(200.0 + i, 150.0);
        EXPECT_TRUE(renders(*w));
    }

    // Qt destroys the native surface and makes a new one.
    w->destroy();
    EXPECT_FALSE(rt_.has_window(w.get()));
    w->show();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
    if (attach(*w))
        EXPECT_TRUE(renders(*w));
    w.reset();
    rt_.shutdown();
}
#endif

TEST_F(QtRuntimeWindows, AWindowIsDrawnWhileItIsResized)
{
    auto w = shown_window();
    if (!attach(*w))
        GTEST_SKIP() << "no window surface";
    ASSERT_TRUE(renders(*w));

    int        frames = 0;
    const auto start  = std::chrono::steady_clock::now();
    for (int i = 0; std::chrono::steady_clock::now() - start < std::chrono::milliseconds(800); ++i)
    {
        w->resize(400 + i % 50, 300);
        rt_.mark_swapchain_dirty(w.get());
        frames += rt_.render_window(w.get(), fig_) ? 1 : 0;
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_GE(frames, 4);
    w.reset();
    rt_.shutdown();
}

#ifdef SPECTRA_USE_IMGUI
TEST_F(QtRuntimeWindows, EachWindowHasItsOwnHoverState)
{
    auto                  a = shown_window();
    auto                  b = shown_window();
    spectra::InputHandler input_a, input_b;
    input_a.set_figure(&fig_);
    input_b.set_figure(&fig_);
    rt_.set_input_handler(a.get(), &input_a);
    rt_.set_input_handler(b.get(), &input_b);
    if (!attach(*a) || !attach(*b))
        GTEST_SKIP() << "no window surface";
    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(renders(*a));
        ASSERT_TRUE(renders(*b));
    }
    ASSERT_NE(input_a.data_interaction(), nullptr);
    ASSERT_NE(input_b.data_interaction(), nullptr);
    EXPECT_NE(input_a.data_interaction(), input_b.data_interaction());

    // One window goes, the other keeps its UI.
    rt_.forward_char(b.get(), 'x');
    a.reset();
    EXPECT_TRUE(renders(*b));
    b.reset();
    rt_.shutdown();
}
#endif

}   // namespace

int main(int argc, char** argv)
{
    // QGuiApplication aborts when the xcb platform has no display: report a ctest skip.
    const char* platform = std::getenv("QT_QPA_PLATFORM");
    const bool  wants_x  = !platform || std::string_view(platform) == "xcb";
    if (wants_x && !std::getenv("DISPLAY"))
    {
        std::puts("SKIP: no DISPLAY for the xcb Qt platform");
        return 77;
    }
    QGuiApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
