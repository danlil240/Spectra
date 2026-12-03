#include <gtest/gtest.h>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include "adapters/ros2/plot_series_pruning.hpp"

using namespace spectra;
using namespace spectra::adapters::ros2;

TEST(PlotSeriesPruning, LiveFollowAnchorsToNewestSampleWhenWallClockSkewed)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.presented_buffer(30.0f);
    // Wall-clock scroll edge is near zero while samples use header.stamp ~3600s.
    ax.set_presented_buffer_right_edge(5.0);

    LineSeries series;
    for (int i = 0; i < 50'000; ++i)
        series.append(3600.0f + static_cast<float>(i) * 0.01f, static_cast<float>(i));

    const size_t before = series.point_count();
    ASSERT_EQ(before, 50'000u);

    prune_time_series(series, ax, 20.0, true);

    EXPECT_LT(series.point_count(), before);
    EXPECT_LT(series.point_count(), 10'000u);
    EXPECT_GT(series.x_data().front(), 3600.0f);
}

TEST(PlotSeriesPruning, PausedViewTrimsOnlyOlderThanFrozenXlim)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.presented_buffer(30.0f);
    ax.xlim(100.0, 130.0);

    LineSeries series;
    for (int i = 0; i < 1000; ++i)
        series.append(static_cast<float>(i), static_cast<float>(i));

    prune_time_series(series, ax, 10.0, true);

    EXPECT_GE(series.x_data().front(), 90.0f);
    // Newer samples are kept: they arrived while the view was frozen.
    EXPECT_EQ(series.x_data().back(), 999.0f);
}

TEST(PlotSeriesPruning, PauseThenResumeKeepsEverySampleReceivedWhilePaused)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.presented_buffer(30.0f);

    LineSeries   series;
    const double dt       = 0.01;   // 100 Hz
    size_t       appended = 0;
    double       t        = 0.0;
    const auto   feed_for = [&](double seconds)
    {
        const int n = static_cast<int>(seconds / dt);
        for (int i = 0; i < n; ++i, ++appended)
        {
            series.append(static_cast<float>(t), static_cast<float>(appended));
            t += dt;
            ax.set_presented_buffer_right_edge(t);
            prune_time_series(series, ax, 20.0, true);
        }
    };

    feed_for(10.0);                                  // live
    ax.xlim(ax.x_limits().min, ax.x_limits().max);   // pause: freeze the view
    ASSERT_FALSE(ax.is_presented_buffer_following());
    const size_t before_pause = series.point_count();

    feed_for(25.0);   // paused: data keeps arriving (more than the 20 s buffer)
    EXPECT_EQ(series.point_count(), before_pause + 2500u);

    ax.resume_follow();
    prune_time_series(series, ax, 20.0, true);

    // Everything is inside window (30 s) + buffer (20 s) of the newest sample, so nothing may
    // be dropped, and the series must be contiguous up to the newest sample.
    EXPECT_EQ(series.point_count(), appended);
    const auto xs = series.x_data();
    for (size_t i = 1; i < xs.size(); ++i)
        ASSERT_LT(xs[i] - xs[i - 1], static_cast<float>(dt * 1.5)) << "gap at index " << i;
}

TEST(PlotSeriesPruning, ThreadSafeErasesApplySameFrame)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.presented_buffer(10.0f);
    ax.set_presented_buffer_right_edge(100.0);

    LineSeries series;
    series.set_thread_safe(true);
    for (int i = 0; i < 20'000; ++i)
        series.append(static_cast<float>(i) * 0.01f, static_cast<float>(i));

    prune_time_series(series, ax, 5.0, true);

    EXPECT_LT(series.point_count(), 20'000u);
}

TEST(PlotSeriesPruning, HighRateSeriesKeepsFullPresentedWindow)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.presented_buffer(30.0f);
    ax.set_presented_buffer_right_edge(40.0);

    // 1 kHz for 40 s.
    LineSeries series;
    for (int i = 0; i < 40'000; ++i)
        series.append(static_cast<float>(i) * 0.001f, static_cast<float>(i));

    prune_time_series(series, ax, 5.0, true);

    const auto xs = series.x_data();
    ASSERT_FALSE(xs.empty());
    EXPECT_GE(xs.back() - xs.front(), 30.0f);
}
