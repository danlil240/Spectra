// Regression tests for core Axes autoscale / tick fixes and workspace limit restore.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;

// ─── Tight autoscale covers all series types ────────────────────────────────

TEST(BugfixCoreAxes, TightAutoscaleIncludesHistogram)
{
    Axes               ax;
    std::vector<float> values = {10.0f, 11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 20.0f};
    ax.histogram(values, 5);
    ax.autoscale_mode(AutoscaleMode::Tight);

    const auto xl = ax.x_limits();
    const auto yl = ax.y_limits();
    // Histogram spans the value range in X (not the [0,1] fallback).
    EXPECT_LE(xl.min, 10.0);
    EXPECT_GE(xl.max, 20.0);
    EXPECT_LT(xl.max - xl.min, 15.0);
    EXPECT_GE(yl.max, 1.0);
}

TEST(BugfixCoreAxes, TightAutoscaleIncludesBarsOutsideLineRange)
{
    Axes               ax;
    std::vector<float> lx = {0.0f, 1.0f};
    std::vector<float> ly = {0.0f, 1.0f};
    ax.line(lx, ly);
    std::vector<float> bx = {5.0f, 6.0f};
    std::vector<float> bh = {10.0f, 20.0f};
    ax.bar(bx, bh);
    ax.autoscale_mode(AutoscaleMode::Tight);

    EXPECT_GE(ax.x_limits().max, 6.0);
    EXPECT_GE(ax.y_limits().max, 20.0);
}

TEST(BugfixCoreAxes, TightHasNoPaddingButPaddedDoes)
{
    Axes               ax;
    std::vector<float> x = {0.0f, 10.0f};
    std::vector<float> y = {0.0f, 100.0f};
    ax.line(x, y);

    ax.autoscale_mode(AutoscaleMode::Tight);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 100.0);

    ax.autoscale_mode(AutoscaleMode::Padded);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, -0.5);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.5);
}

// ─── Topic auto-zoom ────────────────────────────────────────────────────────

TEST(BugfixCoreAxes, TopicAutoZoomOnManualAxesFitsData)
{
    Axes               ax;
    std::vector<float> x = {100.0f, 200.0f};
    std::vector<float> y = {50.0f, 60.0f};
    ax.line(x, y);
    ax.autoscale_mode(AutoscaleMode::Manual);
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.0);

    ax.set_topic_auto_zoom(true);
    ax.topic_auto_zoom_tick();

    const auto xl = ax.x_limits();
    const auto yl = ax.y_limits();
    EXPECT_LE(xl.min, 100.0);
    EXPECT_GE(xl.max, 200.0);
    EXPECT_LE(yl.min, 50.0);
    EXPECT_GE(yl.max, 60.0);

    // A second tick with unchanged data keeps auto-zoom on.
    ax.topic_auto_zoom_tick();
    EXPECT_TRUE(ax.topic_auto_zoom());
}

TEST(BugfixCoreAxes, TopicAutoZoomYieldsToPresentedBufferWithoutFreezingY)
{
    Axes               ax;
    std::vector<float> x    = {0.0f, 1.0f, 2.0f};
    std::vector<float> y    = {0.0f, 1.0f, 2.0f};
    auto&              line = ax.line(x, y);

    ax.set_topic_auto_zoom(true);
    ax.topic_auto_zoom_tick();    // installs explicit limits
    ax.presented_buffer(10.0f);   // live follow enabled afterwards

    line.append(3.0f, 100.0f);
    ax.topic_auto_zoom_tick();

    EXPECT_FALSE(ax.topic_auto_zoom());
    // Y must keep autoscaling over the live window, not stay at the stale fit.
    EXPECT_GE(ax.y_limits().max, 100.0);

    line.append(4.0f, 500.0f);
    EXPECT_GE(ax.y_limits().max, 500.0);
}

// ─── Log-scale ticks ────────────────────────────────────────────────────────

