// Issue #108: category tick names, date-time axes, measured left margins and
// legend placement (better "Best", OutsideRight).

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <regex>
#include <spectra/axes.hpp>
#include <spectra/colormap.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "core/datetime_ticks.hpp"
#include "core/figure_layout.hpp"
#include "core/text_metrics.hpp"
#include "core/legend_layout.hpp"
#include "draw/axes_labels.hpp"

using namespace spectra;

namespace
{

// 2024-03-05 14:30:00 UTC
constexpr double T0 = 1709649000.0;

LinearTickOptions x_opts(double px = 800.0)
{
    LinearTickOptions o;
    o.axis_px             = px;
    o.target_px           = X_TICK_TARGET_PX;
    o.labels_side_by_side = true;
    return o;
}

bool is_number(const std::string& s)
{
    return std::regex_match(s, std::regex(R"(-?[0-9]+(\.[0-9]+)?)"));
}

}   // namespace

// ─── Tick labels ────────────────────────────────────────────────────────────

namespace
{

// The labels drawn along the x (or y) axis of a plot area of 710 x 500 pixels,
// from left to right (from top to bottom).
std::vector<std::string> drawn_labels(Axes& ax, bool x_axis)
{
    ax.set_viewport({70.0f, 40.0f, 710.0f, 500.0f});
    const TickLabels all =
        tick_labels(ax,
                    axes_data_map(ax),
                    axes_ticks(ax),
                    {[](const std::string& t) { return inter_text_width(t, TICK_LABEL_FONT_PX); },
                     TICK_LABEL_FONT_PX});
    std::vector<PlacedText> axis;
    for (const PlacedText& t : all.texts)
        if ((t.valign == VAlign::Middle) != x_axis)
            axis.push_back(t);
    std::sort(axis.begin(),
              axis.end(),
              [&](const PlacedText& a, const PlacedText& b)
              { return x_axis ? a.x < b.x : a.y < b.y; });
    std::vector<std::string> out;
    for (const PlacedText& t : axis)
        out.push_back(t.text);
    return out;
}

using Labels = std::vector<std::string>;

}   // namespace

TEST(TickLabels, AReversedAxisHasTheSameTicksAndLabels)
{
    for (const ScaleType scale : {ScaleType::Linear, ScaleType::Log10, ScaleType::Sqrt})
        for (const bool x_axis : {true, false})
        {
            SCOPED_TRACE(std::to_string(static_cast<int>(scale)) + (x_axis ? " x" : " y"));
            size_t     marks  = 0;
            const auto labels = [&](double from, double to)
            {
                Axes ax;
                ax.xscale(scale);
                ax.yscale(scale);
                ax.xlim(from, to);
                ax.ylim(from, to);
                ax.minor_ticks(true);
                Labels out = drawn_labels(ax, x_axis);
                marks      = axes_frame(ax, axes_data_map(ax), axes_ticks(ax)).ticks.size();
                return out;
            };
            const Labels up       = labels(1.0, 1000.0);
            const size_t up_marks = marks;
            ASSERT_GE(up.size(), 4u);
            EXPECT_EQ(labels(1000.0, 1.0), Labels(up.rbegin(), up.rend()));
            EXPECT_EQ(marks, up_marks);
        }
}

TEST(TickLabels, FixedTicksMayComeInAnyOrder)
{
    Axes ax;
    ax.xlim(-180.0, 0.0);
    ax.ylim(-180.0, 0.0);
    ax.xticks({0.0, -45.0, -90.0, -180.0}, {"none", "45", "90", "180"});
    ax.yticks({0.0, -45.0, -90.0, -180.0});
    EXPECT_EQ(drawn_labels(ax, true), (Labels{"180", "90", "45", "none"}));
    EXPECT_EQ(drawn_labels(ax, false), (Labels{"0", "-45", "-90", "-180"}));

    // One too close to another is left out, also when others come between them.
    ax.xticks({-180.0, -90.0, 0.0, -179.5, -45.0});
    ax.yticks({-45.0, -179.5, 0.0, -90.0, -180.0});
    EXPECT_EQ(drawn_labels(ax, true), (Labels{"-180.0", "-90.0", "-45.0", "0"}));
    EXPECT_EQ(drawn_labels(ax, false), (Labels{"0", "-45.0", "-90.0", "-180.0"}));
}

// ─── Calendar helpers ───────────────────────────────────────────────────────

