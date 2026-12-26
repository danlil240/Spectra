// Live pill state, Measure tool maths (snap, deltas on linear / log axes,
// number formatting), data tip stepping / dragging and legend solo.

#include <cmath>
#include <gtest/gtest.h>
#include <numbers>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "ui/overlay/axis_mapping.hpp"
#include "ui/overlay/legend_solo.hpp"
#include "ui/overlay/live_status.hpp"
#include "ui/overlay/measure_math.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/data_marker.hpp"
#endif

using namespace spectra;

namespace
{

constexpr Rect VP{100.0f, 50.0f, 800.0f, 400.0f};

struct Plot
{
    Figure fig{{.width = 1000, .height = 500}};
    Axes&  ax;

    Plot() : ax(fig.subplot(1, 1, 1)) { ax.set_viewport(VP); }
};

}   // namespace

// ─── Snap ───────────────────────────────────────────────────────────────────

TEST(MeasureSnap, SnapsToNearestSampleWithinRadius)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    const std::vector<float> y{0.0f, 1.0f, 4.0f, 9.0f, 16.0f};
    p.ax.line(x, y);
    p.ax.xlim(0.0, 4.0);
    p.ax.ylim(0.0, 16.0);
    const AxisMapping map(p.ax);

    // 5 px right of the sample (2, 4): snaps to it.
    const double sx = map.to_screen_x(2.0) + 5.0;
    const double sy = map.to_screen_y(4.0);
    const auto   s  = measure::snap_to_data(p.ax, map, sx, sy, 12.0);
    ASSERT_TRUE(s.found);
    EXPECT_EQ(s.index, 2u);
    EXPECT_DOUBLE_EQ(s.x, 2.0);
    EXPECT_DOUBLE_EQ(s.y, 4.0);
    EXPECT_NEAR(s.distance_px, 5.0, 1e-6);

    // 40 px away from every sample: no snap.
    EXPECT_FALSE(measure::snap_to_data(p.ax, map, sx + 40.0, sy + 40.0, 12.0).found);
}

TEST(MeasureSnap, SkipsHiddenSeries)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f};
    const std::vector<float> y{0.0f, 1.0f};
    p.ax.line(x, y).visible(false);
    p.ax.xlim(0.0, 1.0);
    p.ax.ylim(0.0, 1.0);
    const AxisMapping map(p.ax);
    EXPECT_FALSE(
        measure::snap_to_data(p.ax, map, map.to_screen_x(1.0), map.to_screen_y(1.0), 12.0).found);
}

TEST(MeasureSnap, LogAxisSnapsToDrawnPosition)
{
    // On a log10 x axis [1, 1000] the sample x = 10 is drawn a third of the
    // way across, not at 1 % as a linear mapping would put it.
    Plot p;
    p.ax.xscale(ScaleType::Log10);
    const std::vector<float> x{1.0f, 10.0f, 100.0f, 1000.0f};
    const std::vector<float> y{1.0f, 2.0f, 3.0f, 4.0f};
    p.ax.line(x, y);
    p.ax.xlim(1.0, 1000.0);
    p.ax.ylim(0.0, 5.0);
    const AxisMapping map(p.ax);
    const double      third = VP.x + VP.w / 3.0;
    const auto        s = measure::snap_to_data(p.ax, map, third + 3.0, map.to_screen_y(2.0), 12.0);
    ASSERT_TRUE(s.found);
    EXPECT_EQ(s.index, 1u);
    EXPECT_DOUBLE_EQ(s.x, 10.0);
}

TEST(MeasureSnap, LargeSortedSeriesUsesWindowAndStillFindsPoint)
{
    Plot               p;
    std::vector<float> x(10000);
    std::vector<float> y(10000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 7);
    }
    p.ax.line(x, y);
    p.ax.xlim(5000.0, 5010.0);
    p.ax.ylim(0.0, 7.0);
    const AxisMapping map(p.ax);
    const auto        s = measure::snap_to_data(p.ax,
                                         map,
                                         map.to_screen_x(5003.0) + 2.0,
                                         map.to_screen_y(5003 % 7),
                                         12.0);
    ASSERT_TRUE(s.found);
    EXPECT_EQ(s.index, 5003u);
}

// ─── Measurement ────────────────────────────────────────────────────────────