TEST(BugfixCoreAxes, LogScalePaddedAutoscaleStaysPositive)
{
    Axes               ax;
    std::vector<float> x = {1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> y = {1.0f, 10.0f, 100.0f, 1000.0f};
    ax.line(x, y);
    ax.yscale(ScaleType::Log10);

    const auto yl = ax.y_limits();
    EXPECT_GT(yl.min, 0.0);
    EXPECT_LE(yl.min, 1.0);
    EXPECT_GE(yl.max, 1000.0);

    const auto ticks = ax.compute_y_ticks();
    ASSERT_EQ(ticks.positions.size(), 4u);
    EXPECT_DOUBLE_EQ(ticks.positions[0], 1.0);
    EXPECT_DOUBLE_EQ(ticks.positions[3], 1000.0);
}

TEST(BugfixCoreAxes, LogScaleTicksWithNonPositiveExplicitLimit)
{
    Axes               ax;
    std::vector<float> x = {1.0f, 10.0f, 100.0f};
    std::vector<float> y = {0.0f, 1.0f, 2.0f};
    ax.line(x, y);
    ax.xscale(ScaleType::Log10);
    ax.xlim(-5.0, 100.0);

    const auto ticks = ax.compute_x_ticks();
    ASSERT_GE(ticks.positions.size(), 3u);
    for (double p : ticks.positions)
        EXPECT_GT(p, 0.0);
}

// ─── Sqrt-scale ticks ───────────────────────────────────────────────────────

TEST(BugfixCoreAxes, SqrtTickLabelsMatchPositions)
{
    Axes ax;
    ax.xscale(ScaleType::Sqrt);
    ax.xlim(0.0, 10.0);

    const auto ticks = ax.compute_x_ticks();
    ASSERT_EQ(ticks.positions.size(), ticks.labels.size());
    ASSERT_GE(ticks.positions.size(), 2u);
    for (size_t i = 0; i < ticks.positions.size(); ++i)
    {
        const double label_value = std::stod(ticks.labels[i]);
        EXPECT_NEAR(label_value, ticks.positions[i], 0.1) << "tick " << i;
        EXPECT_GE(ticks.positions[i], 0.0);
        EXPECT_LE(ticks.positions[i], 10.0 + 1e-9);
    }
}

TEST(BugfixCoreAxes, SqrtTicksNegativeLimitsAreMonotonic)
{
    Axes ax;
    ax.yscale(ScaleType::Sqrt);
    ax.ylim(-4.0, 1.0);

    const auto ticks = ax.compute_y_ticks();
    ASSERT_GE(ticks.positions.size(), 2u);
    for (size_t i = 1; i < ticks.positions.size(); ++i)
        EXPECT_GT(ticks.positions[i], ticks.positions[i - 1]);
    EXPECT_GE(ticks.positions.front(), -4.0 - 1e-9);
    EXPECT_LE(ticks.positions.back(), 1.0 + 1e-9);
}

// ─── Workspace restore keeps saved zoom in auto modes ──────────────────────

class BugfixCoreAxesSerializer : public ::testing::Test
{
   protected:
    std::string tmp_path_;

    void SetUp() override
    {
        tmp_path_ =
            (std::filesystem::temp_directory_path() / "spectra_test_bugfix_core_axes.spectra")
                .string();
    }

    void TearDown() override { std::remove(tmp_path_.c_str()); }
};

TEST_F(BugfixCoreAxesSerializer, PaddedModeRestoresSavedZoom)
{
    Figure src({800, 600});
    auto&  ax = src.subplot(1, 1, 1);

    std::vector<float> x(500), y(500);
    for (int i = 0; i < 500; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 7);
    }
    ax.line(x, y);
    ASSERT_EQ(ax.autoscale_mode(), AutoscaleMode::Padded);
    ax.xlim(100.0, 200.0);

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));

    Figure dst({800, 600});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_EQ(dst.axes().size(), 1u);
    const auto& loaded = *dst.axes()[0];
    EXPECT_EQ(loaded.autoscale_mode(), AutoscaleMode::Padded);
    EXPECT_NEAR(loaded.x_limits().min, 100.0, 1e-3);
    EXPECT_NEAR(loaded.x_limits().max, 200.0, 1e-3);
}

