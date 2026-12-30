// Several bar series on one axes: grouped (side by side), stacked and overlay
// layouts (Axes::bar_mode()), and the sticky baseline of bar autoscale.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <spectra/axes.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_stats.hpp>
#include <utility>
#include <vector>

using namespace spectra;

namespace
{

const std::vector<float> kPos = {0.0f, 1.0f, 2.0f};

// Centre of bar i along the category axis, from its outline (5 points + NaN).
float bar_centre(const BarSeries& b, size_t i)
{
    auto        cat = b.orientation() == BarOrientation::Vertical ? b.x_data() : b.y_data();
    const float lo  = std::min(cat[i * 6], cat[i * 6 + 2]);
    const float hi  = std::max(cat[i * 6], cat[i * 6 + 2]);
    return 0.5f * (lo + hi);
}

float bar_thickness(const BarSeries& b, size_t i)
{
    auto cat = b.orientation() == BarOrientation::Vertical ? b.x_data() : b.y_data();
    return std::abs(cat[i * 6 + 2] - cat[i * 6]);
}

}   // namespace

TEST(BarLayout, DefaultModeIsGrouped)
{
    Axes ax;
    EXPECT_EQ(ax.bar_mode(), BarMode::Grouped);
}

TEST(BarLayout, SingleSeriesKeepsPlainLayout)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3});
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.layout_offset(), 0.0f);
    EXPECT_FLOAT_EQ(a.drawn_width(), 0.8f);
    EXPECT_FLOAT_EQ(bar_centre(a, 1), 1.0f);
    EXPECT_FLOAT_EQ(bar_thickness(a, 1), 0.8f);
}

TEST(BarLayout, GroupedSeriesSitSideBySideCentredOnCategory)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3});
    auto& b = ax.bar(kPos, std::vector<float>{3, 2, 1});
    ax.sync_bar_layout();

    // Two slots of 0.4 inside the 0.8 bar width, 10% gap inside each slot.
    EXPECT_FLOAT_EQ(a.layout_offset(), -0.2f);
    EXPECT_FLOAT_EQ(b.layout_offset(), 0.2f);
    EXPECT_NEAR(a.drawn_width(), 0.36f, 1e-6f);
    EXPECT_NEAR(b.drawn_width(), 0.36f, 1e-6f);
    for (size_t i = 0; i < kPos.size(); ++i)
    {
        EXPECT_NEAR(bar_centre(a, i), kPos[i] - 0.2f, 1e-6f);
        EXPECT_NEAR(bar_centre(b, i), kPos[i] + 0.2f, 1e-6f);
        EXPECT_NEAR(bar_thickness(a, i), 0.36f, 1e-6f);
        // Group centre is the category position.
        EXPECT_NEAR(0.5f * (bar_centre(a, i) + bar_centre(b, i)), kPos[i], 1e-6f);
        // No overlap between neighbours.
        EXPECT_LT(bar_centre(a, i) + 0.18f, bar_centre(b, i) - 0.18f);
    }
    // Values are untouched.
    EXPECT_FLOAT_EQ(a.bar_top(2), 3.0f);
    EXPECT_FLOAT_EQ(a.bar_base(2), 0.0f);
}

TEST(BarLayout, GroupedThreeSeriesUseWidestBarWidth)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3}).bar_width(0.6f);
    auto& b = ax.bar(kPos, std::vector<float>{1, 2, 3}).bar_width(0.9f);
    auto& c = ax.bar(kPos, std::vector<float>{1, 2, 3});
    ax.sync_bar_layout();
    EXPECT_NEAR(a.layout_offset(), -0.3f, 1e-6f);
    EXPECT_NEAR(b.layout_offset(), 0.0f, 1e-6f);
    EXPECT_NEAR(c.layout_offset(), 0.3f, 1e-6f);
    EXPECT_NEAR(c.drawn_width(), 0.27f, 1e-6f);
}

