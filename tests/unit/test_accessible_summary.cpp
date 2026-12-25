#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "ui/accessibility/accessible_summary.hpp"

using namespace spectra;

// ─── accessible_figure_summary ───────────────────────────────────────────────

TEST(AccessibleSummary, EmptyFigureProducesOutput)
{
    Figure      fig;
    std::string summary = accessible_figure_summary(fig);
    EXPECT_FALSE(summary.empty());
    // An empty figure still produces a reasonable description
    EXPECT_NE(summary.find("axes"), std::string::npos);
}

TEST(AccessibleSummary, FigureWithAxesContainsAxesCount)
{
    Figure fig;
    fig.subplot(1, 2, 1);
    fig.subplot(1, 2, 2);

    std::string summary = accessible_figure_summary(fig);
    EXPECT_NE(summary.find("2 axes"), std::string::npos);
}

TEST(AccessibleSummary, FigureWithGridDimensionsShown)
{
    Figure fig;
    fig.subplot(2, 2, 1);
    fig.subplot(2, 2, 2);
    fig.subplot(2, 2, 3);
    fig.subplot(2, 2, 4);

    std::string summary = accessible_figure_summary(fig);
    // Grid description should appear
    EXPECT_NE(summary.find("grid"), std::string::npos);
}

TEST(AccessibleSummary, FigureContainsSeriesLabels)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title("Sensor Data");

    float x[] = {1.0f, 2.0f, 3.0f};
    float y[] = {10.0f, 20.0f, 30.0f};
    ax.line(x, y).label("temperature");

    std::string summary = accessible_figure_summary(fig);
    EXPECT_NE(summary.find("temperature"), std::string::npos);
}

TEST(AccessibleSummary, FigureContainsSeriesCount)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {1.0f, 2.0f};
    float y[] = {1.0f, 2.0f};
    ax.line(x, y).label("s1");
    ax.line(x, y).label("s2");
    ax.line(x, y).label("s3");

    std::string summary = accessible_figure_summary(fig);
    EXPECT_NE(summary.find("3 series"), std::string::npos);
}

// ─── accessible_axes_summary ─────────────────────────────────────────────────

TEST(AccessibleSummary, AxesSummaryContainsIndex)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title("Temperature");

    std::string summary = accessible_axes_summary(ax, 0);
    EXPECT_NE(summary.find("Axes 1"), std::string::npos);
}

TEST(AccessibleSummary, AxesSummaryContainsTitle)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.title("Temperature vs Time");

    std::string summary = accessible_axes_summary(ax, 0);
    EXPECT_NE(summary.find("Temperature vs Time"), std::string::npos);
}

TEST(AccessibleSummary, AxesSummaryContainsLabels)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlabel("Time (s)");
    ax.ylabel("Temp (°C)");

    std::string summary = accessible_axes_summary(ax, 0);
    EXPECT_NE(summary.find("Time (s)"), std::string::npos);
    EXPECT_NE(summary.find("Y:"), std::string::npos);
}

TEST(AccessibleSummary, AxesSummaryContainsSeriesLabel)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {0.0f, 1.0f};
    float y[] = {0.0f, 1.0f};
    ax.line(x, y).label("my_series");

    std::string summary = accessible_axes_summary(ax, 0);
    EXPECT_NE(summary.find("my_series"), std::string::npos);
}

TEST(AccessibleSummary, AxesSummaryWithAxisLimits)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 10.0);
    ax.ylim(-5.0, 5.0);

    SummaryOptions opts;
    opts.include_axis_ranges = true;
    std::string summary      = accessible_axes_summary(ax, 0, opts);
    EXPECT_NE(summary.find("X view"), std::string::npos);
    EXPECT_NE(summary.find("Y view"), std::string::npos);
}

// ─── accessible_series_summary ───────────────────────────────────────────────