TEST_F(BugfixCoreAxesSerializer, PaddedModeWithoutZoomStaysAutoFit)
{
    Figure src({800, 600});
    auto&  ax = src.subplot(1, 1, 1);

    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    std::vector<float> y = {0.0f, 1.0f, 4.0f};
    ax.line(x, y);

    ASSERT_TRUE(FigureSerializer::save(tmp_path_, src));

    Figure dst({800, 600});
    ASSERT_TRUE(FigureSerializer::load(tmp_path_, dst));
    ASSERT_EQ(dst.axes().size(), 1u);
    auto& loaded = *dst.axes()[0];
    EXPECT_EQ(loaded.autoscale_mode(), AutoscaleMode::Padded);

    // Still auto-fitting: new data extends the limits.
    ASSERT_FALSE(loaded.series().empty());
    auto* line = dynamic_cast<LineSeries*>(loaded.series()[0].get());
    ASSERT_NE(line, nullptr);
    line->append(50.0f, 1.0f);
    EXPECT_GE(loaded.x_limits().max, 50.0);
}

TEST(BugfixCoreAxes, TightPresentedBufferConstantYIsNotDegenerate)
{
    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    std::vector<float> y = {3.0f, 3.0f, 3.0f};
    ax.line(x, y);
    ax.autoscale_mode(AutoscaleMode::Tight);
    ax.presented_buffer(10.0f);

    const auto yl = ax.y_limits();
    EXPECT_LT(yl.min, 3.0);
    EXPECT_GT(yl.max, 3.0);
}

// ─── Cached autoscale extent stays in sync with the data ────────────────────
// x_limits()/y_limits() cache the data extent between calls; every kind of
// change that moves the extent must invalidate it.

TEST(BugfixCoreAxes, CachedAutoscaleFollowsDataChanges)
{
    Axes                     ax;
    const std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y  = {0.0f, 1.0f, 2.0f};
    auto&                    ln = ax.line(x, y);
    ax.autoscale_mode(AutoscaleMode::Tight);

    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.0);   // served from the cache

    // Data change, even after the renderer cleared the dirty flag.
    ln.clear_dirty();
    const std::vector<float> y2 = {0.0f, 5.0f, 2.0f};
    ln.set_y(y2);
    ln.clear_dirty();
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 5.0);

    // Offset change.
    ln.y_offset(10.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 15.0);
    ln.y_offset(0.0);

    // Series added, then removed.
    const std::vector<float> big = {-3.0f, 20.0f};
    ax.line(std::vector<float>{0.0f, 4.0f}, big);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 20.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 4.0);
    ASSERT_TRUE(ax.remove_series(1));
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 5.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 2.0);

    // Excluding a series from autoscale (no dirty flag involved).
    auto& ref = ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 100.0f});
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 100.0);
    ref.set_excluded_from_autoscale(true);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 5.0);
}

// ─── Auto-fit ignores hidden series (QA 2026-12 P1) ─────────────────────────

TEST(BugfixCoreAxes, AutoFitSkipsHiddenSeries)
{
    Axes               ax;
    std::vector<float> x     = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> small = {20.0f, 21.0f, 22.0f, 23.0f};
    std::vector<float> big   = {0.0f, 1000.0f, 2000.0f, 3000.0f};
    ax.line(x, small);
    auto& rpm = ax.line(x, big);
    ax.autoscale_mode(AutoscaleMode::Tight);

    EXPECT_DOUBLE_EQ(ax.y_limits().max, 3000.0);

    // Hiding the large series re-fits an auto view to the one still shown.
    rpm.visible(false);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 20.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 23.0);

    // An explicit auto_fit() (A, R, double-click) fits the same way.
    ax.ylim(0.0, 5000.0);
    ax.auto_fit();
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 23.0);

    AxisLimits fx;
    AxisLimits fy;
    ax.fitted_limits(fx, fy);
    EXPECT_DOUBLE_EQ(fy.min, 20.0);
    EXPECT_DOUBLE_EQ(fy.max, 23.0);

    rpm.visible(true);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 3000.0);
}