TEST(MeasureMath, LocalExtremaAndHoverPreference)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    //                      0     1     2     3     4     5     6
    std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    std::vector<float> y = {0.0f, 2.0f, 1.0f, 1.0f, 5.0f, 5.0f, 3.0f};
    auto&              s = ax.line(x, y);
    EXPECT_FALSE(measure::is_local_extremum(s, 0));   // ends never
    EXPECT_TRUE(measure::is_local_extremum(s, 1));    // peak
    EXPECT_TRUE(measure::is_local_extremum(s, 2));    // a flat trough...
    EXPECT_FALSE(measure::is_local_extremum(s, 3));   // ...is one point, its first sample
    EXPECT_TRUE(measure::is_local_extremum(s, 4));    // a flat top
    EXPECT_FALSE(measure::is_local_extremum(s, 5));
    EXPECT_FALSE(measure::is_local_extremum(s, 6));

    EXPECT_EQ(measure::next_local_extremum(s, 1, 1), std::optional<size_t>(2));
    EXPECT_EQ(measure::next_local_extremum(s, 4, -1), std::optional<size_t>(2));
    EXPECT_EQ(measure::next_local_extremum(s, 1, -1), std::nullopt);
    EXPECT_EQ(measure::next_local_extremum(s, 5, 1), std::nullopt);

    // A peak sample inside the radius wins even when the line is much nearer.
    EXPECT_TRUE(measure::hover_prefers_sample(true, 1.0f, 7.0f, 0.5f));
    // Samples that can be told apart on screen: the sample wins too.
    EXPECT_TRUE(measure::hover_prefers_sample(false, 20.0f, 7.0f, 0.5f));
    // Dense, not a peak: the line wins when clearly closer, else the sample.
    EXPECT_FALSE(measure::hover_prefers_sample(false, 2.0f, 7.0f, 0.5f));
    EXPECT_TRUE(measure::hover_prefers_sample(false, 2.0f, 2.0f, 0.5f));
}

// A counter, a mode, an ADC signal: the steps on the way up or down are no peaks.
TEST(MeasureMath, StepsOfAStaircaseAreNoPeaks)
{
    std::vector<float> x, y;
    for (int i = 0; i < 80; ++i)
    {
        x.push_back(static_cast<float>(i));
        y.push_back(static_cast<float>(i < 40 ? i / 4 : (79 - i) / 4));
    }
    const LineSeries s(x, y);
    EXPECT_EQ(measure::next_local_extremum(s, 9, 1), std::optional<size_t>(36));
    EXPECT_EQ(measure::next_local_extremum(s, 70, -1), std::optional<size_t>(36));
    EXPECT_EQ(measure::next_local_extremum(s, 36, 1), std::nullopt);
    EXPECT_FALSE(measure::is_local_extremum(s, 0));
    EXPECT_FALSE(measure::is_local_extremum(s, 76));   // flat until the end
}

TEST(MeasureMath, AxisUnitFromLabel)
{
    EXPECT_EQ(measure::axis_unit("Time (s)"), "s");
    EXPECT_EQ(measure::axis_unit("Voltage [mV]"), "mV");
    EXPECT_EQ(measure::axis_unit("Speed (m/s)"), "m/s");
    EXPECT_EQ(measure::axis_unit("Force (N (net))"), "N (net)");
    EXPECT_EQ(measure::axis_unit("X Axis"), "");
    EXPECT_EQ(measure::axis_unit("(only brackets)"), "");
    EXPECT_EQ(measure::axis_unit(""), "");
}

TEST(MeasureMath, DifferentUnitsGiveNoDistance)
{
    const auto m = measure::compute_measurement(1.0,
                                                10.0,
                                                4.0,
                                                -2.0,
                                                ScaleType::Linear,
                                                ScaleType::Linear,
                                                "s",
                                                "V");
    EXPECT_DOUBLE_EQ(m.dx, 3.0);
    EXPECT_DOUBLE_EQ(m.dy, -12.0);
    ASSERT_TRUE(m.slope_valid);
    EXPECT_DOUBLE_EQ(m.slope, -4.0);
    EXPECT_FALSE(m.distance_valid);   // seconds and volts must not be mixed

    // Unknown units: no distance either.
    EXPECT_FALSE(
        measure::compute_measurement(0, 0, 3, 4, ScaleType::Linear, ScaleType::Linear, "", "")
            .distance_valid);
}

TEST(MeasureMath, SameUnitGivesDistance)
{
    const auto m = measure::compute_measurement(0.0,
                                                0.0,
                                                3.0,
                                                4.0,
                                                ScaleType::Linear,
                                                ScaleType::Linear,
                                                "m",
                                                "m");
    ASSERT_TRUE(m.distance_valid);
    EXPECT_DOUBLE_EQ(m.distance, 5.0);
}

TEST(MeasureMath, VerticalMeasurementHasNoSlope)
{
    const auto m = measure::compute_measurement(2.0,
                                                0.0,
                                                2.0,
                                                4.0,
                                                ScaleType::Linear,
                                                ScaleType::Linear,
                                                "",
                                                "");
    EXPECT_FALSE(m.slope_valid);
    EXPECT_DOUBLE_EQ(m.dy, 4.0);
}

