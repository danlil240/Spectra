#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <vector>

using namespace spectra;

#ifdef SPECTRA_USE_IMGUI
    #include "ui/input/region_select.hpp"
    #include "ui/overlay/axis_mapping.hpp"

TEST(AxisMappingScreen, YGrowsUpwards)
{
    const AxisMapping m(Rect{100.0f, 50.0f, 800.0f, 600.0f}, {0.0, 10.0}, {-5.0, 5.0});
    EXPECT_NEAR(m.to_data_x(100.0), 0.0, 1e-9);
    EXPECT_NEAR(m.to_data_y(50.0), 5.0, 1e-9);
    EXPECT_NEAR(m.to_data_x(900.0), 10.0, 1e-9);
    EXPECT_NEAR(m.to_data_y(650.0), -5.0, 1e-9);
    EXPECT_NEAR(m.to_data_x(m.to_screen_x(3.7)), 3.7, 1e-4);
    EXPECT_NEAR(m.to_data_y(m.to_screen_y(3.7)), 3.7, 1e-4);
}

// Points (0, 0), (1, 1) ... (10, 10), and a box dragged over them.
class RegionSelectTest : public ::testing::Test
{
   protected:
    RegionSelectTest()
    {
        axes_.xlim(0.0, 10.0);
        axes_.ylim(0.0, 10.0);
        axes_.set_viewport(Rect{100.0f, 100.0f, 800.0f, 600.0f});
        std::vector<float> v;
        for (int i = 0; i <= 10; ++i)
            v.push_back(static_cast<float>(i));
        axes_.line(v, v);
    }

    // The statistics of a drag from corner (x0, y0) to corner (x1, y1).
    const RegionStatistics& drag(double x0, double y0, double x1, double y1)
    {
        const AxisMapping m(axes_);
        select_.begin(m.to_screen_x(x0), m.to_screen_y(y0), m);
        select_.update_drag(m.to_screen_x(x1), m.to_screen_y(y1), m);
        select_.finish(&axes_);
        return select_.statistics();
    }

    Axes         axes_;
    RegionSelect select_;
};

TEST_F(RegionSelectTest, StatisticsOfThePointsInTheBox)
{
    const RegionStatistics& all = drag(0.0, 0.0, 10.0, 10.0);
    EXPECT_EQ(all.point_count, 11u);
    EXPECT_NEAR(all.y_mean, 5.0, 1e-9);
    EXPECT_NEAR(all.y_std, std::sqrt(11.0), 1e-9);   // sample std of 0 .. 10

    const RegionStatistics& some = drag(1.5, 1.5, 5.5, 5.5);
    EXPECT_EQ(some.point_count, 4u);
    EXPECT_DOUBLE_EQ(some.x_min, 2.0);
    EXPECT_DOUBLE_EQ(some.x_max, 5.0);
    EXPECT_DOUBLE_EQ(some.y_min, 2.0);
    EXPECT_DOUBLE_EQ(some.y_max, 5.0);
}

TEST_F(RegionSelectTest, AnyCornerCanBeTheFirst)
{
    EXPECT_EQ(drag(1.5, 1.5, 5.5, 5.5).point_count, 4u);
    EXPECT_EQ(drag(5.5, 5.5, 1.5, 1.5).point_count, 4u);
    EXPECT_EQ(drag(1.5, 5.5, 5.5, 1.5).point_count, 4u);
    EXPECT_NEAR(select_.data_x_min(), 1.5, 1e-4);
    EXPECT_NEAR(select_.data_y_max(), 5.5, 1e-4);
}

TEST_F(RegionSelectTest, ABoxBetweenThePointsIsEmpty)
{
    const RegionStatistics& st = drag(3.2, 3.2, 3.8, 3.8);
    EXPECT_TRUE(select_.has_selection());
    EXPECT_EQ(st.point_count, 0u);
    EXPECT_EQ(st.y_mean, 0.0);
    EXPECT_EQ(st.y_std, 0.0);
}

TEST_F(RegionSelectTest, OnePointHasNoSpread)
{
    const RegionStatistics& st = drag(4.8, 4.8, 5.2, 5.2);
    EXPECT_EQ(st.point_count, 1u);
    EXPECT_DOUBLE_EQ(st.y_mean, 5.0);
    EXPECT_EQ(st.y_std, 0.0);
}

TEST_F(RegionSelectTest, HiddenSeriesDoNotCount)
{
    axes_.scatter(std::vector<float>{5.0f, 6.0f}, std::vector<float>{5.0f, 6.0f});
    EXPECT_EQ(drag(0.0, 0.0, 10.0, 10.0).point_count, 13u);
    axes_.series_mut()[0]->visible(false);
    EXPECT_EQ(drag(0.0, 0.0, 10.0, 10.0).point_count, 2u);
}