// Seconds of a day without its date.
TEST(DateTimeTicks, ATimeOfDayHasNoDate)
{
    const double noon = 12.0 * 3600.0;
    EXPECT_EQ(format_datetime_readout(noon + 15.25, 1e-3), "12:00:15.250");
    EXPECT_EQ(format_datetime_readout(86400.0 + 600.0), "00:10:00");   // past midnight
    TickResult t = generate_datetime_ticks(noon, noon + 60.0);
    EXPECT_TRUE(t.offset_label.empty()) << t.offset_label;
    ASSERT_FALSE(t.labels.empty());
    EXPECT_EQ(t.labels.front(), "12:00:00");
    t = generate_datetime_ticks(noon + 1.0, noon + 1.5);
    EXPECT_EQ(t.offset_label, "12:00");
    t = generate_datetime_ticks(86400.0 - 1200.0, 86400.0 + 1200.0);
    EXPECT_NE(std::find(t.labels.begin(), t.labels.end(), "00:00"), t.labels.end());
}

TEST(DateTimeTicks, CivilConversionRoundTrips)
{
    EXPECT_EQ(days_from_civil(1970, 1, 1), 0);
    EXPECT_EQ(days_from_civil(2000, 3, 1), 11017);
    EXPECT_EQ(days_from_civil(1969, 12, 31), -1);

    const CivilTime c = civil_from_epoch(T0);
    EXPECT_EQ(c.year, 2024);
    EXPECT_EQ(c.month, 3);
    EXPECT_EQ(c.day, 5);
    EXPECT_EQ(c.hour, 14);
    EXPECT_EQ(c.minute, 30);
    EXPECT_NEAR(c.second, 0.0, 1e-6);

    const CivilTime leap = civil_from_epoch(days_from_civil(2024, 2, 29) * 86400.0 + 1.5);
    EXPECT_EQ(leap.month, 2);
    EXPECT_EQ(leap.day, 29);
    EXPECT_NEAR(leap.second, 1.5, 1e-6);
}

// ─── Date-time ticks ────────────────────────────────────────────────────────

// The tolerance for "a hair below a whole second" grew with the time of day:
// after noon every sample within 40 ms of a second was shown at that second.
TEST(DateTimeTicks, MillisecondsStayExactInTheAfternoon)
{
    const double noon = days_from_civil(2024, 3, 10) * 86400.0 + 13 * 3600.0;
    EXPECT_NEAR(civil_from_epoch(noon + 0.040).second, 0.040, 1e-6);
    EXPECT_NEAR(civil_from_epoch(noon + 59.980).second, 59.980, 1e-6);
    EXPECT_EQ(format_datetime_readout(noon + 0.040, 1e-3), "2024-03-10 13:00:00.040");
    // Rounding errors of the time itself still give the whole second.
    const CivilTime c = civil_from_epoch(std::nextafter(noon, 0.0));
    EXPECT_EQ(c.hour, 13);
    EXPECT_EQ(c.second, 0.0);

    const TickResult r = generate_datetime_ticks(noon, noon + 0.1);
    ASSERT_GE(r.labels.size(), 3u);
    for (size_t i = 1; i < r.labels.size(); ++i)
        EXPECT_NE(r.labels[i], r.labels[i - 1]);
}

TEST(DateTimeTicks, FixedTicksReadAsTimes)
{
    const double day = days_from_civil(2024, 3, 10) * 86400.0;
    Axes         ax;
    ax.xaxis_datetime(true);
    ax.xlim(day, day + 3 * 86400.0);
    const auto labels = [&](std::vector<double> t)
    {
        ax.xticks(std::move(t));
        return ax.compute_x_ticks().labels;
    };
    using Labels = std::vector<std::string>;
    EXPECT_EQ(labels({day, day + 86400.0}), (Labels{"Mar 10", "Mar 11"}));
    EXPECT_EQ(labels({day + 3600.0, day + 5400.0}), (Labels{"01:00", "01:30"}));
    EXPECT_EQ(ax.compute_x_ticks().offset_label, "2024-03-10");
    EXPECT_EQ(labels({day + 3600.0, day + 90000.0}), (Labels{"Mar 10 01:00", "Mar 11 01:00"}));
    EXPECT_EQ(labels({day + 1.0, day + 61.5}), (Labels{"00:00:01.0", "00:01:01.5"}));
}