TEST(BarLayout, SeriesWithoutSharedPositionsAreNotRegrouped)
{
    // The manual idiom: bars placed at x -/+ 0.2 with width 0.4.
    Axes  ax;
    auto& a = ax.bar(std::vector<float>{0.8f, 1.8f}, std::vector<float>{1, 2}).bar_width(0.4f);
    auto& b = ax.bar(std::vector<float>{1.2f, 2.2f}, std::vector<float>{2, 1}).bar_width(0.4f);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.layout_offset(), 0.0f);
    EXPECT_FLOAT_EQ(b.layout_offset(), 0.0f);
    EXPECT_FLOAT_EQ(a.drawn_width(), 0.4f);
}

TEST(BarLayout, HiddenSeriesLeaveTheGroup)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3});
    auto& b = ax.bar(kPos, std::vector<float>{3, 2, 1});
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.layout_offset(), -0.2f);
    b.visible(false);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.layout_offset(), 0.0f);
    EXPECT_FLOAT_EQ(a.drawn_width(), 0.8f);
}

TEST(BarLayout, OverlayKeepsOldBehaviour)
{
    Axes ax;
    ax.bar_mode(BarMode::Overlay);
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3});
    auto& b = ax.bar(kPos, std::vector<float>{3, 2, 1});
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(bar_centre(a, 0), 0.0f);
    EXPECT_FLOAT_EQ(bar_centre(b, 0), 0.0f);
    EXPECT_FLOAT_EQ(bar_thickness(b, 0), 0.8f);
    EXPECT_FLOAT_EQ(b.bar_base(0), 0.0f);
    EXPECT_FLOAT_EQ(b.bar_top(0), 3.0f);
}

TEST(BarLayout, StackedBasesAccumulatePositivesAndNegativesSeparately)
{
    Axes ax;
    ax.bar_mode(BarMode::Stacked);
    auto& a = ax.bar(kPos, std::vector<float>{2, -1, 3});
    auto& b = ax.bar(kPos, std::vector<float>{4, -2, -5});
    auto& c = ax.bar(kPos, std::vector<float>{-3, 5, 1});
    ax.sync_bar_layout();

    // Category 0: +2, +4 stack up, -3 goes down from 0.
    EXPECT_FLOAT_EQ(a.bar_base(0), 0.0f);
    EXPECT_FLOAT_EQ(a.bar_top(0), 2.0f);
    EXPECT_FLOAT_EQ(b.bar_base(0), 2.0f);
    EXPECT_FLOAT_EQ(b.bar_top(0), 6.0f);
    EXPECT_FLOAT_EQ(c.bar_base(0), 0.0f);
    EXPECT_FLOAT_EQ(c.bar_top(0), -3.0f);

    // Category 1: -1, -2 stack down, +5 starts at 0.
    EXPECT_FLOAT_EQ(a.bar_top(1), -1.0f);
    EXPECT_FLOAT_EQ(b.bar_base(1), -1.0f);
    EXPECT_FLOAT_EQ(b.bar_top(1), -3.0f);
    EXPECT_FLOAT_EQ(c.bar_base(1), 0.0f);
    EXPECT_FLOAT_EQ(c.bar_top(1), 5.0f);

    // Category 2: +3, -5, +1.
    EXPECT_FLOAT_EQ(b.bar_base(2), 0.0f);
    EXPECT_FLOAT_EQ(b.bar_top(2), -5.0f);
    EXPECT_FLOAT_EQ(c.bar_base(2), 3.0f);
    EXPECT_FLOAT_EQ(c.bar_top(2), 4.0f);

    // Each bar keeps its own value (hover / data tips report it).
    EXPECT_FLOAT_EQ(c.bar_heights()[2], 1.0f);
    // Stacked bars stay full width and centred.
    EXPECT_FLOAT_EQ(bar_centre(b, 1), 1.0f);
    EXPECT_FLOAT_EQ(bar_thickness(b, 1), 0.8f);

    // Autoscale covers the stack (-5 .. 6).
    const auto yl = ax.y_limits();
    EXPECT_LT(yl.min, -5.0);
    EXPECT_GT(yl.max, 6.0);
}