TEST(AccessibleSummary, SeriesSummaryContainsTypeAndLabel)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {1.0f, 2.0f, 3.0f};
    float y[] = {4.0f, 5.0f, 6.0f};
    auto& s   = ax.line(x, y);
    s.label("signal");

    const auto& sv      = ax.series();
    std::string summary = accessible_series_summary(*sv[0], 0);
    EXPECT_NE(summary.find("line"), std::string::npos);
    EXPECT_NE(summary.find("signal"), std::string::npos);
}

TEST(AccessibleSummary, SeriesSummaryContainsPointCount)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    float y[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    ax.line(x, y).label("pts");

    const auto&    sv = ax.series();
    SummaryOptions opts;
    opts.include_point_count = true;
    std::string summary      = accessible_series_summary(*sv[0], 0, opts);
    EXPECT_NE(summary.find("5 points"), std::string::npos);
}

TEST(AccessibleSummary, SeriesSummaryContainsRange)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {0.0f, 1.0f, 2.0f};
    float y[] = {-10.0f, 0.0f, 10.0f};
    ax.line(x, y).label("range_test");

    const auto&    sv = ax.series();
    SummaryOptions opts;
    opts.include_series_ranges = true;
    std::string summary        = accessible_series_summary(*sv[0], 0, opts);
    EXPECT_NE(summary.find("Y range"), std::string::npos);
}

TEST(AccessibleSummary, HiddenSeriesIndicatesHidden)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {0.0f};
    float y[] = {0.0f};
    ax.line(x, y).label("hidden").visible(false);

    const auto& sv      = ax.series();
    std::string summary = accessible_series_summary(*sv[0], 0);
    EXPECT_NE(summary.find("hidden"), std::string::npos);
}

// ─── ChunkedLineSeries LoD info ───────────────────────────────────────────────

TEST(AccessibleSummary, ChunkedSeriesIncludesLoDInfo)
{
    Figure fig;
    auto&  ax      = fig.subplot(1, 1, 1);
    auto&  chunked = ax.chunked_line();
    chunked.label("streaming");

    float x[] = {0.0f, 1.0f, 2.0f};
    float y[] = {0.0f, 1.0f, 0.0f};
    chunked.set_data(x, y);

    const auto&    sv = ax.series();
    SummaryOptions opts;
    opts.include_lod_info = true;
    std::string summary   = accessible_series_summary(*sv[0], 0, opts);
    EXPECT_NE(summary.find("LoD level"), std::string::npos);
}

// ─── max_series_in_summary option ────────────────────────────────────────────

TEST(AccessibleSummary, MaxSeriesInSummaryLimitsDetail)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    float x[] = {0.0f, 1.0f};
    float y[] = {0.0f, 1.0f};
    for (int i = 0; i < 10; ++i)
        ax.line(x, y).label("s" + std::to_string(i));

    SummaryOptions opts;
    opts.max_series_in_summary = 3;
    std::string summary        = accessible_axes_summary(ax, 0, opts);

    // Should mention "and N more"
    EXPECT_NE(summary.find("more"), std::string::npos);
}

// A figure with 3D axes was "Figure with 0 axes".
TEST(AccessibleSummary, Holds3DAxes)
{
    using V = std::vector<float>;
    Figure fig(FigureConfig{.width = 800, .height = 600});
    auto&  ax = fig.subplot3d(1, 2, 1);
    ax.title("Hill");
    ax.surface(V{0.0f, 1.0f}, V{0.0f, 1.0f}, V{1.0f, 2.0f, 3.0f, 4.0f}).label("ground");
    fig.subplot3d(1, 2, 2).line3d(V{0.0f, 1.0f}, V{2.0f, 3.0f}, V{4.0f, 9.0f}).label("path");
    const std::string s = accessible_figure_summary(fig);
    EXPECT_NE(s.find("Figure with 2 axes"), std::string::npos) << s;
    EXPECT_NE(s.find("Hill"), std::string::npos) << s;
    EXPECT_NE(s.find("surface 'ground' (2 by 2 grid)"), std::string::npos) << s;
    EXPECT_NE(s.find("Z range: 1 to 4"), std::string::npos) << s;
    EXPECT_NE(s.find("3D line 'path' (2 points)"), std::string::npos) << s;
}