TEST(BugfixCoreAxes, AutoFitFallsBackToHiddenWhenNothingVisible)
{
    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    std::vector<float> y = {5.0f, 6.0f, 7.0f};
    auto&              s = ax.line(x, y);
    ax.autoscale_mode(AutoscaleMode::Tight);
    s.visible(false);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 5.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 7.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 2.0);
}

// NaN limits (the minimum of data with a gap) gave an empty plot, and a window
// that drew all the time.
TEST(BugfixCoreAxes, LimitsThatAreNotNumbersAreIgnored)
{
    const double nan = std::nan("");
    const double inf = HUGE_VAL;
    Axes         ax;
    ax.xlim(nan, 1.0);
    EXPECT_FALSE(ax.explicit_xlim());
    ax.xlim(2.0, 3.0);
    ax.ylim(4.0, 5.0);
    ax.xlim(0.0, inf);
    ax.ylim(0.0, nan);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 5.0);

    Axes3D ax3;
    ax3.zlim(2.0, 3.0);
    ax3.zlim(nan, nan);
    EXPECT_DOUBLE_EQ(ax3.z_limits().min, 2.0);
}

// ─── Data that is all one value ──────────────────────────────────────────────

TEST(BugfixCoreAxes, OneValueGetsRoomOfItsOwnSize)
{
    const auto limits = [](double v, AutoscaleMode mode)
    {
        const std::vector<double> x = {0.0, 1.0, 2.0};
        const std::vector<double> y = {v, v, v};
        Axes                      ax;
        ax.line(x, y);
        ax.autoscale_mode(mode);
        return ax.y_limits();
    };
    for (const auto mode : {AutoscaleMode::Padded, AutoscaleMode::Tight})
    {
        // Ordinary values: half a unit on each side, as before.
        EXPECT_DOUBLE_EQ(limits(0.0, mode).min, -0.5);
        EXPECT_DOUBLE_EQ(limits(20.0, mode).max, 20.5);

        // A tiny value is told apart from 0.
        const AxisLimits tiny = limits(1e-6, mode);
        EXPECT_GT(tiny.min, 0.0);
        EXPECT_LT(tiny.max, 1e-5);
        const AxisLimits below = limits(-1e-6, mode);
        EXPECT_LT(below.max, 0.0);
        EXPECT_GT(below.min, -1e-5);

        // Epoch nanoseconds are 256 apart in a double.
        const double     ns   = 1766480523123456789.0;
        const AxisLimits huge = limits(ns, mode);
        EXPECT_LT(huge.min, ns);
        EXPECT_GT(huge.max, ns);
    }
}

// xlim(3, 3), as from constant data: the picture showed 2.5 to 3.5, and the
// ticks were those of 2.7 to 3.3.
TEST(BugfixCoreAxes, EqualLimitsShowTheRangeTheTicksAreFor)
{
    Axes ax;
    ax.xlim(3.0, 3.0);
    ax.ylim(0.0, 0.0);
    EXPECT_LT(ax.x_limits().min, 3.0);
    EXPECT_GT(ax.x_limits().max, 3.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, -0.5);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 0.5);
    for (double t : ax.compute_x_ticks().positions)
    {
        EXPECT_GE(t, ax.x_limits().min - 1e-9);
        EXPECT_LE(t, ax.x_limits().max + 1e-9);
    }
    Axes3D box;
    box.zlim(-2.0, -2.0);
    EXPECT_LT(box.z_limits().min, -2.0);
    EXPECT_GT(box.z_limits().max, -2.0);
}
