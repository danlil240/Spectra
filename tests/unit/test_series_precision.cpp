// Unit tests for the live-plot rules of spectra-ros that need no ROS: stored
// precision of a growing series, and what the mouse wheel does on a plot.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <atomic>
#include <cmath>
#include <span>
#include <thread>
#include <vector>

#include "adapters/ros2/plot_wheel_rule.hpp"
#include "adapters/ros2/series_precision.hpp"

using namespace spectra;
using namespace spectra::adapters::ros2;

namespace
{

double x_at(const LineSeries& s, size_t i)
{
    return s.x_offset() + static_cast<double>(s.x_data()[i]);
}

double y_at(const LineSeries& s, size_t i)
{
    return s.y_offset() + static_cast<double>(s.y_data()[i]);
}

// Appends `count` samples at 1 kHz from `start_s`, a "frame" every 16 samples,
// and drops everything older than 30 s as a live plot does.
void run_ramp(LineSeries& s, SeriesPrecision& p, double start_s, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        s.append(SeriesPrecision::time_x(start_s + static_cast<double>(i) * 1e-3),
                 static_cast<double>(i));
        if (i % 16 == 15)
        {
            p.recenter(s);
            s.erase_before(start_s + static_cast<double>(i) * 1e-3 - 30.0);
        }
    }
    p.recenter(s);
}

}   // namespace

TEST(SeriesPrecision, AKilohertzSeriesKeepsItsTimeStampsAfterHours)
{
    for (const double start_s : {0.0, 3600.0, 5.0 * 3600.0})
    {
        LineSeries      s;
        SeriesPrecision p;
        run_ramp(s, p, start_s, 100'000);

        const size_t n = s.point_count();
        ASSERT_GT(n, 10'000u) << start_s;
        for (size_t i = n - 10'000; i < n; ++i)
        {
            const double expected = start_s + y_at(s, i) * 1e-3;
            ASSERT_NEAR(x_at(s, i), expected, SeriesPrecision::TIME_TICK_S) << start_s;
            ASSERT_NEAR(x_at(s, i) - x_at(s, i - 1), 1e-3, 2.0 * SeriesPrecision::TIME_TICK_S);
        }
    }
}

TEST(SeriesPrecision, SeriesOfOneMessageKeepTheSameX)
{
    // The second field joins later, so its offsets move at other moments.
    LineSeries      a;
    LineSeries      b;
    SeriesPrecision pa;
    SeriesPrecision pb;
    for (int i = 0; i < 400'000; ++i)
    {
        const double x = SeriesPrecision::time_x(3587.123456 + i * 1.0e-3);
        a.append(x, 1.0);
        if (i >= 70'001)
            b.append(x, 2.0);
        if (i % 10 == 0)
            pa.recenter(a);
        if (i % 16 == 0)
            pb.recenter(b);
    }
    pa.recenter(a);
    pb.recenter(b);

    const size_t na = a.point_count();
    const size_t nb = b.point_count();
    ASSERT_GT(nb, 30'000u);
    for (size_t k = 1; k <= 30'000; ++k)
        ASSERT_EQ(x_at(a, na - k), x_at(b, nb - k)) << k;
}

TEST(SeriesPrecision, ALatitudeKeepsItsSmallChanges)
{
    LineSeries      s;
    SeriesPrecision p;
    for (int i = 0; i < 5000; ++i)
    {
        const double lat = 31.2611234 + i * 1e-7;   // about 1 cm a step
        p.note_y(lat);
        s.append(SeriesPrecision::time_x(i * 0.01), lat);
        if (i % 2 == 0)
            p.recenter(s);
    }
    const size_t n = s.point_count();
    for (size_t i = n - 100; i < n; ++i)
        EXPECT_NEAR(y_at(s, i), 31.2611234 + static_cast<double>(i) * 1e-7, 2e-9);
}

TEST(SeriesPrecision, ValuesThatFitInAFloatGetNoYOffset)
{
    LineSeries      s;
    SeriesPrecision p;
    for (int i = 0; i < 500; ++i)
    {
        p.note_y(1000.0 + i % 2);
        s.append(i * 0.1, 1000.0 + i % 2);
        p.recenter(s);
    }
    EXPECT_EQ(y_at(s, 498), 1000.0);
    EXPECT_EQ(y_at(s, 499), 1001.0);
}

TEST(SeriesPrecision, RecenterOfAnEmptySeriesDoesNothing)
{
    LineSeries      s;
    SeriesPrecision p;
    EXPECT_FALSE(p.recenter(s));
}

TEST(SeriesPrecision, SamplesAppendedWhileTheOffsetsMoveAreKept)
{
    LineSeries        s;
    SeriesPrecision   p;
    constexpr int     COUNT = 200'000;
    std::atomic<bool> done{false};
    s.set_thread_safe(true);
    std::thread producer(
        [&]
        {
            for (int i = 0; i < COUNT; ++i)
                s.append(SeriesPrecision::time_x(i * 1e-2), static_cast<double>(i));
            done = true;
        });
    while (!done)
        p.recenter(s);
    producer.join();
    p.recenter(s);

    ASSERT_EQ(s.point_count(), static_cast<size_t>(COUNT));
    for (int i = COUNT - 5000; i < COUNT; ++i)
    {
        ASSERT_EQ(y_at(s, static_cast<size_t>(i)), static_cast<double>(i));
        ASSERT_NEAR(x_at(s, static_cast<size_t>(i)), i * 1e-2, 2.0 * SeriesPrecision::TIME_TICK_S);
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