TEST(MeasureMath, LogAxesMeasureInDataSpaceWithRatio)
{
    // log10 y from 10 to 1000: dy is the data difference (990), plus ×100.
    const auto m = measure::compute_measurement(1.0,
                                                10.0,
                                                2.0,
                                                1000.0,
                                                ScaleType::Linear,
                                                ScaleType::Log10,
                                                "s",
                                                "Pa");
    EXPECT_DOUBLE_EQ(m.dy, 990.0);
    ASSERT_TRUE(m.y_ratio_valid);
    EXPECT_DOUBLE_EQ(m.y_ratio, 100.0);
    EXPECT_FALSE(m.x_ratio_valid);
    EXPECT_FALSE(m.distance_valid);   // never a length across a log axis

    const auto lines = measure::measurement_lines(
        m,
        {.x_unit = "s", .y_unit = "Pa", .xscale = ScaleType::Linear, .yscale = ScaleType::Log10});
    ASSERT_GE(lines.size(), 3u);
    EXPECT_NE(lines[1].find("990 Pa"), std::string::npos) << lines[1];
    EXPECT_NE(lines[1].find("\xC3\x97"
                            "100"),
              std::string::npos)
        << lines[1];
    EXPECT_NE(lines[1].find("2.00 dec"), std::string::npos) << lines[1];
    EXPECT_NE(lines[2].find("Pa/s"), std::string::npos) << lines[2];
}

TEST(MeasureMath, LinesCarryUnitsPerAxis)
{
    const auto m     = measure::compute_measurement(1.0,
                                                10.0,
                                                4.3677,
                                                -193.229,
                                                ScaleType::Linear,
                                                ScaleType::Linear,
                                                "s",
                                                "V");
    const auto lines = measure::measurement_lines(
        m,
        {.x_unit = "s", .y_unit = "V", .x_resolution = 0.01, .y_resolution = 0.5});
    ASSERT_EQ(lines.size(), 3u);   // Δx, Δy, slope — no mixed-unit distance
    EXPECT_EQ(lines[0], "\xCE\x94x  3.37 s");
    EXPECT_EQ(lines[1], "\xCE\x94y  -203 V");
    EXPECT_EQ(lines[2], "slope  -60.35 V/s");
}

// QA S3-19: the Measure tool label leads with the two endpoint values and,
// on a time axis, gives 1/Δx as a frequency.
TEST(MeasureMath, MeasureToolLinesShowEndpoints)
{
    const auto m     = measure::compute_measurement(1.0,
                                                10.0,
                                                5.0,
                                                -193.229,
                                                ScaleType::Linear,
                                                ScaleType::Linear,
                                                "s",
                                                "V");
    const auto lines = measure::measurement_lines(m,
                                                  {.x_unit       = "s",
                                                   .y_unit       = "V",
                                                   .x_resolution = 0.01,
                                                   .y_resolution = 0.5,
                                                   .endpoints    = true});
    ASSERT_EQ(lines.size(), 6u);
    EXPECT_EQ(lines[0], "start  1.00, 10");
    EXPECT_EQ(lines[1], "end  5.00, -193");
    EXPECT_EQ(lines[2], "\xCE\x94x  4.00 s");
    EXPECT_EQ(lines[3], "1/\xCE\x94x  0.25 Hz");
    EXPECT_EQ(lines[4], "\xCE\x94y  -203 V");
    EXPECT_EQ(lines[5], "slope  -50.81 V/s");

    // A date-time X axis prints the endpoints as date-times, no frequency.
    const auto t  = measure::compute_measurement(1709649012.0,
                                                0.0,
                                                1709649072.0,
                                                1.0,
                                                ScaleType::Linear,
                                                ScaleType::Linear,
                                                "s",
                                                "");
    const auto tl = measure::measurement_lines(t,
                                               {.x_unit       = "s",
                                                .x_resolution = 1.0,
                                                .y_resolution = 0.01,
                                                .x_datetime   = true,
                                                .endpoints    = true});
    ASSERT_GE(tl.size(), 4u);
    EXPECT_EQ(tl[0], "start  2024-03-05 14:30:12, 0");
    EXPECT_EQ(tl[2], "\xCE\x94x  60 s");
    EXPECT_EQ(tl[3].find("1/"), std::string::npos) << tl[3];
}

// In a plot with two Y axes the label says which one the values belong to, and
// takes no difference between values of different axes.
TEST(MeasureMath, MeasureToolLinesNameTheAxis)
{
    Figure fig({800, 600});
    Axes&  left = fig.subplot(1, 1, 1);
    left.xlabel("Time (s)");
    left.ylabel("Speed (rpm)");
    left.xlim(0.0, 50.0);
    left.ylim(0.0, 1000.0);
    const measure::MeasureEnd peak{&left, 10.0, 200.0, true};
    const measure::MeasureEnd other{&left, 20.0, 700.0, true};
    auto                      lines = measure::measure_tool_lines(peak, other);
    ASSERT_EQ(lines.size(), 6u);
    EXPECT_EQ(lines[4], "\xCE\x94y  500 rpm");

    Axes& right = left.twinx();
    right.ylabel("Load (V)");
    right.ylim(0.0, 1.0);
    fig.compute_layout();
    EXPECT_EQ(measure::measure_tool_lines(peak, other)[4], "\xCE\x94y  500 rpm  (left axis)");

    const measure::MeasureEnd a{&right, 12.5, 0.9, true};
    const measure::MeasureEnd b{&right, 37.5, 0.1, true};
    lines = measure::measure_tool_lines(a, b);
    ASSERT_EQ(lines.size(), 6u);
    EXPECT_EQ(lines[0], "start  12.5, 0.9");
    EXPECT_EQ(lines[1], "end  37.5, 0.1");
    EXPECT_EQ(lines[2], "\xCE\x94x  25 s");
    EXPECT_EQ(lines[3], "1/\xCE\x94x  0.04 Hz");
    EXPECT_EQ(lines[4], "\xCE\x94y  -0.8 V  (right axis)");
    EXPECT_EQ(lines[5], "slope  -0.032 V/s");

    lines = measure::measure_tool_lines(peak, b);
    ASSERT_EQ(lines.size(), 5u);
    EXPECT_EQ(lines[0], "start  10, 200 rpm  (left axis)");
    EXPECT_EQ(lines[1], "end  37.5, 0.1 V  (right axis)");
    EXPECT_EQ(lines[2], "\xCE\x94x  27.5 s");
    EXPECT_EQ(lines[4].find("500"), std::string::npos) << lines[4];
}