TEST(AccessibleSummary, HoldsTheRightAxis)
{
    using V = std::vector<float>;
    Figure fig(FigureConfig{.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(V{0.0f, 1.0f}, V{1.0f, 2.0f}).label("left");
    Axes& right = ax.twinx();
    right.ylabel("Height");
    right.line(V{0.0f, 1.0f}, V{100.0f, 600.0f}).label("up");
    const std::string s = accessible_figure_summary(fig);
    EXPECT_NE(s.find("Right axis [Y: Height]"), std::string::npos) << s;
    EXPECT_NE(s.find("line 'up' (2 points), Y range: 100 to 600"), std::string::npos) << s;
}

TEST(AccessibleSummary, SaysKindCountAndRangeOfEverySeries)
{
    using V = std::vector<float>;
    Figure fig(FigureConfig{.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.bar(V{1.0f, 2.0f}, V{5.0f, 7.5f}).label("b");
    ax.histogram(V{0.0f, 1.0f, 1.0f, 2.0f}, 2).label("h");
    ax.box_plot().add_box(3.0f, 2.0f, 1.0f, 4.0f, 0.5f, 6.0f, V{10.0f}).label("x");
    ax.violin().add_violin(4.0f, V{1.0f, 2.0f, 3.0f}).label("v");
    ax.stem(V{1.0f, 2.0f}, V{8.25f, 9.0f}).label("s");
    ax.band(V{1.0f, 2.0f}, V{-1.5f, -2.5f}, V{1.5f, 2.5f}).label("f");
    ax.imshow(V{1.0f, 2.0f, 3.0f, 42.5f}, 2, 2).label("i");
    SummaryOptions all;
    all.max_series_in_summary = 100;
    const std::string s       = accessible_axes_summary(ax, 0, all);
    EXPECT_NE(s.find("bar chart 'b' (2 bars), Value range: 5 to 7.5"), std::string::npos) << s;
    EXPECT_NE(s.find("histogram 'h' (2 bins), X range: 0 to 2, Count range: 1 to 3"),
              std::string::npos)
        << s;
    EXPECT_NE(s.find("box plot 'x' (1 boxes), Y range: 0.5 to 10"), std::string::npos) << s;
    EXPECT_NE(s.find("violin plot 'v' (1 violins), Y range: 1 to 3"), std::string::npos) << s;
    EXPECT_NE(s.find("stem plot 's' (2 points), Y range: 8.25 to 9"), std::string::npos) << s;
    EXPECT_NE(s.find("band 'f' (2 points), Y range: -2.5 to 2.5"), std::string::npos) << s;
    EXPECT_NE(s.find("image 'i' (2 by 2 cells), Value range: 1 to 42.5"), std::string::npos) << s;
}

TEST(AccessibleSummary, TheEndsOfARangeDiffer)
{
    Figure fig(FigureConfig{.width = 800, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    auto& line = ax.line();
    line.append(1798106400.0, 1000000.0);
    line.append(1798106599.0, 1000099.5);
    ax.xlim(1798106400.0, 1798106599.0);
    const std::string s = accessible_figure_summary(fig);
    EXPECT_NE(s.find("X view: 2026-12-24 10:00:00 to 2026-12-24 10:03:19"), std::string::npos) << s;
    EXPECT_NE(s.find("Y range: 1000000 to 1000099.5"), std::string::npos) << s;
}

TEST(AccessibleSummary, AllAxesOnRequest)
{
    Figure fig(FigureConfig{.width = 800, .height = 600});
    for (int i = 1; i <= 7; ++i)
        fig.subplot(7, 1, i);
    EXPECT_NE(accessible_figure_summary(fig).find("2 more axes"), std::string::npos);
    SummaryOptions all;
    all.max_axes_in_summary = 100;
    EXPECT_NE(accessible_figure_summary(fig, all).find("Axes 7"), std::string::npos);
}