TEST(BarLayout, StackedFollowsDataChanges)
{
    Axes ax;
    ax.bar_mode(BarMode::Stacked);
    auto& a = ax.bar(kPos, std::vector<float>{1, 1, 1});
    auto& b = ax.bar(kPos, std::vector<float>{1, 1, 1});
    EXPECT_NEAR(ax.y_limits().max, 2.1, 1e-6);
    a.set_data(kPos, std::vector<float>{5, 5, 5});
    EXPECT_NEAR(ax.y_limits().max, 6.3, 1e-6);
    EXPECT_FLOAT_EQ(b.bar_base(0), 5.0f);
    // Back to grouped: plain bases again.
    ax.bar_mode(BarMode::Grouped);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(b.bar_base(0), 0.0f);
    EXPECT_FLOAT_EQ(b.bar_top(0), 1.0f);
}

TEST(BarLayout, HorizontalBarsGroupAndStackAlongY)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3}).orientation(BarOrientation::Horizontal);
    auto& b = ax.bar(kPos, std::vector<float>{3, 2, 1}).orientation(BarOrientation::Horizontal);
    ax.sync_bar_layout();
    EXPECT_NEAR(bar_centre(a, 1), 0.8f, 1e-6f);
    EXPECT_NEAR(bar_centre(b, 1), 1.2f, 1e-6f);

    ax.bar_mode(BarMode::Stacked);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(b.bar_base(0), 1.0f);
    EXPECT_FLOAT_EQ(b.bar_top(0), 4.0f);
    // Values run along x and stick to 0 on the left.
    const auto xl = ax.x_limits();
    EXPECT_DOUBLE_EQ(xl.min, 0.0);
    EXPECT_GT(xl.max, 4.0);
}

TEST(BarLayout, VerticalAndHorizontalSeriesDoNotGroupTogether)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, 3});
    auto& b = ax.bar(kPos, std::vector<float>{3, 2, 1}).orientation(BarOrientation::Horizontal);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.layout_offset(), 0.0f);
    EXPECT_FLOAT_EQ(b.layout_offset(), 0.0f);
}

TEST(BarLayout, StackingMatchesLogicalPositionsWithOffsets)
{
    // Same stored positions, different x offsets: different categories.
    Axes ax;
    ax.bar_mode(BarMode::Stacked);
    auto& a = ax.bar(std::vector<float>{0.0f}, std::vector<float>{2.0f});
    auto& b = ax.bar(std::vector<float>{0.0f}, std::vector<float>{3.0f});
    b.x_offset(10.0);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.bar_top(0), 2.0f);
    EXPECT_FLOAT_EQ(b.bar_base(0), 0.0f);
    EXPECT_FLOAT_EQ(b.bar_top(0), 3.0f);

    // Different stored positions, same logical category: they stack.
    Axes  ax2;
    auto& c = ax2.bar(std::vector<float>{10.0f}, std::vector<float>{2.0f});
    auto& d = ax2.bar(std::vector<float>{0.0f}, std::vector<float>{3.0f});
    d.x_offset(10.0);
    ax2.bar_mode(BarMode::Stacked);
    ax2.sync_bar_layout();
    EXPECT_FLOAT_EQ(c.bar_base(0), 0.0f);
    EXPECT_FLOAT_EQ(d.bar_base(0), 2.0f);
    EXPECT_FLOAT_EQ(d.bar_top(0), 5.0f);

    // A value offset is honoured too: stored bases are relative to it.
    Axes  ax3;
    auto& e = ax3.bar(std::vector<float>{0.0f}, std::vector<float>{2.0f});
    auto& f = ax3.bar(std::vector<float>{0.0f}, std::vector<float>{3.0f});
    f.y_offset(100.0);
    ax3.bar_mode(BarMode::Stacked);
    ax3.sync_bar_layout();
    EXPECT_FLOAT_EQ(e.bar_top(0), 2.0f);
    EXPECT_FLOAT_EQ(f.bar_base(0), 2.0f - 100.0f);   // logical 2
    EXPECT_FLOAT_EQ(f.bar_top(0), 5.0f - 100.0f);    // logical 5
    EXPECT_NEAR(ax3.y_limits().max, 5.25, 1e-6);
}