// Both ways of snapping find the samples of the right Y axis.
TEST(MeasureSnap, FindsSamplesOnTheRightAxis)
{
    Figure fig({800, 600});
    Axes&  left = fig.subplot(1, 1, 1);
    left.xlim(0.0, 10.0);
    left.ylim(0.0, 1000.0);
    left.line(std::vector<float>{0.0f, 10.0f}, std::vector<float>{0.0f, 0.0f});
    Axes& right = left.twinx();
    right.ylim(0.0, 1.0);
    auto& small =
        right.line(std::vector<float>{0.0f, 5.0f, 10.0f}, std::vector<float>{0.5f, 0.75f, 0.5f});
    fig.compute_layout();
    const Rect&  vp = left.viewport();
    const double x  = vp.x + vp.w * 0.5 + 3.0;
    const double y  = vp.y + vp.h * 0.25 + 3.0;

    std::vector<measure::SnapPoint> found{
        measure::snap_to_data(left, AxisMapping(left), x, y, 12.0)};
#ifdef SPECTRA_USE_IMGUI
    DataInteraction interaction;
    found.push_back(interaction.snap_to_data(left, x, y, 12.0, true));
#endif
    for (const measure::SnapPoint& p : found)
    {
        ASSERT_TRUE(p.found);
        EXPECT_EQ(p.series, &small);
        EXPECT_EQ(p.axes, &right);
        EXPECT_DOUBLE_EQ(p.x, 5.0);
        EXPECT_NEAR(p.y, 0.75, 1e-6);
        EXPECT_EQ(p.index, 1u);
    }
}

TEST(MeasureMath, FormatValueFollowsResolution)
{
    EXPECT_EQ(measure::format_value(3.3677, 0.01), "3.37");
    EXPECT_EQ(measure::format_value(-203.229, 0.5), "-203");
    EXPECT_EQ(measure::format_value(0.000123, 0.0), "0.000123");
    EXPECT_EQ(measure::format_value(1234567.0, 0.0), "1234567");
    EXPECT_EQ(measure::format_value(1.7e9, 100.0), "1700000000");
    EXPECT_EQ(measure::format_value(0.001, 0.1), "0");
    EXPECT_EQ(measure::format_value(2.5e-7, 1e-9), "2.5e-07");
    EXPECT_EQ(measure::format_value(std::nan(""), 0.0), "nan");
}

TEST(MeasureMath, PixelResolutionGrowsOnLogAxis)
{
    // log10 [1, 1000] over 300 px: one decade per 100 px.
    const double at_10  = measure::pixel_resolution(ScaleType::Log10, {1.0, 1000.0}, 300.0, 10.0);
    const double at_100 = measure::pixel_resolution(ScaleType::Log10, {1.0, 1000.0}, 300.0, 100.0);
    EXPECT_NEAR(at_10, 10.0 * (std::pow(10.0, 0.01) - 1.0), 1e-9);
    EXPECT_NEAR(at_100 / at_10, 10.0, 1e-9);
    EXPECT_DOUBLE_EQ(measure::pixel_resolution(ScaleType::Linear, {0.0, 8.0}, 800.0, 3.0), 0.01);
    EXPECT_EQ(measure::pixel_resolution(ScaleType::Log10, {1.0, 1000.0}, 300.0, -1.0), 0.0);
}

TEST(MeasureMath, FormatFromAxesUsesLabelsAndDatetime)
{
    Plot p;
    p.ax.xlabel("Time");
    p.ax.ylabel("Pressure [kPa]");
    p.ax.xaxis_datetime(true);
    p.ax.xlim(0.0, 800.0);
    p.ax.ylim(0.0, 4.0);
    const auto f = measure::measure_format(p.ax, 10.0, 1.0);
    EXPECT_EQ(f.x_unit, "s");
    EXPECT_EQ(f.y_unit, "kPa");
    EXPECT_DOUBLE_EQ(f.x_resolution, 1.0);
    EXPECT_DOUBLE_EQ(f.y_resolution, 0.01);
}