TEST(DateTimeTicks, HoursAreClockTimesWithDateInCorner)
{
    const TickResult t = generate_datetime_ticks(T0, T0 + 6 * 3600.0, x_opts());
    ASSERT_GE(t.positions.size(), 3u);
    ASSERT_EQ(t.positions.size(), t.labels.size());
    for (size_t i = 0; i < t.positions.size(); ++i)
    {
        // Whole hours / minutes, labelled HH:MM.
        EXPECT_EQ(std::fmod(t.positions[i], 60.0), 0.0) << t.labels[i];
        EXPECT_TRUE(std::regex_match(t.labels[i], std::regex(R"([0-2][0-9]:[0-5][0-9])")))
            << t.labels[i];
    }
    EXPECT_EQ(t.offset_label, "2024-03-05");
}

TEST(DateTimeTicks, MidnightNamesTheDay)
{
    // 18:00 .. 06:00 next day: the 00:00 tick shows the new date.
    const double     lo = days_from_civil(2024, 3, 5) * 86400.0 + 18 * 3600.0;
    const TickResult t  = generate_datetime_ticks(lo, lo + 12 * 3600.0, x_opts());
    EXPECT_NE(std::find(t.labels.begin(), t.labels.end(), "Mar 06"), t.labels.end());
}

// The date in the corner stands under the last tick: it is that tick's.
TEST(DateTimeTicks, TheCornerNamesTheDayOfTheLastTick)
{
    // 30 Mar 16:01 .. 31 Mar 11:19.
    const double     mar30 = days_from_civil(2026, 3, 30) * 86400.0;
    const double     lo    = mar30 + 16 * 3600.0 + 60.0;
    const double     hi    = mar30 + (24 + 11) * 3600.0 + 19 * 60.0;
    const TickResult t     = generate_datetime_ticks(lo, hi, x_opts());
    EXPECT_EQ(t.offset_label, "2026-03-31");
    EXPECT_EQ(generate_datetime_ticks(hi, lo, x_opts()).offset_label, "2026-03-30");

    // Ticks a few seconds apart: midnight names the new day there too.
    const double     midnight = mar30 + 86400.0;
    const TickResult s        = generate_datetime_ticks(midnight - 20.0, midnight + 20.0, x_opts());
    EXPECT_NE(std::find(s.labels.begin(), s.labels.end(), "Mar 31"), s.labels.end());
    EXPECT_EQ(s.offset_label, "2026-03-31");

    // Below a second the corner has the minute too.
    const TickResult f = generate_datetime_ticks(midnight - 0.25, midnight + 0.25, x_opts());
    EXPECT_EQ(f.offset_label, "2026-03-31 00:00");
}

TEST(DateTimeTicks, DaysMonthsAndYears)
{
    // Two weeks: day ticks at midnight labelled "Mon DD", year in the corner.
    TickResult days = generate_datetime_ticks(T0, T0 + 14 * 86400.0, x_opts());
    ASSERT_GE(days.positions.size(), 2u);
    for (size_t i = 0; i < days.positions.size(); ++i)
    {
        EXPECT_EQ(std::fmod(days.positions[i], 86400.0), 0.0);
        EXPECT_TRUE(std::regex_match(days.labels[i], std::regex(R"([A-Z][a-z]{2} [0-3][0-9])")))
            << days.labels[i];
    }
    EXPECT_EQ(days.offset_label, "2024");

    // Fourteen months: month ticks on the 1st; January shows the year.
    TickResult months = generate_datetime_ticks(T0, T0 + 425 * 86400.0, x_opts(1200.0));
    ASSERT_GE(months.positions.size(), 3u);
    for (double p : months.positions)
        EXPECT_EQ(civil_from_epoch(p).day, 1);
    EXPECT_NE(std::find(months.labels.begin(), months.labels.end(), "2025"), months.labels.end());

    // Thirty years: January 1st ticks labelled with the year.
    TickResult years = generate_datetime_ticks(T0, T0 + 30 * 365.25 * 86400.0, x_opts());
    ASSERT_GE(years.positions.size(), 2u);
    for (size_t i = 0; i < years.positions.size(); ++i)
    {
        const CivilTime c = civil_from_epoch(years.positions[i]);
        EXPECT_EQ(c.month, 1);
        EXPECT_EQ(c.day, 1);
        EXPECT_EQ(years.labels[i], std::to_string(c.year));
    }
}