TEST(BarLayout, GroupingMatchesLogicalPositionsWithOffsets)
{
    Axes  ax;
    auto& a = ax.bar(std::vector<float>{0.0f}, std::vector<float>{2.0f});
    auto& b = ax.bar(std::vector<float>{0.0f}, std::vector<float>{3.0f});
    b.x_offset(10.0);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.layout_offset(), 0.0f);   // not sharing a category
    EXPECT_FLOAT_EQ(b.layout_offset(), 0.0f);

    Axes  ax2;
    auto& c = ax2.bar(std::vector<float>{10.0f}, std::vector<float>{2.0f});
    auto& d = ax2.bar(std::vector<float>{0.0f}, std::vector<float>{3.0f});
    d.x_offset(10.0);
    ax2.sync_bar_layout();
    EXPECT_FLOAT_EQ(c.layout_offset(), -0.2f);
    EXPECT_FLOAT_EQ(d.layout_offset(), 0.2f);
}

// ─── Sticky baseline ────────────────────────────────────────────────────────

TEST(BarAutoscale, PositiveBarsSitOnTheAxis)
{
    Axes ax;
    ax.bar(kPos, std::vector<float>{2, 4, 10});
    const auto yl = ax.y_limits();
    EXPECT_DOUBLE_EQ(yl.min, 0.0);    // no margin below the baseline
    EXPECT_DOUBLE_EQ(yl.max, 10.5);   // 5% margin on the other side
    // The category axis keeps its margins.
    const auto xl = ax.x_limits();
    EXPECT_LT(xl.min, -0.4);
    EXPECT_GT(xl.max, 2.4);
}

TEST(BarAutoscale, NegativeBarsHangFromTheAxis)
{
    Axes ax;
    ax.bar(kPos, std::vector<float>{-2, -4, -10});
    const auto yl = ax.y_limits();
    EXPECT_DOUBLE_EQ(yl.max, 0.0);
    EXPECT_DOUBLE_EQ(yl.min, -10.5);
}

TEST(BarAutoscale, MixedSignsKeepBothMargins)
{
    Axes ax;
    ax.bar(kPos, std::vector<float>{-2, 4, 6});
    const auto yl = ax.y_limits();
    EXPECT_LT(yl.min, -2.0);
    EXPECT_GT(yl.max, 6.0);
}

TEST(BarAutoscale, BaselineIsStickyNotZero)
{
    Axes ax;
    ax.bar(kPos, std::vector<float>{3, 4, 5}).baseline(1.0f);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 1.0);
}

TEST(BarAutoscale, OtherDataBelowTheBaselineKeepsTheMargin)
{
    Axes ax;
    ax.bar(kPos, std::vector<float>{2, 4, 10});
    ax.line(std::vector<float>{0, 2}, std::vector<float>{-1, 1});
    EXPECT_LT(ax.y_limits().min, -1.0);
}

TEST(BarAutoscale, TightModeIsUnchanged)
{
    Axes ax;
    ax.autoscale_mode(AutoscaleMode::Tight);
    ax.bar(kPos, std::vector<float>{2, 4, 10});
    const auto yl = ax.y_limits();
    EXPECT_DOUBLE_EQ(yl.min, 0.0);
    EXPECT_DOUBLE_EQ(yl.max, 10.0);
}

TEST(BarAutoscale, AllZeroBarsStillGetARange)
{
    Axes ax;
    ax.bar(kPos, std::vector<float>{0, 0, 0});
    const auto yl = ax.y_limits();
    EXPECT_LT(yl.min, yl.max);
}

// ─── Bars with their own bottoms (waterfall, Gantt) ─────────────────────────

TEST(BarBottoms, EachBarRunsFromItsBottomToItsHeightAboveIt)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{5, 3, -2});
    a.bottoms({0.0, 5.0, 8.0});
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.bar_base(1), 5.0f);
    EXPECT_FLOAT_EQ(a.bar_top(1), 8.0f);
    EXPECT_FLOAT_EQ(a.bar_base(2), 8.0f);
    EXPECT_FLOAT_EQ(a.bar_top(2), 6.0f);
    EXPECT_FLOAT_EQ(a.bar_heights()[2], -2.0f);
    const auto yl = ax.y_limits();
    EXPECT_DOUBLE_EQ(yl.min, 0.0);   // stands on its lowest bottom
    EXPECT_GT(yl.max, 8.0);

    a.bottoms({});
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.bar_base(1), 0.0f);
    EXPECT_FLOAT_EQ(a.bar_top(1), 3.0f);
}