TEST_F(RegionSelectTest, AClickSelectsNothing)
{
    const AxisMapping m(axes_);
    select_.begin(500.0, 400.0, m);
    select_.update_drag(502.0, 401.0, m);
    select_.finish(&axes_);
    EXPECT_FALSE(select_.has_selection());
}

// QA S3-R1 / S5-R3: the ROI stats popup goes below the selection, else above
// it, else over it at the top of the plot, and never leaves its bounds (it
// used to clamp only to y >= 4, under the tab strip, for a box near the top).
TEST(RegionPopupPos, BelowAboveOrOverTheSelectionInsideBounds)
{
    const spectra::Rect bounds{80.0f, 110.0f, 1400.0f, 740.0f};   // y 110..850
    // Room below: centred under the box.
    auto p = spectra::region_popup_pos(400.0f, 200.0f, 600.0f, 400.0f, 300.0f, 120.0f, bounds);
    EXPECT_FLOAT_EQ(p.x, 350.0f);
    EXPECT_FLOAT_EQ(p.y, 408.0f);
    // Box reaching the bottom: above it.
    p = spectra::region_popup_pos(400.0f, 500.0f, 600.0f, 840.0f, 300.0f, 120.0f, bounds);
    EXPECT_FLOAT_EQ(p.y, 500.0f - 8.0f - 120.0f);
    // Box spanning the plot height (near the top too): beside it, inside bounds.
    p = spectra::region_popup_pos(400.0f, 130.0f, 600.0f, 840.0f, 300.0f, 160.0f, bounds);
    EXPECT_FLOAT_EQ(p.x, 608.0f);
    EXPECT_FLOAT_EQ(p.y, 130.0f);
    p = spectra::region_popup_pos(1200.0f, 120.0f, 1450.0f, 840.0f, 300.0f, 160.0f, bounds);
    EXPECT_FLOAT_EQ(p.x, 1200.0f - 8.0f - 300.0f);
    // No room anywhere: over it, inside bounds.
    p = spectra::region_popup_pos(100.0f, 120.0f, 1450.0f, 840.0f, 300.0f, 160.0f, bounds);
    EXPECT_GE(p.y, bounds.y);
    EXPECT_LE(p.y + 160.0f, bounds.y + bounds.h);
    EXPECT_GE(p.x, bounds.x);
    // Near the left / right edges: shifted inside.
    p = spectra::region_popup_pos(90.0f, 200.0f, 120.0f, 300.0f, 500.0f, 120.0f, bounds);
    EXPECT_FLOAT_EQ(p.x, bounds.x);
    p = spectra::region_popup_pos(1440.0f, 200.0f, 1470.0f, 300.0f, 500.0f, 120.0f, bounds);
    EXPECT_FLOAT_EQ(p.x + 500.0f, bounds.x + bounds.w);
}

// QA S3-02: the ROI stats say where the peak and the trough are (min / max
// with their X), per series when there are several, not only the range.
TEST(RegionStatsRows, MinAndMaxWithTheirX)
{
    spectra::Figure fig({.width = 800, .height = 600});
    auto&           ax = fig.subplot(1, 1, 1);
    // temp: peak 5 at x = 3, trough -2 at x = 7.
    std::vector<float> x  = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    std::vector<float> y1 = {0, 1, 2, 5, 1, 0, -1, -2, 0, 1};
    std::vector<float> y2 = {3, 3, 3, 3, 4, 3, 3, 3, 3, 3};   // peak 4 at x = 4
    ax.line(x, y1).label("temp");
    ax.xlim(-1.0f, 10.0f);
    ax.ylim(-3.0f, 6.0f);
    ax.set_viewport({0.0f, 0.0f, 1100.0f, 900.0f});

    const spectra::AxisMapping m(ax);
    spectra::RegionSelect      rs;
    rs.begin(m.to_screen_x(-0.5), m.to_screen_y(5.5), m);
    rs.update_drag(m.to_screen_x(9.5), m.to_screen_y(-2.5), m);
    rs.finish(&ax);
    ASSERT_TRUE(rs.has_selection());
    const auto& st = rs.statistics();
    EXPECT_EQ(st.point_count, 10u);
    EXPECT_DOUBLE_EQ(st.y_max, 5.0);
    EXPECT_DOUBLE_EQ(st.x_at_y_max, 3.0);
    EXPECT_DOUBLE_EQ(st.y_min, -2.0);
    EXPECT_DOUBLE_EQ(st.x_at_y_min, 7.0);

    auto rows = spectra::region_stats_rows(st, -0.5, 9.5, -2.5, 5.5);
    auto has  = [&](const std::string& needle)
    {
        return std::any_of(rows.begin(),
                           rows.end(),
                           [&](const std::string& r)
                           { return r.find(needle) != std::string::npos; });
    };
    EXPECT_TRUE(has("temp: 10 points")) << rows.front();
    EXPECT_TRUE(has("Min: -2 at X = 7"));
    EXPECT_TRUE(has("Max: 5 at X = 3"));
    EXPECT_TRUE(has("X: [0, 9]"));

    // Two series: one min / max row each.
    ax.line(x, y2).label("volt");
    rs.begin(m.to_screen_x(-0.5), m.to_screen_y(5.5), m);
    rs.update_drag(m.to_screen_x(9.5), m.to_screen_y(-2.5), m);
    rs.finish(&ax);
    ASSERT_EQ(rs.statistics().per_series.size(), 2u);
    EXPECT_DOUBLE_EQ(rs.statistics().per_series[1].x_at_y_max, 4.0);
    rows = spectra::region_stats_rows(rs.statistics(), -0.5, 9.5, -2.5, 5.5);
    EXPECT_TRUE(has("Max: 5 at X = 3"));
    EXPECT_TRUE(has("Max: 4 at X = 4"));

    // Nothing inside: the box bounds, labelled as the box.
    rows = spectra::region_stats_rows(spectra::RegionStatistics{}, 1.0, 2.0, 3.0, 4.0);
    EXPECT_TRUE(has("Box X: [1, 2]"));
}