// ─── Data tip navigation ────────────────────────────────────────────────────

TEST(DataTipNav, StepIndexClampsAtEnds)
{
    LineSeries s(std::vector<float>{0, 1, 2, 3}, std::vector<float>{0, 1, 2, 3});
    EXPECT_EQ(measure::step_index(s, 1, 1).value(), 2u);
    EXPECT_EQ(measure::step_index(s, 1, -1).value(), 0u);
    EXPECT_FALSE(measure::step_index(s, 3, 1).has_value());
    EXPECT_FALSE(measure::step_index(s, 0, -1).has_value());
    EXPECT_EQ(measure::step_index(s, 0, 10).value(), 3u);
}

TEST(DataTipNav, DragIndexFollowsCursorX)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    const std::vector<float> y{5.0f, 0.0f, 5.0f, 0.0f, 5.0f};
    auto&                    s = p.ax.line(x, y);
    p.ax.xlim(0.0, 4.0);
    p.ax.ylim(0.0, 5.0);
    const AxisMapping map(p.ax);
    // Anywhere vertically, x = 2.8 picks sample 3.
    EXPECT_EQ(measure::drag_index(s, map, map.to_screen_x(2.8), VP.y).value(), 3u);
    EXPECT_EQ(measure::drag_index(s, map, map.to_screen_x(2.2), VP.y + VP.h).value(), 2u);
    // Past the ends: clamped to the first / last sample.
    EXPECT_EQ(measure::drag_index(s, map, VP.x - 50.0, VP.y).value(), 0u);
    EXPECT_EQ(measure::drag_index(s, map, VP.x + VP.w + 50.0, VP.y).value(), 4u);
}

TEST(DataTipNav, PointDerivative)
{
    LineSeries s(std::vector<float>{0, 1, 2}, std::vector<float>{0, 2, 6});
    float      d = 0.0f;
    ASSERT_TRUE(measure::point_derivative(s, 1, d));
    EXPECT_FLOAT_EQ(d, 3.0f);
    ASSERT_TRUE(measure::point_derivative(s, 0, d));
    EXPECT_FLOAT_EQ(d, 2.0f);
}

TEST(DataTipNav, PointDerivativeNeedsACurveWithMonotonicX)
{
    float d = 0.0f;
    // Scatter samples are unordered: no slope (QA M11).
    ScatterSeries sc(std::vector<float>{0, 1, 2}, std::vector<float>{0, 2, 6});
    EXPECT_FALSE(measure::point_derivative(sc, 1, d));
    // A line that turns back in x at the sample has no dy/dx there...
    LineSeries loop(std::vector<float>{0, 2, 1}, std::vector<float>{0, 1, 2});
    EXPECT_FALSE(measure::point_derivative(loop, 1, d));
    // ...but decreasing x throughout is fine.
    LineSeries rev(std::vector<float>{2, 1, 0}, std::vector<float>{6, 2, 0});
    ASSERT_TRUE(measure::point_derivative(rev, 1, d));
    EXPECT_FLOAT_EQ(d, 3.0f);
}

// QA S3-16: on dense noisy data the readout slope is fitted over the samples
// within a few pixels, so it follows the curve instead of jumping between
// -0.75 and -13 from one sample to the next.
TEST(DataTipNav, PointDerivativeOverAFewPixelsIgnoresSampleNoise)
{
    std::vector<float> x, y;
    for (int i = 0; i <= 10000; ++i)
    {
        x.push_back(static_cast<float>(i) * 0.001f);
        const float noise = (i / 2) % 2 == 0 ? 0.01f : -0.01f;   // +, +, -, -
        y.push_back(x.back() + noise);
    }
    Figure fig({.width = 1000, .height = 500});
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  s  = ax.line(x, y);
    ax.xlim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 1000.0f, 500.0f});

    const double w = measure::slope_half_window(&ax, 5.0);
    EXPECT_NEAR(w, measure::SLOPE_HALF_WINDOW_PX * 0.01, 1e-9);
    for (size_t i : {4000u, 4001u, 4002u, 4003u})
    {
        float adjacent = 0.0f;
        ASSERT_TRUE(measure::point_derivative(s, i, adjacent));
        EXPECT_GT(std::abs(adjacent - 1.0f), 5.0f) << i;   // the noise, not the curve
        float fitted = 0.0f;
        ASSERT_TRUE(measure::point_derivative(s, i, fitted, w));
        EXPECT_NEAR(fitted, 1.0f, 0.1f) << i;
    }
    // At the ends the window is one-sided.
    float end = 0.0f;
    ASSERT_TRUE(measure::point_derivative(s, 0, end, w));
    EXPECT_NEAR(end, 1.0f, 0.2f);
}