TEST(BarBottoms, KeepTheirPlaceInEveryBarMode)
{
    for (BarMode mode : {BarMode::Grouped, BarMode::Stacked, BarMode::Overlay})
    {
        Axes ax;
        ax.bar_mode(mode);
        auto& below = ax.bar(kPos, std::vector<float>{1, 2, 3});
        auto& above = ax.bar(kPos, std::vector<float>{4, 4, 4});
        above.bottoms({1.0, 2.0, 3.0});
        ax.sync_bar_layout();
        for (const BarSeries* b : {&below, &above})
        {
            EXPECT_FLOAT_EQ(bar_centre(*b, 1), 1.0f);
            EXPECT_FLOAT_EQ(bar_thickness(*b, 1), 0.8f);
        }
        EXPECT_FLOAT_EQ(above.bar_base(2), 3.0f);
        EXPECT_FLOAT_EQ(above.bar_top(2), 7.0f);
    }
}

TEST(BarBottoms, AreNotRoundedOnADateAxis)
{
    const double t0 = 1734000000.0;
    Axes         ax;
    auto&        a = ax.bar(kPos, std::vector<float>{60, 60, 60});
    a.orientation(BarOrientation::Horizontal).bottoms({t0, t0 + 60, t0 + 120});
    a.x_offset(t0);
    ax.sync_bar_layout();
    EXPECT_FLOAT_EQ(a.bar_base(1), 60.0f);
    EXPECT_FLOAT_EQ(a.bar_top(1), 120.0f);
    const auto xl = ax.x_limits();
    EXPECT_DOUBLE_EQ(xl.min, t0);
    EXPECT_NEAR(xl.max, t0 + 189.0, 1.0);
}

// ─── Vector export ──────────────────────────────────────────────────────────

namespace
{
std::string bars_svg(BarMode mode)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.bar_mode(mode);
    ax.bar(kPos, std::vector<float>{1, 2, 3});
    ax.bar(kPos, std::vector<float>{3, 2, 1});
    // Fixed limits: the export must lay the bars out itself (no autoscale).
    ax.xlim(-1.0, 3.0);
    ax.ylim(0.0, 6.0);
    fig.compute_layout();
    return SvgExporter::to_string(fig);
}
}   // namespace

TEST(BarLayout, SvgExportUsesTheBarMode)
{
    const std::string overlay = bars_svg(BarMode::Overlay);
    const std::string grouped = bars_svg(BarMode::Grouped);
    const std::string stacked = bars_svg(BarMode::Stacked);
    EXPECT_NE(overlay, grouped);
    EXPECT_NE(overlay, stacked);
    EXPECT_NE(grouped, stacked);
}

// ─── Round corners (BarSeries::corner_radius()) ─────────────────────────────

namespace
{

// Outline of each bar: its points up to the NaN.
std::vector<std::vector<std::pair<double, double>>> outlines(const BarSeries& b)
{
    std::vector<std::vector<std::pair<double, double>>> out(1);
    for (size_t i = 0; i < b.point_count(); ++i)
    {
        if (std::isnan(b.x_data()[i]))
            out.emplace_back();
        else
            out.back().emplace_back(b.x_data()[i], b.y_data()[i]);
    }
    out.pop_back();   // after the last NaN
    return out;
}

bool has_point(const std::vector<std::pair<double, double>>& outline, double x, double y)
{
    return std::any_of(outline.begin(),
                       outline.end(),
                       [&](const auto& p)
                       { return std::abs(p.first - x) < 1e-5 && std::abs(p.second - y) < 1e-5; });
}

// Area of the filled triangles.
double fill_area(const BarSeries& b)
{
    const auto v    = b.fill_verts();
    double     area = 0.0;
    for (size_t i = 0; i + 9 <= v.size(); i += 9)
        area += 0.5
                * std::abs((v[i + 3] - v[i]) * (v[i + 7] - v[i + 1])
                           - (v[i + 6] - v[i]) * (v[i + 4] - v[i + 1]));
    return area;
}

constexpr auto LIN = ScaleType::Linear;

}   // namespace