TEST(DateTimeTicks, SubSecondLabelsShowFractionalSeconds)
{
    const TickResult t = generate_datetime_ticks(T0 + 7.0, T0 + 7.5, x_opts());
    ASSERT_GE(t.positions.size(), 2u);
    for (const auto& l : t.labels)
        EXPECT_TRUE(std::regex_match(l, std::regex(R"([0-5][0-9]\.[0-9]+)"))) << l;
    EXPECT_EQ(t.offset_label, "2024-03-05 14:30");
}

TEST(DateTimeTicks, XLabelsDoNotCollide)
{
    // A narrow axis must widen the step until the labels fit side by side.
    for (double range : {60.0, 3600.0, 86400.0 * 3, 86400.0 * 90, 86400.0 * 3650})
    {
        const LinearTickOptions o = x_opts(240.0);
        const TickResult        t = generate_datetime_ticks(T0, T0 + range, o);
        ASSERT_FALSE(t.positions.empty()) << range;
        for (size_t i = 1; i < t.positions.size(); ++i)
        {
            const double gap_px = (t.positions[i] - t.positions[i - 1]) * 240.0 / range;
            const double need   = std::max(inter_text_width(t.labels[i], 13.0f),
                                         inter_text_width(t.labels[i - 1], 13.0f));
            EXPECT_GE(gap_px, need) << range << " " << t.labels[i];
        }
    }
}

TEST(DateTimeTicks, AxesOptionSwitchesTickLabels)
{
    Axes                ax;
    std::vector<double> x = {T0, T0 + 3 * 3600.0};
    std::vector<double> y = {0.0, 1.0};
    ax.plot(std::span<const double>(x), std::span<const double>(y));
    ax.xlim(T0, T0 + 3 * 3600.0);
    ax.set_viewport({0.0f, 0.0f, 800.0f, 400.0f});

    EXPECT_FALSE(ax.xaxis_datetime());
    const TickResult numeric = ax.compute_x_ticks();
    ASSERT_FALSE(numeric.labels.empty());
    EXPECT_TRUE(is_number(numeric.labels.front())) << numeric.labels.front();

    ax.xaxis_datetime(true);
    EXPECT_TRUE(ax.xaxis_datetime());
    const TickResult dt = ax.compute_x_ticks();
    ASSERT_GE(dt.labels.size(), 2u);
    EXPECT_NE(dt.labels.front().find(':'), std::string::npos) << dt.labels.front();
    EXPECT_EQ(dt.offset_label, "2024-03-05");

    // The y axis is independent.
    EXPECT_FALSE(ax.yaxis_datetime());
    EXPECT_TRUE(is_number(ax.compute_y_ticks().labels.front()));
}

// ─── Category bar ticks ─────────────────────────────────────────────────────

TEST(CategoryTicks, IntegerBarsGetOneTickPerCategory)
{
    Axes               ax;
    std::vector<float> pos = {1, 2, 3, 4, 5, 6};
    std::vector<float> h   = {3, 5, 2, 7, 4, 6};
    ax.bar(pos, h);
    ax.auto_fit();
    ax.set_viewport({70.0f, 40.0f, 710.0f, 500.0f});
    const TickResult t = ax.compute_x_ticks();
    EXPECT_EQ(t.positions, std::vector<double>({1, 2, 3, 4, 5, 6}));
}

TEST(CategoryTicks, NamedBarsGetTheirNames)
{
    Axes                     ax;
    std::vector<std::string> names = {"apples", "bananas", "cherries", "dates"};
    std::vector<float>       h     = {3, 5, 2, 7};
    auto&                    bars  = ax.bar(names, h);
    EXPECT_EQ(bars.categories(), names);
    EXPECT_EQ(bars.bar_positions(), std::vector<float>({0, 1, 2, 3}));
    ax.auto_fit();
    ax.set_viewport({70.0f, 40.0f, 710.0f, 500.0f});

    const TickResult t = ax.compute_x_ticks();
    EXPECT_EQ(t.positions, std::vector<double>({0, 1, 2, 3}));
    EXPECT_EQ(t.labels, names);
    EXPECT_TRUE(t.offset_label.empty());
    // The value axis stays numeric.
    EXPECT_TRUE(is_number(ax.compute_y_ticks().labels.front()));
}

TEST(CategoryTicks, HorizontalBarsNameTheYAxis)
{
    Axes               ax;
    std::vector<float> pos = {0, 1, 2};
    std::vector<float> h   = {4, 1, 3};
    ax.bar(pos, h).orientation(BarOrientation::Horizontal).categories({"north", "south", "east"});
    ax.auto_fit();
    ax.set_viewport({70.0f, 40.0f, 710.0f, 500.0f});
    const TickResult t = ax.compute_y_ticks();
    EXPECT_EQ(t.labels, std::vector<std::string>({"north", "south", "east"}));
    EXPECT_TRUE(is_number(ax.compute_x_ticks().labels.front()));
}