#ifdef SPECTRA_USE_IMGUI
TEST(DataTipNav, MarkerSelectionAndMove)
{
    LineSeries        s(std::vector<float>{0, 1, 2}, std::vector<float>{0, 10, 20});
    DataMarkerManager mgr;
    mgr.add(0.0, 0.0, &s, 0);
    mgr.add(2.0, 20.0, &s, 2);
    EXPECT_EQ(mgr.selected_count(), 0u);

    mgr.select_only(1);
    EXPECT_TRUE(mgr.markers()[1].selected);
    EXPECT_FALSE(mgr.markers()[0].selected);
    mgr.toggle_selected(0);
    EXPECT_EQ(mgr.selected_count(), 2u);

    ASSERT_TRUE(mgr.move_to_point(0, 1));
    EXPECT_EQ(mgr.markers()[0].point_index, 1u);
    EXPECT_DOUBLE_EQ(mgr.markers()[0].data_x, 1.0);
    EXPECT_DOUBLE_EQ(mgr.markers()[0].data_y, 10.0);
    EXPECT_TRUE(mgr.markers()[0].dy_dx_valid);
    EXPECT_FLOAT_EQ(mgr.markers()[0].dy_dx, 10.0f);
    EXPECT_FALSE(mgr.move_to_point(0, 7));   // no such sample

    EXPECT_TRUE(mgr.clear_selection());
    EXPECT_EQ(mgr.selected_count(), 0u);
    EXPECT_FALSE(mgr.clear_selection());
}

// The slope of a tip belongs to the tip: a zoom does not change it, and its label
// names the X range it is fitted over.
TEST(DataTipNav, SlopeOfATipDoesNotFollowTheZoom)
{
    std::vector<double> x, y;
    for (int i = 0; i <= 5000; ++i)
    {
        x.push_back(i * 0.001);
        y.push_back(std::sin(2.0 * std::numbers::pi * 10.0 * x.back()));
    }
    Figure fig({.width = 1000, .height = 500});
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  s  = ax.line(x, y);
    ax.xlabel("Time (s)");
    ax.set_viewport(Rect{0.0f, 0.0f, 1000.0f, 500.0f});
    ax.xlim(0.0, 5.0);

    DataMarkerManager mgr;
    mgr.add(2.7, 0.0, &s, 2700, &ax);
    mgr.refresh_from_series();
    const float at_full_view = mgr.markers()[0].dy_dx;
    EXPECT_NEAR(at_full_view, 50.0f, 10.0f);
    EXPECT_NEAR(mgr.markers()[0].dy_dx_reach, 0.025, 0.0011);
    EXPECT_EQ(measure::slope_text(50.17f, 0.0251, &ax),
              "50.17 (\xC2\xB1"
              "0.025 s)");

    ax.xlim(2.65, 2.75);
    mgr.refresh_from_series();
    EXPECT_FLOAT_EQ(mgr.markers()[0].dy_dx, at_full_view);

    // Put there in this view: between the neighbours, so no range to name.
    ASSERT_TRUE(mgr.move_to_point(0, 2700));
    EXPECT_NEAR(mgr.markers()[0].dy_dx, 62.8f, 0.1f);
    EXPECT_DOUBLE_EQ(mgr.markers()[0].dy_dx_reach, 0.0);
    EXPECT_EQ(measure::slope_text(62.79f, 0.0, &ax), "62.79");
}
#endif

// ─── Live status ────────────────────────────────────────────────────────────

TEST(LiveStatus, FollowingThenPausedBehind)
{
    Plot  p;
    auto& line = p.ax.line();
    for (int i = 0; i <= 20; ++i)
        line.append(static_cast<float>(i), 0.0f);
    p.ax.presented_buffer(5.0f);

    auto st = ui::live_status(p.ax);
    EXPECT_TRUE(st.live);
    EXPECT_TRUE(st.following);
    EXPECT_EQ(ui::live_pill_label(st), "Following");
    ASSERT_TRUE(p.ax.presented_buffer_head().has_value());
    EXPECT_DOUBLE_EQ(*p.ax.presented_buffer_head(), 20.0);

    // Pause, then 12 more seconds of data arrive.
    ui::pause_live_follow(p.ax);
    for (int i = 21; i <= 32; ++i)
        line.append(static_cast<float>(i), 0.0f);
    st = ui::live_status(p.ax);
    EXPECT_FALSE(st.following);
    EXPECT_DOUBLE_EQ(st.behind_seconds, 12.0);
    EXPECT_EQ(ui::live_pill_label(st), "Paused \xC2\xB7 12 s behind");

    ui::resume_live_follow(p.ax);
    st = ui::live_status(p.ax);
    EXPECT_TRUE(st.following);
    EXPECT_DOUBLE_EQ(p.ax.x_limits().max, 32.0);
}

// The x of a file may count rows or milliseconds: only of dates are seconds known.
TEST(LiveStatus, AFileIsNotSaidToBeSecondsBehind)
{
    Plot  p;
    auto& line = p.ax.line();
    line.set_data_binding("csv://log.csv#v");
    for (int i = 0; i <= 20; ++i)
        line.append(static_cast<float>(i), 0.0f);
    p.ax.presented_buffer(5.0f);
    p.ax.xlim(2.0, 7.0);
    EXPECT_EQ(ui::live_pill_label(ui::live_status(p.ax)), "Paused");
    p.ax.xaxis_datetime(true);
    EXPECT_EQ(ui::live_pill_label(ui::live_status(p.ax)), "Paused \xC2\xB7 13 s behind");
}