TEST(BarCorners, SquareByDefaultAndWhileTheScaleIsNotKnown)
{
    BarSeries plain(kPos, std::vector<float>{1, 2, 3});
    EXPECT_FALSE(plain.set_pixel_scale(LIN, LIN, 0.01, 0.01, 1.0f));
    BarSeries round(kPos, std::vector<float>{1, 2, 3});
    round.corner_radius(8.0f);
    EXPECT_EQ(round.point_count(), plain.point_count());
    EXPECT_EQ(round.fill_vertex_count(), plain.fill_vertex_count());
    round.corner_radius(-3.0f);
    EXPECT_EQ(round.corner_radius(), 0.0f);
    round.corner_radius(std::nanf(""));
    EXPECT_EQ(round.corner_radius(), 0.0f);
}

TEST(BarCorners, OnlyTheEndIsRoundAndTheRadiusIsInPixels)
{
    BarSeries b(std::vector<float>{0.0f, 1.0f}, std::vector<float>{2.0f, -2.0f});
    b.corner_radius(10.0f);
    // A bar is 80 px wide and 200 px high: a pixel is not square in data units.
    ASSERT_TRUE(b.set_pixel_scale(LIN, LIN, 0.01, -0.01, 1.0f));
    b.rebuild_geometry();
    const auto bars = outlines(b);
    ASSERT_EQ(bars.size(), 2u);
    for (size_t i = 0; i < 2; ++i)
    {
        const double x = static_cast<double>(i), end = i == 0 ? 2.0 : -2.0, up = i == 0 ? 1 : -1;
        for (const double side : {-0.4, 0.4})
        {
            EXPECT_TRUE(has_point(bars[i], x + side, 0.0)) << "square at the baseline";
            EXPECT_FALSE(has_point(bars[i], x + side, end));
            EXPECT_TRUE(has_point(bars[i], x + side, end - up * 0.1));
            EXPECT_TRUE(has_point(bars[i], x + side * 0.75, end));
        }
        EXPECT_EQ(bars[i].front(), bars[i].back());
    }
    // Four corners lost (1 - pi/4) r^2 each; the arcs are polygons.
    EXPECT_NEAR(fill_area(b), 2 * 1.6 - 4 * (1.0 - 0.7853981) * 0.01, 4e-4);
    // The same scale again changes nothing, another one does.
    EXPECT_FALSE(b.set_pixel_scale(LIN, LIN, 0.01, 0.01, 1.0f));
    EXPECT_TRUE(b.set_pixel_scale(LIN, LIN, 0.02, 0.01, 1.0f));
}

TEST(BarCorners, ASmallBarGetsTheLargestRadiusThatFits)
{
    BarSeries b(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{1.0f, 0.05f, 0.0f});
    b.corner_radius(1000.0f);
    b.set_pixel_scale(LIN, LIN, 0.01, 0.01, 1.0f);
    b.rebuild_geometry();
    const auto bars = outlines(b);
    ASSERT_EQ(bars.size(), 3u);
    EXPECT_TRUE(has_point(bars[0], 0.0, 1.0)) << "half the width: a half circle";
    EXPECT_TRUE(has_point(bars[1], 1.0 - 0.35, 0.05)) << "the whole height of 5 px";
    EXPECT_EQ(bars[2].size(), 5u) << "nothing to round";
    for (const float v : b.fill_verts())
        EXPECT_TRUE(std::isfinite(v));
}