// QA S3-15: the two ends of a range have the same number of decimals.
TEST(RegionStatsRows, MinAndMaxHaveTheSameDecimals)
{
    spectra::RegionStatistics st;
    st.point_count  = 3;
    st.x_min        = 1.0;
    st.x_max        = 2.5;
    st.x_at_y_min   = 1.0;
    st.x_at_y_max   = 2.5;
    st.y_min        = 18.25;
    st.y_max        = 22.483;
    st.y_mean       = 20.0;
    const auto rows = spectra::region_stats_rows(st, 0.0, 3.0, 0.0, 30.0);
    ASSERT_EQ(rows.size(), 4u);
    EXPECT_EQ(rows[2], "Min: 18.250 at X = 1.0   Max: 22.483 at X = 2.5");
    EXPECT_EQ(rows[3], "X: [1.0, 2.5]");

    // The lowest after the highest: their places keep their digits.
    st.x_min      = 300.30;
    st.x_max      = 300.40;
    st.x_at_y_min = 300.36;
    st.x_at_y_max = 300.35;
    EXPECT_EQ(spectra::region_stats_rows(st, 300.0, 301.0, 0.0, 30.0)[2],
              "Min: 18.250 at X = 300.36   Max: 22.483 at X = 300.35");
    // Both at one x (two curves): as in the region.
    st.x_at_y_max = 300.36;
    EXPECT_EQ(spectra::region_stats_rows(st, 300.0, 301.0, 0.0, 30.0)[2],
              "Min: 18.250 at X = 300.36   Max: 22.483 at X = 300.36");
}

// The selector holds weak handles (AxesRef / SeriesRef), never raw pointers
// across frames: a destroyed target axes or a removed series is never
// dereferenced, and the region goes inactive with its axes.
TEST(RegionSelectWeakHandles, TargetAxesDestroyedGoesInactive)
{
    auto axes = std::make_unique<Axes>();
    axes->xlim(0.0f, 10.0f);
    axes->ylim(0.0f, 10.0f);
    axes->set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    axes->line(x, y);

    const AxisMapping     m(*axes);   // copies the limits: safe after the axes dies
    spectra::RegionSelect rs;
    rs.set_target_axes(axes.get());
    rs.begin(m.to_screen_x(0.5), m.to_screen_y(4.5), m);
    rs.update_drag(m.to_screen_x(5.5), m.to_screen_y(-0.5), m);
    rs.finish(axes.get());
    ASSERT_TRUE(rs.has_selection());
    ASSERT_GT(rs.statistics().point_count, 0u);

    axes.reset();   // destroyed without set_target_axes(nullptr)

    // The next update / query does not crash, and the region is inactive.
    rs.update_drag(m.to_screen_x(5.5), m.to_screen_y(-0.5), m);
    EXPECT_FALSE(rs.has_selection());
}