TEST(CategoryTicks, CrowdedNamesAreThinned)
{
    Axes                     ax;
    std::vector<std::string> names;
    std::vector<float>       h;
    for (int i = 0; i < 40; ++i)
    {
        names.push_back("category number " + std::to_string(i));
        h.push_back(static_cast<float>(i % 7));
    }
    ax.bar(names, h);
    ax.auto_fit();
    ax.set_viewport({70.0f, 40.0f, 600.0f, 400.0f});
    const TickResult t = ax.compute_x_ticks();
    ASSERT_GE(t.positions.size(), 2u);
    EXPECT_LT(t.positions.size(), 40u);
    EXPECT_EQ(t.labels.front(), "category number 0");
    const double px_per_unit = 600.0 / (ax.x_limits().max - ax.x_limits().min);
    const double gap_px      = (t.positions[1] - t.positions[0]) * px_per_unit;
    EXPECT_GE(gap_px, inter_text_width(t.labels.front(), 13.0f));
}

// ─── Left margin fits the y tick labels ─────────────────────────────────────

TEST(LeftMargin, ShortLabelsKeepTheStyleMargin)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.plot(std::vector<float>{0, 1, 2}, std::vector<float>{0, 1, 0.5f});
    ax.ylabel("value");
    fig.compute_layout();
    EXPECT_FLOAT_EQ(ax.viewport().x, fig.style().margin_left);
}

TEST(LeftMargin, LongLabelsGrowTheMarginAndAlignTheColumn)
{
    Figure fig({.width = 900, .height = 700});
    auto&  top = fig.subplot(2, 1, 1);
    top.bar(std::vector<float>{0, 1, 2}, std::vector<float>{1, 2, 3})
        .orientation(BarOrientation::Horizontal)
        .categories({"a fairly long category name", "short", "another long label"});
    top.ylabel("region");
    auto& bottom = fig.subplot(2, 1, 2);
    bottom.plot(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    fig.compute_layout();

    const float need = left_label_extent(top);
    EXPECT_GT(need, fig.style().margin_left);
    // Room for the labels inside the figure, and both rows share the left edge.
    EXPECT_GE(top.viewport().x + 0.5f, need);
    EXPECT_FLOAT_EQ(bottom.viewport().x, top.viewport().x);
    // The right edge does not move.
    EXPECT_FLOAT_EQ(top.viewport().x + top.viewport().w, 900.0f - fig.style().margin_right);
}

TEST(LeftMargin, SvgTickLabelsStayInsideTheFigure)
{
    Figure fig({.width = 800, .height = 500});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.bar(std::vector<float>{0, 1}, std::vector<float>{2, 3})
        .orientation(BarOrientation::Horizontal)
        .categories({"Extremely long category label", "x"});
    ax.ylabel("category");
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);

    // <text x="..." ...>Extremely long category label</text>, right-aligned at x.
    const std::regex re(
        R"re(<text x="([0-9.\-]+)"[^>]*text-anchor="end"[^>]*>Extremely long category label<)re");
    std::smatch m;
    ASSERT_TRUE(std::regex_search(svg, m, re)) << "category tick label missing from SVG";
    const float right = std::stof(m[1].str());
    EXPECT_GE(right - inter_text_width("Extremely long category label", 13.0f), 0.0f);
}

// ─── Legend placement ───────────────────────────────────────────────────────

TEST(LegendBest, SparseLineThroughCornerCounts)
{
    // Two points outside the view; the segment between them crosses the
    // top-right corner.  Point sampling alone never saw it.
    Axes ax;
    ax.plot(std::vector<float>{6.0f, 11.0f}, std::vector<float>{11.0f, 6.0f}).label("diag");
    ax.xlim(0.0, 10.0);
    ax.ylim(0.0, 10.0);
    const Rect vp{0.0f, 0.0f, 500.0f, 500.0f};
    ax.set_viewport(vp);
    const size_t tr =
        legend_layout::overlap_score(ax, vp, LegendPosition::TopRight, 100.0f, 60.0f, 12.0f);
    EXPECT_GT(tr, 10u);
    EXPECT_NE(legend_layout::choose_best_corner(ax, vp, 100.0f, 60.0f, 12.0f),
              LegendPosition::TopRight);
}