TEST(LiveStatus, PinnedRightEdgeIsTheHead)
{
    Plot  p;
    auto& line = p.ax.line();
    line.append(0.0f, 0.0f);
    line.append(1.0f, 0.0f);
    p.ax.presented_buffer(10.0f);
    p.ax.set_presented_buffer_right_edge(100.0);
    EXPECT_DOUBLE_EQ(*p.ax.presented_buffer_head(), 100.0);
    p.ax.xlim(40.0, 50.0);   // a pan pauses
    EXPECT_DOUBLE_EQ(ui::live_status(p.ax).behind_seconds, 50.0);
}

// The window went on past the newest sample: the source sends no more.
TEST(LiveStatus, SaysSinceWhenNothingCame)
{
    Plot  p;
    auto& line = p.ax.line();
    line.append(0.0f, 0.0f);
    line.append(10.0f, 0.0f);
    p.ax.presented_buffer(5.0f);
    p.ax.set_presented_buffer_right_edge(10.4);
    EXPECT_TRUE(ui::live_status(p.ax).ok());

    p.ax.set_presented_buffer_right_edge(15.2);
    auto st = ui::live_status(p.ax);
    EXPECT_TRUE(st.following);
    EXPECT_FALSE(st.ok());
    EXPECT_EQ(ui::live_pill_label(st), "No data for 5 s");
    EXPECT_FALSE(ui::live_status(p.fig).ok());
    p.ax.set_presented_buffer_right_edge(10.0 + 600.0);
    EXPECT_EQ(ui::live_pill_label(ui::live_status(p.ax)), "No data for 10 min");

    p.ax.clear_presented_buffer_right_edge();
    EXPECT_TRUE(ui::live_status(p.ax).ok());
    EXPECT_DOUBLE_EQ(p.ax.x_limits().max, 10.0);
    EXPECT_TRUE(p.ax.has_presented_buffer());
}

TEST(LiveStatus, NotLiveAndPannedAhead)
{
    Plot p;
    EXPECT_FALSE(ui::live_status(p.ax).live);
    EXPECT_EQ(ui::live_pill_label(ui::live_status(p.ax)), "");
    EXPECT_FALSE(p.ax.presented_buffer_head().has_value());

    auto& line = p.ax.line();
    line.append(0.0f, 0.0f);
    line.append(10.0f, 0.0f);
    p.ax.presented_buffer(5.0f);
    p.ax.xlim(8.0, 20.0);   // looking past the newest sample
    const auto st = ui::live_status(p.ax);
    EXPECT_DOUBLE_EQ(st.behind_seconds, 0.0);
    EXPECT_EQ(ui::live_pill_label(st), "Paused");
}

TEST(LiveStatus, FormatBehind)
{
    EXPECT_EQ(ui::format_behind(0.42), "0.4 s");
    EXPECT_EQ(ui::format_behind(12.4), "12 s");
    EXPECT_EQ(ui::format_behind(600.0), "10 min");
    EXPECT_EQ(ui::format_behind(5400.0), "90 min");
    EXPECT_EQ(ui::format_behind(9000.0), "2.5 h");
    EXPECT_EQ(ui::format_behind(-3.0), "0.0 s");
}

// ─── Legend solo ────────────────────────────────────────────────────────────

TEST(LegendSolo, SoloAndRestore)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f};
    auto&                    a = p.ax.line(x, x).label("a");
    auto&                    b = p.ax.line(x, x).label("b");
    auto&                    c = p.ax.line(x, x).label("c");
    c.visible(false);   // hidden before the solo: stays hidden after restore

    LegendSolo solo;
    EXPECT_TRUE(solo.toggle(p.ax, b));
    EXPECT_FALSE(a.visible());
    EXPECT_TRUE(b.visible());
    EXPECT_FALSE(c.visible());
    EXPECT_EQ(solo.soloed(p.ax), &b);

    EXPECT_FALSE(solo.toggle(p.ax, b));   // double-click again: restore
    EXPECT_TRUE(a.visible());
    EXPECT_TRUE(b.visible());
    EXPECT_FALSE(c.visible());
    EXPECT_EQ(solo.soloed(p.ax), nullptr);
}

TEST(LegendSolo, SwitchSoloKeepsOriginalState)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f};
    auto&                    a = p.ax.line(x, x).label("a");
    auto&                    b = p.ax.line(x, x).label("b");
    auto&                    c = p.ax.line(x, x).label("c");
    c.visible(false);

    LegendSolo solo;
    solo.toggle(p.ax, a);
    EXPECT_TRUE(solo.toggle(p.ax, c));   // solo a hidden series: it is shown
    EXPECT_FALSE(a.visible());
    EXPECT_FALSE(b.visible());
    EXPECT_TRUE(c.visible());

    solo.toggle(p.ax, c);   // restore the visibility from before the first solo
    EXPECT_TRUE(a.visible());
    EXPECT_TRUE(b.visible());
    EXPECT_FALSE(c.visible());
}