// Every kind of series with samples is counted: chunked lines (what log files
// open as), stems and bars, not only lines and scatter plots.
TEST(RegionSelectSeriesKinds, ChunkedStemAndBarSamplesAreCounted)
{
    Axes axes;
    axes.xlim(0.0f, 10.0f);
    axes.ylim(0.0f, 10.0f);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    const std::vector<float> x = {1.0f, 2.0f, 3.0f, 4.0f, 9.0f};
    const std::vector<float> y = {2.0f, 4.0f, 6.0f, 8.0f, 1.0f};

    ChunkedLineSeries& chunked = axes.chunked_line();
    chunked.set_data(x, y);
    chunked.label("log");
    axes.stem(x, y).label("stem");
    axes.bar(x, y).label("bar");

    const AxisMapping     m(axes);
    spectra::RegionSelect rs;
    rs.begin(m.to_screen_x(1.5), m.to_screen_y(9.0), m);
    rs.update_drag(m.to_screen_x(4.0), m.to_screen_y(0.5), m);   // the edge counts
    rs.finish(&axes);
    const auto& st = rs.statistics();
    EXPECT_EQ(st.point_count, 9u);
    EXPECT_NEAR(st.y_mean, 6.0, 1e-9);
    ASSERT_EQ(st.per_series.size(), 3u);
    for (const auto& ps : st.per_series)
    {
        SCOPED_TRACE(ps.label);
        EXPECT_EQ(ps.count, 3u);
        EXPECT_NEAR(ps.y_std, 2.0, 1e-9);
        EXPECT_DOUBLE_EQ(ps.y_max, 8.0);
        EXPECT_DOUBLE_EQ(ps.x_at_y_max, 4.0);
    }
}

// A drag past the plot ends at its edge: the box, the statistics and what the
// buttons take are the same.
TEST(RegionSelectBox, StopsAtTheEdgeOfThePlot)
{
    Axes axes;
    axes.xlim(26.1, 60.0);
    axes.ylim(20.0, 70.0);
    axes.set_viewport(Rect{100.0f, 50.0f, 800.0f, 600.0f});
    std::vector<float> v;
    for (int i = 0; i <= 100; ++i)
        v.push_back(static_cast<float>(i));
    axes.line(v, v);

    const AxisMapping     m(axes);
    spectra::RegionSelect rs;
    rs.begin(500.0, 300.0, m);
    rs.update_drag(40.0, 900.0, m);
    rs.finish(&axes);
    EXPECT_NEAR(rs.data_x_min(), 26.1, 1e-9);
    EXPECT_NEAR(rs.data_y_min(), 20.0, 1e-9);
    EXPECT_DOUBLE_EQ(rs.statistics().x_min, 27.0);

    rs.begin(500.0, 300.0, m);
    rs.update_drag(2000.0, -10.0, m);
    rs.finish(&axes);
    EXPECT_NEAR(rs.data_x_max(), 60.0, 1e-9);
    EXPECT_NEAR(rs.data_y_max(), 70.0, 1e-9);
    EXPECT_DOUBLE_EQ(rs.statistics().x_max, 60.0);
}

// The statistics are of what is in the box now.
TEST(RegionSelectBox, StatisticsFollowTheData)
{
    Axes axes;
    axes.xlim(0.0, 10.0);
    axes.ylim(0.0, 10.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    const std::vector<float> x{1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    LineSeries&              a = axes.line(x, x);
    axes.line(x, std::vector<float>(5, 6.0f));
    Axes& right = axes.twinx();
    right.ylim(0.0, 1.0);
    right.line(x, std::vector<float>(5, 0.65f));

    const AxisMapping     m(axes);
    spectra::RegionSelect rs;
    rs.begin(m.to_screen_x(0.5), m.to_screen_y(7.0), m);
    rs.update_drag(m.to_screen_x(6.0), m.to_screen_y(0.5), m);
    rs.finish(&axes);
    ASSERT_EQ(rs.statistics().point_count, 15u);

    double now = 10.0;
    rs.refresh(axes, now);
    EXPECT_EQ(rs.statistics().point_count, 15u);
    a.visible(false);
    rs.refresh(axes, now += 1.0);
    EXPECT_EQ(rs.statistics().point_count, 10u);
    a.visible(true);
    a.append(5.5, 5.5);
    rs.refresh(axes, now += 1.0);
    EXPECT_EQ(rs.statistics().point_count, 16u);

    // Live data: not in every frame, but soon.
    a.append(5.6, 5.6);
    rs.refresh(axes, now += 0.01);
    EXPECT_EQ(rs.statistics().point_count, 16u);
    rs.refresh(axes, now += 1.0);
    EXPECT_EQ(rs.statistics().point_count, 17u);

    // The box keeps its place on the left axis: a zoom of both axes changes
    // nothing, one of the right axis alone what of it is inside.
    axes.ylim(0.0, 20.0);
    right.ylim(0.0, 2.0);
    rs.refresh(axes, now += 1.0);
    EXPECT_EQ(rs.statistics().point_count, 17u);
    right.ylim(0.0, 1.0);
    rs.refresh(axes, now += 1.0);
    EXPECT_EQ(rs.statistics().point_count, 12u);

    while (!axes.series().empty())
        axes.remove_series(0);
    rs.refresh(axes, now += 1.0);
    EXPECT_EQ(rs.statistics().point_count, 0u);
}
#endif
