// Unit tests for the live-plot rules of spectra-ros that need no ROS: stored
// precision of a growing series, and what the mouse wheel does on a plot.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <atomic>
#include <span>
#include <thread>
#include <vector>

#include "adapters/ros2/plot_wheel_rule.hpp"
#include "adapters/ros2/time_tick.hpp"

using namespace spectra;
using namespace spectra::adapters::ros2;

namespace
{

double x_at(const LineSeries& s, size_t i)
{
    return s.x_offset() + s.x_at(i);
}

double y_at(const LineSeries& s, size_t i)
{
    return s.y_offset() + s.y_at(i);
}

}   // namespace

TEST(LiveSeries, AKilohertzSeriesKeepsItsTimeStampsAfterHours)
{
    for (const double start_s : {0.0, 5.0 * 3600.0, 240.0 * 3600.0})
    {
        LineSeries s;
        s.append(0.0, -1.0);   // the plot was opened long before
        for (size_t i = 0; i < 100'000; ++i)
        {
            const double t = start_s + static_cast<double>(i) * 1e-3;
            s.append(to_time_tick(t), static_cast<double>(i));
            if (i % 16 == 15)
                s.erase_before(t - 30.0);
        }

        const size_t n = s.point_count();
        ASSERT_GT(n, 29'000u) << start_s;
        ASSERT_LT(n, 31'000u) << start_s;
        for (size_t i = 1; i < n; ++i)
        {
            ASSERT_NEAR(x_at(s, i), start_s + y_at(s, i) * 1e-3, TIME_TICK_S) << start_s;
            ASSERT_NEAR(x_at(s, i) - x_at(s, i - 1), 1e-3, 2.0 * TIME_TICK_S);
        }
    }
}

// CSV export puts samples of equal x in one row.
TEST(LiveSeries, SeriesOfOneMessageHaveTheSameX)
{
    // The second field joins later, so it has another offset; the third is a
    // copy, as when the user moves a plot.
    LineSeries a;
    LineSeries b;
    for (int i = 0; i < 400'000; ++i)
    {
        const double x = to_time_tick(100'000.123456 + i * 1.0e-3);
        a.append(x, 1.0);
        if (i >= 70'001)
            b.append(x, 2.0);
    }
    const size_t        nb = b.point_count();
    std::vector<double> xs;
    for (size_t i = 0; i < nb; ++i)
        xs.push_back(x_at(b, i));
    LineSeries c;
    c.set_x(std::span<const double>(xs));
    c.set_y(std::span<const double>(xs));
    ASSERT_NE(a.x_offset(), b.x_offset());
    ASSERT_NE(b.x_offset(), c.x_offset());

    const size_t na = a.point_count();
    for (size_t k = 1; k <= nb; ++k)
    {
        ASSERT_EQ(x_at(a, na - k), x_at(b, nb - k)) << k;
        ASSERT_EQ(x_at(c, nb - k), x_at(b, nb - k)) << k;
    }
}

TEST(LiveSeries, ALatitudeKeepsItsSmallChanges)
{
    LineSeries s;
    for (int i = 0; i < 5000; ++i)
        s.append(to_time_tick(i * 0.01), 31.2611234 + i * 1e-9);   // about 0.1 mm a step
    for (size_t i = 0; i < s.point_count(); ++i)
        ASSERT_NEAR(y_at(s, i), 31.2611234 + static_cast<double>(i) * 1e-9, 1e-13);
}

TEST(LiveSeries, SamplesAppendedWhileTheOldestAreDroppedAreKept)
{
    LineSeries        s;
    constexpr int     COUNT = 200'000;
    std::atomic<bool> done{false};
    s.set_thread_safe(true);
    std::thread producer(
        [&]
        {
            for (int i = 0; i < COUNT; ++i)
                s.append(to_time_tick(i * 1e-2), static_cast<double>(i));
            done = true;
        });
    while (!done)
    {
        s.commit_pending();
        s.trim_to_max_points(50'000);
    }
    producer.join();
    s.commit_pending();

    const size_t n = s.point_count();
    ASSERT_GE(n, 5000u);
    for (size_t k = 1; k <= 5000; ++k)
    {
        const double i = COUNT - static_cast<double>(k);
        ASSERT_EQ(y_at(s, n - k), i);
        ASSERT_NEAR(x_at(s, n - k), i * 1e-2, TIME_TICK_S);
    }
}

// ---------------------------------------------------------------------------
// Mouse wheel
// ---------------------------------------------------------------------------

TEST(PlotWheelRule, ALivePlotChangesOnlyTheTimeWindow)
{
    EXPECT_EQ(plot_wheel_action(true, false, false, false), PlotWheelAction::TimeWindow);
}

TEST(PlotWheelRule, ShiftOrTheYAxisZoomsY)
{
    for (const bool paused : {false, true})
    {
        EXPECT_EQ(plot_wheel_action(true, false, true, paused), PlotWheelAction::ZoomY);
        EXPECT_EQ(plot_wheel_action(false, true, false, paused), PlotWheelAction::ZoomY);
    }
}

TEST(PlotWheelRule, APausedPlotZoomsBothWays)
{
    EXPECT_EQ(plot_wheel_action(true, false, false, true), PlotWheelAction::ZoomBoth);
}

TEST(PlotWheelRule, OutsideThePlotsNothingHappens)
{
    EXPECT_EQ(plot_wheel_action(false, false, false, false), PlotWheelAction::None);
    EXPECT_EQ(plot_wheel_action(false, false, true, true), PlotWheelAction::None);
}

TEST(PlotWheelRule, ZoomKeepsTheValueUnderThePointer)
{
    const AxisLimits z = zoomed_limits({10.0, 20.0}, 0.25, 0.5);
    EXPECT_DOUBLE_EQ(z.max - z.min, 5.0);
    EXPECT_DOUBLE_EQ(z.min + 0.25 * (z.max - z.min), 12.5);
}