TEST(LegendSolo, SeriesAddedWhileSoloedIsLeftAlone)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f};
    auto&                    a = p.ax.line(x, x).label("a");
    auto&                    b = p.ax.line(x, x).label("b");
    LegendSolo               solo;
    solo.toggle(p.ax, a);
    auto& d = p.ax.line(x, x).label("d");
    solo.toggle(p.ax, a);
    EXPECT_TRUE(a.visible());
    EXPECT_TRUE(b.visible());
    EXPECT_TRUE(d.visible());
}

// Undo and redo set visibilities behind the solo's back (the edit's ops).  A
// solo that was undone is forgotten: soloing the same series again solos it.
TEST(LegendSolo, UndoneSoloIsForgotten)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f};
    auto&                    a = p.ax.line(x, x).label("a");
    auto&                    b = p.ax.line(x, x).label("b");
    LegendSolo               solo;
    ASSERT_TRUE(solo.toggle(p.ax, a));
    b.visible(true);   // undo of the solo
    EXPECT_EQ(solo.soloed(p.ax), nullptr);
    EXPECT_TRUE(solo.toggle(p.ax, a));
    EXPECT_TRUE(a.visible());
    EXPECT_FALSE(b.visible());
    EXPECT_EQ(solo.soloed(p.ax), &a);
}

// A restore that was undone shows the solo again: the next toggle restores
// the visibilities from before the solo.
TEST(LegendSolo, UndoneRestoreIsASoloAgain)
{
    Plot                     p;
    const std::vector<float> x{0.0f, 1.0f};
    auto&                    a = p.ax.line(x, x).label("a");
    auto&                    b = p.ax.line(x, x).label("b");
    auto&                    c = p.ax.line(x, x).label("c");
    c.visible(false);
    LegendSolo solo;
    ASSERT_TRUE(solo.toggle(p.ax, a));
    ASSERT_FALSE(solo.toggle(p.ax, a));
    EXPECT_EQ(solo.soloed(p.ax), nullptr);
    b.visible(false);   // undo of the restore
    EXPECT_EQ(solo.soloed(p.ax), &a);
    EXPECT_FALSE(solo.toggle(p.ax, a));
    EXPECT_TRUE(a.visible());
    EXPECT_TRUE(b.visible());
    EXPECT_FALSE(c.visible());
}

// ─── Overlay geometry (connectors between far-apart points) ─────────────────

TEST(MeasureGeometry, ClipSegmentToViewport)
{
    // Fully inside: unchanged.
    double x0 = 200, y0 = 100, x1 = 300, y1 = 200;
    ASSERT_TRUE(measure::clip_segment(VP, x0, y0, x1, y1));
    EXPECT_DOUBLE_EQ(x0, 200);
    EXPECT_DOUBLE_EQ(y1, 200);

    // Horizontal line far beyond both sides: clipped to the viewport edges.
    x0 = -1e9;
    y0 = 200;
    x1 = 1e9;
    y1 = 200;
    ASSERT_TRUE(measure::clip_segment(VP, x0, y0, x1, y1));
    EXPECT_NEAR(x0, VP.x, 1e-3);
    EXPECT_NEAR(x1, VP.x + VP.w, 1e-3);

    // Entirely outside (above the plot) or non-finite: nothing to draw.
    x0 = -1e9;
    y0 = 0;
    x1 = 1e9;
    y1 = 10;
    EXPECT_FALSE(measure::clip_segment(VP, x0, y0, x1, y1));
    x0 = std::nan("");
    EXPECT_FALSE(measure::clip_segment(VP, x0, y0, x1, y1));
}

TEST(MeasureGeometry, DeepZoomTipConnectorStaysBounded)
{
    // Two tips 1000 units apart, view zoomed to a 0.001-unit span between
    // them: unclipped, the connector is ~8e8 px long (1e8 dashes per frame).
    Plot p;
    p.ax.xlim(500.0, 500.001);
    p.ax.ylim(-1.0, 1.0);
    const AxisMapping map(p.ax);
    double            x0 = map.to_screen_x(0.0), y0 = map.to_screen_y(0.0);
    double            x1 = map.to_screen_x(1000.0), y1 = map.to_screen_y(0.0);
    EXPECT_GT(std::hypot(x1 - x0, y1 - y0), 1e8);
    ASSERT_TRUE(measure::clip_segment(VP, x0, y0, x1, y1));
    const double len = std::hypot(x1 - x0, y1 - y0);
    EXPECT_LE(len, std::hypot(VP.w, VP.h) + 1e-6);
    EXPECT_LE(measure::dash_count(len, 8.0), 100);
    // Even an unclipped length is capped.
    EXPECT_EQ(measure::dash_count(8e8, 8.0), measure::MAX_DASHES);
    EXPECT_EQ(measure::dash_count(0.0, 8.0), 1);
}
