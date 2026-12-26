#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "core/axis_ticks.hpp"

using namespace spectra;

// Helper: create axes with a single line series spanning [xmin,xmax] x [ymin,ymax]
// static std::unique_ptr<Axes> make_axes(float xmin, float xmax, float ymin, float ymax) {
//     auto ax = std::make_unique<Axes>();
//     float xs[] = {xmin, xmax};
//     float ys[] = {ymin, ymax};
//     ax->line(std::span<const float>(xs, 2), std::span<const float>(ys, 2));
//     return ax;
// }

// --- Basic tick generation ---

TEST(TickGeneration, PositiveRange)
{
    Axes ax;
    ax.xlim(0.0f, 10.0f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 3u);
    EXPECT_LE(ticks.positions.size(), 15u);
    EXPECT_EQ(ticks.positions.size(), ticks.labels.size());
    // All ticks should be within [0, 10]
    for (double v : ticks.positions)
    {
        EXPECT_GE(v, -0.1);
        EXPECT_LE(v, 10.1);
    }
}

TEST(TickGeneration, NegativeRange)
{
    Axes ax;
    ax.xlim(-100.0f, -10.0f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 2u);
    for (double v : ticks.positions)
    {
        EXPECT_GE(v, -101.0);
        EXPECT_LE(v, -9.0);
    }
}

TEST(TickGeneration, CrossingZero)
{
    Axes ax;
    ax.xlim(-5.0f, 5.0f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 3u);
    // Should include zero (or very close to it)
    bool has_zero = false;
    for (double v : ticks.positions)
    {
        if (std::abs(v) < 0.01)
            has_zero = true;
    }
    EXPECT_TRUE(has_zero);
}

TEST(TickGeneration, VerySmallRange)
{
    Axes ax;
    ax.xlim(1.0f, 1.0f + 1e-12f);
    auto ticks = ax.compute_x_ticks();
    // Should produce at least one tick without crashing
    EXPECT_GE(ticks.positions.size(), 1u);
    EXPECT_EQ(ticks.positions.size(), ticks.labels.size());
}

TEST(TickGeneration, ZeroRange)
{
    Axes ax;
    ax.xlim(5.0f, 5.0f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 1u);
}

TEST(TickGeneration, LargeRange)
{
    Axes ax;
    ax.xlim(0.0f, 1e6f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 2u);
    EXPECT_LE(ticks.positions.size(), 25u);
}

TEST(TickGeneration, TinyValues)
{
    Axes ax;
    ax.xlim(1e-8f, 2e-8f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 1u);
}

// --- No "-0" labels ---

TEST(TickGeneration, NoNegativeZeroLabel)
{
    Axes ax;
    ax.xlim(-1.0f, 1.0f);
    auto ticks = ax.compute_x_ticks();
    for (const auto& lbl : ticks.labels)
    {
        EXPECT_NE(lbl, "-0");
    }
}

// --- Deep zoom regression tests ---

TEST(TickGeneration, DeepZoomLabelsDistinguishable)
{
    // Simulate deep zoom near 7.9 (like the bug screenshot)
    // Range ~1e-5 around 7.9 — labels must NOT all show "7.9"
    Axes ax;
    ax.xlim(7.89999f, 7.90001f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 2u);
    // All labels must be unique (distinguishable)
    for (size_t i = 0; i + 1 < ticks.labels.size(); ++i)
    {
        EXPECT_NE(ticks.labels[i], ticks.labels[i + 1])
            << "Tick labels must be distinguishable at deep zoom: index " << i;
    }
}

TEST(TickGeneration, DeepZoomScientificNotation)
{
    // Deep zoom: range ~1e-3 near a non-zero offset (100)
    // Should use enough digits so labels like "100.0001" vs "100.0002" are unique
    Axes ax;
    ax.xlim(100.0f, 100.001f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 2u);
    EXPECT_EQ(ticks.positions.size(), ticks.labels.size());
    // Labels must be unique
    for (size_t i = 0; i + 1 < ticks.labels.size(); ++i)
    {
        EXPECT_NE(ticks.labels[i], ticks.labels[i + 1]);
    }
}

TEST(TickGeneration, DeepZoomNearZero)
{
    // Deep zoom near zero — should produce normal ticks
    Axes ax;
    ax.xlim(-1e-6f, 1e-6f);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 2u);
    // Labels should be unique
    for (size_t i = 0; i + 1 < ticks.labels.size(); ++i)
    {
        EXPECT_NE(ticks.labels[i], ticks.labels[i + 1]);
    }
}