TEST(LegendBest, MarkerSizeCountsNearTheBox)
{
    // A large marker just outside the box still covers it.
    Axes ax;
    ax.scatter(std::vector<float>{9.9f}, std::vector<float>{9.9f}).size(40.0f).label("m");
    ax.xlim(0.0, 10.0);
    ax.ylim(0.0, 10.0);
    const Rect vp{0.0f, 0.0f, 500.0f, 500.0f};
    ax.set_viewport(vp);
    // Box at bottom-right never contains the point; top-right does via radius.
    EXPECT_GT(legend_layout::overlap_score(ax, vp, LegendPosition::TopRight, 60.0f, 40.0f, 30.0f),
              0u);
}

TEST(LegendOutside, ReservesAStripRightOfThePlot)
{
    auto make = [](LegendPosition pos)
    {
        auto  fig = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        auto& ax  = fig->subplot(1, 1, 1);
        ax.plot(std::vector<float>{0, 1}, std::vector<float>{0, 1}).label("first series");
        ax.plot(std::vector<float>{0, 1}, std::vector<float>{1, 0}).label("second");
        fig->legend().position = pos;
        fig->compute_layout();
        return fig;
    };
    auto        inside  = make(LegendPosition::TopRight);
    auto        outside = make(LegendPosition::OutsideRight);
    const Rect& vin     = inside->axes()[0]->viewport();
    const Rect& vout    = outside->axes()[0]->viewport();
    EXPECT_EQ(inside->axes()[0]->outside_legend_area().w, 0.0f);
    EXPECT_LT(vout.w, vin.w);
    EXPECT_FLOAT_EQ(vout.x, vin.x);

    const AxesBase& ax   = *outside->axes()[0];
    const Rect      area = legend_layout::legend_area(ax, LegendPosition::OutsideRight);
    EXPECT_GE(area.x, vout.x + vout.w);
    EXPECT_LE(area.x + area.w, 800.0f);
    // A one-column legend of the two labels fits the strip.
    const float label_w = inter_text_width("first series", legend_layout::OUTSIDE_AUTO_FONT_PX);
    EXPECT_GE(area.w, 2.0f * (8.0f + 2.0f) + 28.0f + label_w);
    const Rect box = legend_layout::place(area, LegendPosition::OutsideRight, 120.0f, 50.0f);
    EXPECT_FLOAT_EQ(box.x, area.x);
    EXPECT_FLOAT_EQ(box.y, vout.y);

    // No labelled series: nothing is reserved.
    Figure plain({.width = 800, .height = 600});
    auto&  pax = plain.subplot(1, 1, 1);
    pax.plot(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    plain.legend().position = LegendPosition::OutsideRight;
    plain.compute_layout();
    EXPECT_FLOAT_EQ(pax.viewport().w, vin.w);
}

// QA S3-R2: subplots stacked in a column (the CSV picker's "Subplots", which
// share x) keep aligned plot areas when only one of them has an outside
// legend strip, so one time sits at the same x in every subplot.
TEST(LegendOutside, StackedSubplotsKeepAlignedPlotAreas)
{
    for (LegendPosition pos : {LegendPosition::OutsideRight, LegendPosition::Best})
    {
        Figure             fig({.width = 1400, .height = 800});
        auto&              top    = fig.subplot(3, 1, 1);
        auto&              middle = fig.subplot(3, 1, 2);
        auto&              bottom = fig.subplot(3, 1, 3);
        std::vector<float> x(200), y(200);
        for (size_t i = 0; i < x.size(); ++i)
        {
            x[i] = static_cast<float>(i);
            y[i] = (i % 2) ? 1.0f : -1.0f;   // fills every corner: Best goes outside
        }
        top.line(x, x);   // unlabelled: no legend entry, no strip of its own
        middle.line(x, y).label("volume");
        bottom.line(x, y).label("a much longer series name");
        fig.share_x(ShareAxes::All);
        fig.legend().position = pos;
        fig.compute_layout();

        ASSERT_GT(bottom.outside_legend_area().w, 0.0f) << static_cast<int>(pos);
        ASSERT_GT(middle.outside_legend_area().w, 0.0f) << static_cast<int>(pos);
        EXPECT_EQ(top.outside_legend_area().w, 0.0f);
        auto right = [](const Axes& a) { return a.viewport().x + a.viewport().w; };
        EXPECT_FLOAT_EQ(right(top), right(bottom)) << static_cast<int>(pos);
        EXPECT_FLOAT_EQ(right(middle), right(bottom)) << static_cast<int>(pos);
        EXPECT_FLOAT_EQ(top.viewport().x, bottom.viewport().x);
        // Each strip still holds its own legend: it starts right of the plot.
        EXPECT_GE(middle.outside_legend_area().x, right(middle) - 0.5f);
        EXPECT_EQ(legend_layout::effective_position(top, fig.legend()), pos);
    }
}

// QA S7-21: a right y axis (twinx) or a colorbar narrows only its own plot,
// so in a stacked column the others give up the same room and one time still
// sits at the same x in every subplot (spectra-px4 "GPS / EKF Health").
TEST(LegendOutside, StackedSubplotsLineUpWithRightAxisOrColorbar)
{
    std::vector<float> x(200), y(200);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 7);
    }
    auto right = [](const Axes& a) { return a.viewport().x + a.viewport().w; };

    for (LegendPosition pos : {LegendPosition::Best, LegendPosition::OutsideRight})
    {
        Figure fig({.width = 1400, .height = 800});
        auto&  top    = fig.subplot(3, 1, 1);
        auto&  middle = fig.subplot(3, 1, 2);
        auto&  bottom = fig.subplot(3, 1, 3);
        top.line(x, y).label("fix type");
        Axes& tw = top.twinx();
        tw.line(x, x).label("satellites (R)");
        tw.ylabel("satellites");
        middle.scatter(x, y).color_values(x).colormap(ColormapType::Viridis);
        middle.show_colorbar(true);
        bottom.line(x, y).label("a much longer series name");
        fig.share_x(ShareAxes::All);
        fig.legend().position = pos;
        fig.compute_layout();

        EXPECT_FLOAT_EQ(right(middle), right(top)) << static_cast<int>(pos);
        EXPECT_FLOAT_EQ(right(bottom), right(top)) << static_cast<int>(pos);
        EXPECT_FLOAT_EQ(top.viewport().x, bottom.viewport().x);
        EXPECT_FLOAT_EQ(right(tw), right(top));   // the twin keeps its host's plot area
        EXPECT_FLOAT_EQ(tw.viewport().x, top.viewport().x);
        // The right axis labels still fit between the plot and the legend.
        if (top.outside_legend_area().w > 0.0f)
        {
            EXPECT_GE(top.outside_legend_area().x, right(top) + left_label_extent(tw) - 0.5f);
        }
    }
}