TEST(BarCorners, HorizontalBarsAreRoundAtTheirEnd)
{
    BarSeries b(std::vector<float>{0.0f}, std::vector<float>{2.0f});
    b.orientation(BarOrientation::Horizontal).corner_radius(10.0f).gradient(true);
    b.set_pixel_scale(LIN, LIN, 0.01, 0.01, 1.0f);
    b.rebuild_geometry();
    const auto bar = outlines(b).at(0);
    EXPECT_TRUE(has_point(bar, 0.0, -0.4));
    EXPECT_TRUE(has_point(bar, 2.0, -0.3));
    EXPECT_TRUE(has_point(bar, 1.9, 0.4));
    // The gradient still goes from one side of the bar to the other.
    const auto v = b.fill_verts();
    for (size_t i = 0; i + 3 <= v.size(); i += 3)
        EXPECT_NEAR(v[i + 2], 0.45f + (1.0f - 0.45f) * (v[i + 1] + 0.4f) / 0.8f, 1e-5f);
}

TEST(BarCorners, OfStackedBarsOnlyTheOutermostIsRound)
{
    Axes  ax;
    auto& a = ax.bar(kPos, std::vector<float>{1, 2, -3}).corner_radius(5.0f);
    auto& b = ax.bar(kPos, std::vector<float>{3, 0, 1}).corner_radius(5.0f);
    ax.bar_mode(BarMode::Stacked);
    ax.sync_bar_layout();
    using R = BarSeries::Rounded;
    EXPECT_EQ(a.rounded(0), R::None);
    EXPECT_EQ(a.rounded(1), R::End) << "a bar of no height does not cover it";
    EXPECT_EQ(a.rounded(2), R::End) << "it is stacked the other way";
    EXPECT_EQ(b.rounded(0), R::End);
    EXPECT_EQ(b.rounded(2), R::End);
    EXPECT_EQ(b.rounded(1), R::Hidden);
    EXPECT_EQ(outlines(b).size(), 2u) << "no line across the round end below";
    ax.bar_mode(BarMode::Grouped);
    ax.sync_bar_layout();
    EXPECT_EQ(a.rounded(0), R::End);
}

TEST(BarCorners, ABarWithItsOwnStartIsRoundAtBothEnds)
{
    Axes  ax;
    auto& b = ax.bar(kPos, std::vector<float>{5, 3, -2}).bottoms({0, 5, 8}).corner_radius(5.0f);
    ax.sync_bar_layout();
    EXPECT_EQ(b.rounded(0), BarSeries::Rounded::End) << "it stands on the baseline";
    EXPECT_EQ(b.rounded(1), BarSeries::Rounded::Both);
    b.set_pixel_scale(LIN, LIN, 0.01, 0.1, 1.0f);
    b.rebuild_geometry();
    const auto bars = outlines(b);
    EXPECT_FALSE(has_point(bars.at(1), 0.6, 5.0));
    EXPECT_FALSE(has_point(bars.at(1), 0.6, 8.0));
    EXPECT_TRUE(has_point(bars.at(1), 0.65, 5.0));
}

TEST(BarCorners, RoundOnALogAxisAndAwayFromTheOrigin)
{
    // Two decades of 100 px each.
    BarSeries b;
    b.set_data(std::vector<double>{1.7e9, 1.7e9 + 1.0}, std::vector<double>{100.0, 100.0});
    b.baseline(1.0f).corner_radius(10.0f);
    b.set_pixel_scale(LIN, ScaleType::Log10, 0.01, 0.01, 1.0f);
    b.rebuild_geometry();
    const auto bar = outlines(b).at(0);
    EXPECT_NEAR(b.x_offset(), 1.7e9, 2.0);
    const double x = 1.7e9 - b.x_offset();
    EXPECT_TRUE(has_point(bar, x - 0.3, 100.0));
    double side_top = 0.0;
    for (const auto& [px, py] : bar)
        if (std::abs(px - (x - 0.4)) < 1e-5)
            side_top = std::max(side_top, py);
    EXPECT_NEAR(std::log10(side_top), 1.9, 1e-4);
}

TEST(BarCorners, AreRoundInSvgFiles)
{
    const auto bar_fill = [](float radius)
    {
        Figure fig({.width = 400, .height = 300});
        auto&  ax = fig.subplot(1, 1, 1);
        ax.bar(kPos, std::vector<float>{1, 2, 3}).corner_radius(radius);
        fig.compute_layout();
        return SvgExporter::to_string(fig).size();
    };
    EXPECT_GT(bar_fill(8.0f), bar_fill(0.0f) + 500);
}