TEST(TickGeneration, DeepZoomFloatPrecisionLimit)
{
    // At the float precision limit for value ~8.0
    // 8 * FLT_EPSILON ≈ 9.5e-7, so range of 1e-5 should work fine
    Axes  ax;
    float center = 8.0f;
    float half   = 5e-6f;
    ax.xlim(center - half, center + half);
    auto ticks = ax.compute_x_ticks();
    EXPECT_GE(ticks.positions.size(), 1u);
    EXPECT_EQ(ticks.positions.size(), ticks.labels.size());
}

// --- Y ticks work the same ---

TEST(TickGeneration, YTicksPositive)
{
    Axes ax;
    ax.ylim(0.0f, 100.0f);
    auto ticks = ax.compute_y_ticks();
    EXPECT_GE(ticks.positions.size(), 3u);
}

// --- Tick density follows the axis length on screen (P1-6) ---

namespace
{

Axes& with_viewport(Axes& ax, float w, float h)
{
    ax.set_viewport(Rect{0.0f, 0.0f, w, h});
    return ax;
}

double tick_step(const TickResult& t)
{
    return t.positions.size() >= 2 ? t.positions[1] - t.positions[0] : 0.0;
}

bool is_nice_step(double step)
{
    const double mant = step / std::pow(10.0, std::floor(std::log10(step)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
    {
        if (std::abs(mant - m) < 1e-9)
            return true;
    }
    return false;
}

size_t decimals_of(const std::string& s)
{
    const auto dot = s.find('.');
    return dot == std::string::npos ? 0 : s.size() - dot - 1;
}

}   // namespace

TEST(TickDensity, WideAxisGetsOneTickPerRoughly90Px)
{
    Axes ax;
    ax.xlim(0.0, 10.0);
    with_viewport(ax, 1200.0f, 700.0f);
    const auto t = ax.compute_x_ticks();
    EXPECT_GE(t.positions.size(), 10u);
    EXPECT_LE(t.positions.size(), 16u);
    const double px = tick_step(t) * 1200.0 / 10.0;
    EXPECT_GE(px, 60.0);
    EXPECT_LE(px, 140.0);
}

TEST(TickDensity, CountGrowsWithAxisLength)
{
    Axes ax;
    ax.xlim(0.0, 100.0);
    ax.ylim(0.0, 100.0);
    size_t last = 0;
    for (float w : {200.0f, 400.0f, 800.0f, 1600.0f})
    {
        with_viewport(ax, w, w);
        const auto t = ax.compute_x_ticks();
        EXPECT_GE(t.positions.size(), last) << "width " << w;
        EXPECT_GE(t.positions.size(), 2u) << "width " << w;
        last            = t.positions.size();
        const auto   ty = ax.compute_y_ticks();
        const double px = tick_step(ty) * w / 100.0;
        EXPECT_GE(px, 40.0) << "height " << w;
        EXPECT_LE(px, 160.0) << "height " << w;
    }
    EXPECT_GE(last, 12u);
}

TEST(TickDensity, StepsAreOneTwoTwoPointFiveFive)
{
    Axes ax;
    for (double hi : {0.7, 3.0, 13.0, 47.0, 250.0, 9000.0})
    {
        ax.xlim(0.0, hi);
        for (float w : {150.0f, 330.0f, 640.0f, 1200.0f})
        {
            with_viewport(ax, w, w);
            const auto t = ax.compute_x_ticks();
            if (t.positions.size() >= 2)
            {
                EXPECT_TRUE(is_nice_step(tick_step(t))) << "hi " << hi << " w " << w;
            }
        }
    }
}

TEST(TickDensity, XLabelsDoNotCollide)
{
    Axes ax;
    ax.xlim(0.0, 123456.0);
    with_viewport(ax, 300.0f, 300.0f);
    const auto t = ax.compute_x_ticks();
    ASSERT_GE(t.positions.size(), 2u);
    size_t widest = 0;
    for (const auto& l : t.labels)
        widest = std::max(widest, l.size());
    const double px = tick_step(t) * 300.0 / 123456.0;
    EXPECT_GE(px, static_cast<double>(widest) * TICK_LABEL_CHAR_PX);
}

TEST(TickDensity, NoViewportFallsBackToModerateCount)
{
    Axes ax;
    ax.xlim(0.0, 10.0);
    const auto t = ax.compute_x_ticks();
    EXPECT_GE(t.positions.size(), 4u);
    EXPECT_LE(t.positions.size(), 11u);
}

// --- Category axes: box, violin and bar series ---

TEST(CategoryTicks, ViolinFiveGroupsLabelsEveryGroup)
{
    Axes                     ax;
    const std::vector<float> v  = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 3.0f, 2.5f};
    auto&                    vi = ax.violin();
    for (int g = 1; g <= 5; ++g)
        vi.add_violin(static_cast<float>(g), v);
    ax.xlim(0.4, 5.6);
    with_viewport(ax, 330.0f, 300.0f);
    const auto t = ax.compute_x_ticks();
    ASSERT_EQ(t.positions.size(), 5u);
    for (int g = 1; g <= 5; ++g)
    {
        EXPECT_DOUBLE_EQ(t.positions[g - 1], static_cast<double>(g));
        EXPECT_EQ(t.labels[g - 1], std::to_string(g));
    }
}

TEST(CategoryTicks, BoxPlotTicksAtIntegerPositions)
{
    Axes                     ax;
    const std::vector<float> v = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    ax.box_plot().add_box(1, v).add_box(2, v).add_box(3, v).add_box(4, v);
    ax.xlim(0.3, 4.7);
    with_viewport(ax, 500.0f, 400.0f);
    const auto t = ax.compute_x_ticks();
    ASSERT_EQ(t.positions.size(), 4u);
    EXPECT_EQ(t.labels.front(), "1");
    EXPECT_EQ(t.labels.back(), "4");
}

TEST(CategoryTicks, HorizontalBarsCategoriesOnY)
{
    Axes                     ax;
    const std::vector<float> p = {1, 2, 3, 4, 5, 6};
    const std::vector<float> h = {3, 7, 2, 9, 4, 6};
    ax.bar(p, h).orientation(BarOrientation::Horizontal);
    ax.ylim(0.4, 6.6);
    ax.xlim(0.0, 10.0);
    with_viewport(ax, 300.0f, 500.0f);
    const auto t = ax.compute_y_ticks();
    ASSERT_EQ(t.positions.size(), 6u);
    for (size_t i = 0; i < 6; ++i)
    {
        EXPECT_DOUBLE_EQ(t.positions[i], static_cast<double>(i + 1));
    }
}

TEST(CategoryTicks, GroupedBarsGetIntegerTicks)
{
    Axes                     ax;
    const std::vector<float> p1 = {0.8f, 1.8f, 2.8f, 3.8f, 4.8f, 5.8f};
    const std::vector<float> p2 = {1.2f, 2.2f, 3.2f, 4.2f, 5.2f, 6.2f};
    const std::vector<float> h  = {3, 7, 2, 9, 4, 6};
    ax.bar(p1, h).bar_width(0.4f);
    ax.bar(p2, h).bar_width(0.4f);
    ax.xlim(0.4, 6.6);
    with_viewport(ax, 300.0f, 500.0f);
    const auto t = ax.compute_x_ticks();
    ASSERT_GE(t.positions.size(), 3u);
    for (double v : t.positions)
    {
        EXPECT_DOUBLE_EQ(v, std::round(v));
    }
    EXPECT_DOUBLE_EQ(tick_step(t), 1.0);
}

TEST(CategoryTicks, CrowdedCategoriesAreThinned)
{
    Axes               ax;
    std::vector<float> p(40);
    std::vector<float> h(40, 1.0f);
    for (int i = 0; i < 40; ++i)
        p[i] = static_cast<float>(i);
    ax.bar(p, h);
    ax.xlim(-0.5, 39.5);
    with_viewport(ax, 300.0f, 300.0f);
    const auto t = ax.compute_x_ticks();
    ASSERT_GE(t.positions.size(), 2u);
    EXPECT_LT(t.positions.size(), 40u);
    for (double v : t.positions)
    {
        EXPECT_DOUBLE_EQ(v, std::round(v));
    }
}

// However far the view is zoomed out, the names are thinned and the ticks end.
TEST(CategoryTicks, NamesFarOutAreThinnedToOne)
{
    constexpr double WIDEST = std::numeric_limits<double>::max();
    Axes             ax;
    ax.bar({"alpha", "beta", "gamma"}, std::vector<float>{1.0f, 2.0f, 3.0f});
    ax.bar({"alpha", "beta", "gamma"}, std::vector<float>{1.0f, 2.0f, 3.0f})
        .orientation(BarOrientation::Horizontal);
    with_viewport(ax, 800.0f, 600.0f);
    for (const AxisLimits& lim : {AxisLimits{-1.0, 1e6},
                                  AxisLimits{-1.0, 1e19},
                                  AxisLimits{-1.0, 1e21},
                                  AxisLimits{-1e30, 1e30},
                                  AxisLimits{-1.0, WIDEST},
                                  AxisLimits{-WIDEST, WIDEST}})
    {
        SCOPED_TRACE(lim.max);
        ax.xlim(lim.min, lim.max);
        ax.ylim(lim.min, lim.max);
        for (const TickResult& t : {ax.compute_x_ticks(), ax.compute_y_ticks()})
        {
            ASSERT_EQ(t.positions.size(), 1u);
            ASSERT_EQ(t.labels.size(), 1u);
            EXPECT_EQ(t.labels[0], "alpha");
        }
    }
}

// The widest limits a file or a call can set: a few finite ticks at most.
TEST(TickGeneration, WidestRangesHaveFiniteTicks)
{
    constexpr double WIDEST = std::numeric_limits<double>::max();
    for (const AxisLimits& lim : {AxisLimits{0.0, 1e300},
                                  AxisLimits{0.0, 1e308},
                                  AxisLimits{1.7e308, WIDEST},
                                  AxisLimits{-1e308, 1e308},
                                  AxisLimits{-WIDEST, WIDEST}})
    {
        for (const bool side_by_side : {false, true})
        {
            LinearTickOptions opt;
            opt.axis_px             = 800.0;
            opt.labels_side_by_side = side_by_side;
            for (const TickResult& t : {generate_linear_ticks(lim.min, lim.max, opt),
                                        generate_sqrt_ticks(lim.min, lim.max, opt)})
            {
                SCOPED_TRACE(lim.max);
                EXPECT_GE(t.positions.size(), 1u);
                EXPECT_LE(t.positions.size(), 40u);
                EXPECT_EQ(t.positions.size(), t.labels.size());
                for (double v : t.positions)
                {
                    EXPECT_TRUE(std::isfinite(v));
                    EXPECT_GE(v, lim.min);
                    EXPECT_LE(v, lim.max);
                }
            }
        }
    }

    Axes ax;
    ax.xscale(ScaleType::Log2);
    ax.xlim(1.0, WIDEST);
    for (double v : ax.compute_x_ticks().positions)
        EXPECT_LE(v, WIDEST);
}

// --- Label formatting (P1-7) ---

TEST(TickFormatting, OnePrecisionPerAxis)
{
    Axes ax;
    ax.ylim(0.0, 1.0);
    with_viewport(ax, 400.0f, 200.0f);
    const auto t = ax.compute_y_ticks();
    ASSERT_GE(t.labels.size(), 3u);
    const size_t d = decimals_of(t.labels.front());
    for (const auto& l : t.labels)
    {
        EXPECT_EQ(decimals_of(l), d) << l;
    }
    EXPECT_EQ(t.labels.front(), d == 1 ? "0.0" : "0.00");
    EXPECT_TRUE(t.offset_label.empty());
}

TEST(TickFormatting, TinyValuesUseMultiplier)
{
    Axes ax;
    ax.ylim(-3.3e-6, 3.3e-6);
    with_viewport(ax, 600.0f, 300.0f);
    const auto t = ax.compute_y_ticks();
    EXPECT_EQ(t.offset_label, "×10⁻⁶");
    for (const auto& l : t.labels)
    {
        EXPECT_EQ(l.find('e'), std::string::npos) << l;
        EXPECT_LE(l.size(), 4u) << l;
    }
}

TEST(TickFormatting, LargeOffsetMovesToCorner)
{
    Axes ax;
    ax.ylim(1.0e7 - 3.3, 1.0e7 + 3.3);
    with_viewport(ax, 600.0f, 300.0f);
    const auto t = ax.compute_y_ticks();
    EXPECT_EQ(t.offset_label, "+10⁷");
    for (size_t i = 0; i < t.labels.size(); ++i)
    {
        EXPECT_LE(t.labels[i].size(), 3u) << t.labels[i];
        EXPECT_NEAR(std::stod(t.labels[i]) + 1.0e7, t.positions[i], 1e-6);
    }
}

// QA S3-10: a narrow range (20.2356..20.2372) puts the offset below the
// data, so every label is >= 0 and counts up (it was "+20.24" with all labels
// negative).  Negative data likewise.
TEST(TickFormatting, OffsetSitsBelowTheDataSoLabelsCountUp)
{
    for (double sign : {1.0, -1.0})
    {
        Axes         ax;
        const double a = sign * 20.2356;
        const double b = sign * 20.2372;
        ax.ylim(std::min(a, b), std::max(a, b));
        with_viewport(ax, 600.0f, 300.0f);
        const auto t = ax.compute_y_ticks();
        ASSERT_FALSE(t.offset_label.empty());
        EXPECT_EQ(t.offset_label, sign > 0.0 ? "+20.23" : "-20.24");
        const double offset = sign > 0.0 ? 20.23 : -20.24;
        ASSERT_GE(t.labels.size(), 3u);
        for (size_t i = 0; i < t.labels.size(); ++i)
        {
            EXPECT_GE(std::stod(t.labels[i]), 0.0) << t.labels[i];
            EXPECT_NEAR(std::stod(t.labels[i]) + offset, t.positions[i], 1e-9);
        }
    }
}

TEST(TickFormatting, EpochSecondsGetOffset)
{
    Axes ax;
    ax.xlim(1700000000.0 - 4320.0, 1700086400.0 + 4320.0);
    with_viewport(ax, 560.0f, 300.0f);
    const auto t = ax.compute_x_ticks();
    EXPECT_EQ(t.offset_label, "+1.7×10⁹");
    ASSERT_GE(t.labels.size(), 3u);
    for (size_t i = 0; i < t.labels.size(); ++i)
    {
        EXPECT_LE(t.labels[i].size(), 6u) << t.labels[i];
        EXPECT_NEAR(std::stod(t.labels[i]) + 1.7e9, t.positions[i], 1e-3);
    }
}

TEST(TickFormatting, FormatterRoundTripsAndNeverPrintsNegativeZero)
{
    TickFormat f;
    f.decimals = 1;
    EXPECT_EQ(format_tick_label(-1e-17, f), "0.0");
    EXPECT_EQ(format_tick_label(0.5, f), "0.5");
    EXPECT_EQ(format_tick_label(1.0, f), "1.0");

    const std::vector<double> pos = {0.0, 0.25, 0.5, 0.75, 1.0};
    const TickFormat          q   = choose_tick_format(pos, 0.25, 0.0, 1.0);
    EXPECT_EQ(q.decimals, 2);
    EXPECT_EQ(q.exponent, 0);
    EXPECT_EQ(q.offset, 0.0);
    EXPECT_EQ(format_tick_label(0.75, q), "0.75");

    const std::vector<double> big = {0.0, 2e6, 4e6};
    const TickFormat          b   = choose_tick_format(big, 2e6, 0.0, 4e6);
    EXPECT_EQ(b.exponent, 6);
    EXPECT_EQ(format_tick_label(4e6, b), "4");
    EXPECT_EQ(format_tick_offset(b), "×10⁶");

    // Plain values in the normal range need no corner label.
    const std::vector<double> mid = {1000.0, 1002.0, 1004.0};
    EXPECT_EQ(format_tick_offset(choose_tick_format(mid, 2.0, 999.0, 1005.0)), "");
}

TEST(TickFormatting, TheOffsetShowsEveryDigit)
{
    // A linear axis in epoch microseconds, zoomed in to about 100 us.
    const double              t   = 1766480523456700.0;
    const std::vector<double> pos = {t, t + 20.0, t + 40.0};
    const TickFormat          f   = choose_tick_format(pos, 20.0, t - 5.0, t + 45.0);
    ASSERT_NE(f.offset, 0.0);

    const std::string text     = format_tick_offset(f);   // "+1.7664805234567×10¹⁵"
    const double      mantissa = std::stod(text.substr(1, text.find("×") - 1));
    EXPECT_DOUBLE_EQ(mantissa * 1e15, f.offset) << text;
}

TEST(TickFormatting, LabelsMatchPositionsWithoutOffset)
{
    Axes ax;
    ax.xlim(-37.0, 112.0);
    with_viewport(ax, 900.0f, 300.0f);
    const auto t = ax.compute_x_ticks();
    EXPECT_TRUE(t.offset_label.empty());
    for (size_t i = 0; i < t.labels.size(); ++i)
    {
        EXPECT_DOUBLE_EQ(std::stod(t.labels[i]), t.positions[i]);
    }
}

// Steps of 1e-6 and below: no label may lose the digits of its step (they
// read "0" on every tick), in any number format and with an offset.
TEST(TickFormatting, SmallStepsKeepTheirDigits)
{
    struct Restore
    {
        ~Restore() { set_tick_label_style({}); }
    } restore;

    for (TickNumberFormat format :
         {TickNumberFormat::Auto, TickNumberFormat::Plain, TickNumberFormat::Scientific})
    {
        set_tick_label_style({format, '.'});
        for (double base : {0.0, 0.003703, -0.003703, 1.0})
        {
            for (double step : {1e-6, 5e-7, 2.5e-7, 2e-9, 1e-12})
            {
                std::vector<double> pos;
                for (int i = 0; i < 5; ++i)
                    pos.push_back(base + i * step);
                const TickFormat f = choose_tick_format(pos, step, pos.front(), pos.back());
                for (double v : pos)
                {
                    const std::string label = format_tick_label(v, f);
                    const double back = std::stod(label) * std::pow(10.0, f.exponent) + f.offset;
                    EXPECT_NEAR(back, v, step * 0.01)
                        << label << " step " << step << " format " << static_cast<int>(format);
                }
            }
        }
    }
}

TEST(TickFormatting, NarrowRangeNearZeroHasDistinctLabels)
{
    Axes ax;
    ax.ylim(0.003703, 0.003707);
    with_viewport(ax, 600.0f, 300.0f);
    const auto t = ax.compute_y_ticks();
    ASSERT_GE(t.labels.size(), 3u);
    for (size_t i = 1; i < t.labels.size(); ++i)
        EXPECT_NE(t.labels[i], t.labels[i - 1]);
}

// The ticks an open plot keeps are made again.
TEST(TickLabelStyle, ReachesAxesThatAreOpen)
{
    struct Restore
    {
        ~Restore() { set_tick_label_style({}); }
    } restore;
    Axes ax;
    ax.xlim(0.0, 400.0);
    ax.ylim(0.0, 1.5);
    with_viewport(ax, 600.0f, 300.0f);
    const auto x = ax.compute_x_ticks();
    const auto y = ax.compute_y_ticks();
    set_tick_label_style({TickNumberFormat::Scientific, ','});
    EXPECT_NE(ax.compute_x_ticks().labels, x.labels);
    EXPECT_NE(ax.compute_y_ticks().labels, y.labels);
    set_tick_label_style({});
    EXPECT_EQ(ax.compute_x_ticks().labels, x.labels);
    EXPECT_EQ(ax.compute_y_ticks().labels, y.labels);
}

// Settings -> Plot Defaults: tick number format and decimal separator.
TEST(TickLabelStyle, FormatAndDecimalSeparator)
{
    using namespace spectra;
    struct Restore
    {
        ~Restore() { set_tick_label_style({}); }
    } restore;

    const std::vector<double> small{0.0, 0.5, 1.0, 1.5};
    const std::vector<double> big{0.0, 2.0e6, 4.0e6};
    const std::vector<double> narrow{1.0e7 - 2.0, 1.0e7, 1.0e7 + 2.0};

    // Auto: plain small values, shared exponent for big ones, offset for narrow.
    TickFormat f = choose_tick_format(small, 0.5, 0.0, 1.5);
    EXPECT_EQ(format_tick_label(1.5, f), "1.5");
    EXPECT_NE(choose_tick_format(big, 2.0e6, 0.0, 4.0e6).exponent, 0);
    EXPECT_NE(choose_tick_format(narrow, 2.0, 1.0e7 - 2.0, 1.0e7 + 2.0).offset, 0.0);

    // Comma separator.
    set_tick_label_style({TickNumberFormat::Auto, ','});
    EXPECT_EQ(format_tick_label(1.5, f), "1,5");
    EXPECT_EQ(format_tick_label(-0.5, f), "-0,5");

    // Plain: full values, no exponent, no offset.
    set_tick_label_style({TickNumberFormat::Plain, '.'});
    f = choose_tick_format(big, 2.0e6, 0.0, 4.0e6);
    EXPECT_EQ(f.exponent, 0);
    EXPECT_EQ(format_tick_label(4.0e6, f), "4000000");
    f = choose_tick_format(narrow, 2.0, 1.0e7 - 2.0, 1.0e7 + 2.0);
    EXPECT_EQ(f.offset, 0.0);
    EXPECT_EQ(f.exponent, 0);
    EXPECT_EQ(format_tick_label(1.0e7 + 2.0, f), "10000002");

    // Scientific: always a shared exponent (none needed within 1..10).
    set_tick_label_style({TickNumberFormat::Scientific, '.'});
    const std::vector<double> hundreds{0.0, 200.0, 400.0};
    f = choose_tick_format(hundreds, 200.0, 0.0, 400.0);
    EXPECT_EQ(f.exponent, 2);
    EXPECT_EQ(format_tick_label(400.0, f), "4");
    EXPECT_EQ(choose_tick_format(small, 0.5, 0.0, 1.5).exponent, 0);

    // Anything but ',' is a point; unknown formats fall back to Auto.
    set_tick_label_style({static_cast<TickNumberFormat>(7), ';'});
    EXPECT_EQ(tick_label_style(), TickLabelStyle{});
}

// ─── Whole numbers ───────────────────────────────────────────────────────────

namespace
{

// The y ticks of a plot 120 px high (one tick per 80 px or so) over [lo, hi].
std::vector<double> short_plot_ticks(Axes& ax, double lo, double hi, float height = 120.0f)
{
    ax.set_viewport({0.0f, 0.0f, 600.0f, height});
    ax.ylim(lo, hi);
    return ax.compute_y_ticks().positions;
}

bool all_whole(const std::vector<double>& ticks)
{
    return !ticks.empty()
           && std::all_of(ticks.begin(), ticks.end(), [](double v) { return v == std::round(v); });
}

}   // namespace

TEST(TickGeneration, WholeValuesHaveWholeTicks)
{
    const std::vector<float> x     = {0, 1, 2, 3};
    const std::vector<float> flag  = {0, 1, std::nanf(""), 1};
    const std::vector<float> real  = {0, 1, 0.5f, 1};
    const std::vector<float> large = {0, 400, 900, 100};
    {
        Axes ax;
        ax.line(x, flag).draw_style(DrawStyle::StepsPost);
        EXPECT_EQ(short_plot_ticks(ax, -0.05, 1.05, 400.0f), (std::vector<double>{0, 1}));
        EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.1, 3.1, 600.0f)));
        // Zoomed in between two of them there would be no tick at all.
        EXPECT_GE(short_plot_ticks(ax, 0.2, 0.8, 400.0f).size(), 2u);
        // One value that is not whole, or the samples of a second line.
        LineSeries& other = ax.line(x, real);
        EXPECT_FALSE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
        other.visible(false);
        EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
    }
    {
        // A line passes through the numbers in between.
        Axes ax;
        ax.line(x, flag);
        EXPECT_FALSE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
        EXPECT_FALSE(all_whole(short_plot_ticks(ax, -1.0, 1.0, 400.0f)));
        EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.1, 3.1, 600.0f)));
    }
    {
        Axes ax;
        ax.chunked_line().set_data(x, flag);
        EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.1, 3.1, 600.0f)));
        ax.chunked_line().set_data(x, real);
        EXPECT_FALSE(all_whole(short_plot_ticks(ax, -0.1, 3.1, 600.0f)));
    }
    {
        Axes ax;
        ax.scatter(x, large);
        EXPECT_EQ(short_plot_ticks(ax, 0.0, 1000.0, 400.0f),
                  (std::vector<double>{0, 200, 400, 600, 800, 1000}));
    }
}

TEST(TickGeneration, WholeTicksFollowAGrowingSeries)
{
    Axes        ax;
    LineSeries& line = ax.line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    line.draw_style(DrawStyle::StepsPost);
    EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
    line.append(2.0f, 0.0f);
    EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
    line.append(3.0f, 0.25f);
    EXPECT_FALSE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
    line.append(4.0f, 1.0f);
    EXPECT_FALSE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
    line.set_y(std::vector<float>{0, 1, 1, 0, 1});
    EXPECT_TRUE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
    // No value at all.
    line.set_y(std::vector<float>(5, std::nanf("")));
    EXPECT_FALSE(all_whole(short_plot_ticks(ax, -0.05, 1.05, 400.0f)));
}