TEST(LegendOutside, SvgDrawsTheLegendOutsideThePlot)
{
    Figure fig({.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.plot(std::vector<float>{0, 1}, std::vector<float>{0, 1}).label("outside label");
    fig.legend().position = LegendPosition::OutsideRight;
    fig.compute_layout();
    const std::string svg = SvgExporter::to_string(fig);
    const auto        g   = svg.find("<g class=\"legend\">");
    ASSERT_NE(g, std::string::npos);
    const std::regex  re(R"re(<rect x="([0-9.\-]+)")re");
    std::smatch       m;
    const std::string tail = svg.substr(g);
    ASSERT_TRUE(std::regex_search(tail, m, re));
    EXPECT_GE(std::stof(m[1].str()), ax.viewport().x + ax.viewport().w);
}

// A twin shares its host's x axis: an x scale or date-time axis set on the
// host after twinx() reaches the twin too (it used to keep the one it was
// created with, so its series were mapped with another x scale).
TEST(TwinAxes, FollowsItsHostsXAxisSetLater)
{
    spectra::Figure fig;
    auto&           host = fig.subplot(1, 1, 1);
    auto&           twin = host.twinx();
    host.xscale(spectra::ScaleType::Log10);
    host.xaxis_datetime(true);
    EXPECT_EQ(twin.xscale(), spectra::ScaleType::Log10);
    EXPECT_TRUE(twin.xaxis_datetime());
    host.xscale(spectra::ScaleType::Linear);
    host.xaxis_datetime(false);
    EXPECT_EQ(twin.xscale(), spectra::ScaleType::Linear);
    EXPECT_FALSE(twin.xaxis_datetime());
}

// Switching the host to an automatic mode clears the x limits it shares with
// its twin (the twin used to keep them, so a figure rebuilt from both showed
// the host at the twin's fixed limits).
TEST(TwinAxes, AnAutomaticModeClearsTheSharedXLimits)
{
    spectra::Figure fig;
    auto&           host = fig.subplot(1, 1, 1);
    host.xlim(0.0, 10.0);
    auto& twin = host.twinx();
    ASSERT_TRUE(twin.explicit_xlim());
    host.autoscale_mode(spectra::AutoscaleMode::Padded);
    EXPECT_FALSE(host.explicit_xlim());
    EXPECT_FALSE(twin.explicit_xlim());

    // The same holds for axes joined with sharey().
    auto& left  = fig.subplot(1, 2, 1);
    auto& right = fig.subplot(1, 2, 2);
    right.sharey(left);
    left.ylim(-1.0, 1.0);
    ASSERT_TRUE(right.explicit_ylim());
    right.autoscale_mode(spectra::AutoscaleMode::Fit);
    EXPECT_FALSE(left.explicit_ylim());
    EXPECT_FALSE(right.explicit_ylim());
}

// Doubles score like the floats nearest to them, and are not copied for it.
TEST(LegendBest, LinesAndScattersOfDoublesScoreLikeFloats)
{
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i < 10'000; ++i)
    {
        x.push_back(0.01 * i);
        y.push_back(0.01 * i + 0.1 * (i % 7));
    }
    const std::vector<float> xf(x.begin(), x.end());
    const std::vector<float> yf(y.begin(), y.end());
    const Rect               vp{0.0f, 0.0f, 600.0f, 400.0f};
    for (const bool scatter : {false, true})
    {
        SCOPED_TRACE(scatter);
        Figure      figs[2];
        std::size_t memory   = 0;
        const auto  bytes    = [&figs] { return figs[0].axes()[0]->series()[0]->memory_bytes(); };
        const auto  add_data = [scatter](Axes& ax, const auto& xs, const auto& ys)
        {
            if (scatter)
                ax.scatter().set_x(std::span(xs)).set_y(std::span(ys));
            else
                ax.line().set_x(std::span(xs)).set_y(std::span(ys));
            ax.xlim(0.0, 100.0);
            ax.ylim(0.0, 100.0);
        };
        add_data(figs[0].subplot(1, 1, 1), x, y);
        add_data(figs[1].subplot(1, 1, 1), xf, yf);
        memory            = bytes();
        std::size_t total = 0;
        for (const LegendPosition corner : legend_layout::BEST_CANDIDATES)
        {
            const auto score = [&](const Figure& fig) {
                return legend_layout::overlap_score(*fig.axes()[0],
                                                    vp,
                                                    corner,
                                                    150.0f,
                                                    90.0f,
                                                    12.0f);
            };
            EXPECT_EQ(score(figs[0]), score(figs[1]));
            total += score(figs[0]);
        }
        EXPECT_GT(total, 0u);
        EXPECT_EQ(bytes(), memory);
    }
}

// Names with the same start differ at the end: too long for the legend, they
// lose their middle.  Other names keep their start.
TEST(LegendNames, LongNamesWithTheSameStartKeepTheirEnds)
{
    const auto cut_names = [](const std::vector<std::string>& names)
    {
        Figure                   fig({.width = 420, .height = 300});
        auto&                    ax = fig.subplot(1, 1, 1);
        const std::vector<float> v{0.0f, 1.0f};
        for (const auto& name : names)
            ax.line(v, v).label(name);
        fig.legend().position = LegendPosition::TopLeft;
        fig.compute_layout();
        const std::string        svg = SvgExporter::to_string(fig);
        const std::regex         text(">([^<]*\xE2\x80\xA6[^<]*)</text>");
        std::vector<std::string> cut;
        for (std::sregex_iterator it(svg.begin(), svg.end(), text), end; it != end; ++it)
            cut.push_back((*it)[1]);
        return cut;
    };
    const std::string body = "/vehicle/estimator/local_position/and/a/rather/long/topic/name";
    const auto        same = cut_names({body + "/x", body + "/y"});
    ASSERT_EQ(same.size(), 2u);
    EXPECT_TRUE(same[0].ends_with("/x")) << same[0];
    EXPECT_TRUE(same[1].ends_with("/y")) << same[1];

    const auto other = cut_names({"first " + body, "second " + body});
    ASSERT_EQ(other.size(), 2u);
    EXPECT_TRUE(other[0].starts_with("first /vehicle")) << other[0];
    EXPECT_TRUE(other[0].ends_with("\xE2\x80\xA6")) << other[0];
}
