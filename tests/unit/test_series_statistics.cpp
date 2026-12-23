// Statistics table (S5-27): per-series statistics shared with the Inspector,
// the rows of a figure, their TSV and the panel's refresh.

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "ui/data/series_statistics.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "ui/overlay/statistics_panel.hpp"
#endif

using namespace spectra;

namespace
{

constexpr float NaN = std::numeric_limits<float>::quiet_NaN();

std::vector<float> ramp(size_t n)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i);
    return v;
}

}   // namespace

TEST(SeriesStatisticsCompute, SkipsNaNAndAppliesTheOffset)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    auto& s = ax.line(std::vector<float>{0, 1, 2, 3, 4, 5}, std::vector<float>{1, 2, NaN, 3, 4, 5});
    s.y_offset(10.0);

    const SeriesStatistics st = compute_series_statistics(s);
    EXPECT_EQ(st.count, 6u);
    EXPECT_EQ(st.y_finite, 5u);
    EXPECT_EQ(st.y_nonfinite, 1u);
    EXPECT_DOUBLE_EQ(st.ymin, 11.0);
    EXPECT_DOUBLE_EQ(st.ymax, 15.0);
    EXPECT_DOUBLE_EQ(st.y_mean, 13.0);
    EXPECT_DOUBLE_EQ(st.y_median, 13.0);
    EXPECT_NEAR(st.y_std, std::sqrt(2.5), 1e-12);   // sample std of 11, 12, 13, 14, 15
    EXPECT_NEAR(st.y_rms, std::sqrt((121.0 + 144 + 169 + 196 + 225) / 5.0), 1e-12);
    EXPECT_DOUBLE_EQ(st.p05, 11.2);
    EXPECT_DOUBLE_EQ(st.p95, 14.8);
    EXPECT_DOUBLE_EQ(st.xmin, 0.0);
    EXPECT_DOUBLE_EQ(st.xmax, 5.0);
}

TEST(SeriesStatisticsCompute, ALongStreamKeepsItsTimes)
{
    LineSeries s;
    s.append(1.7e9, 0.1);
    for (int i = 0; i < 10; ++i)
        s.append(1.7e9 + 86400.0 + i * 1e-3, 0.1);
    const SeriesStatistics st = compute_series_statistics(s);
    EXPECT_NEAR(st.xmax, 1.7e9 + 86400.009, 1e-6);
    EXPECT_EQ(st.ymax, 0.1);
    EXPECT_EQ(compute_series_statistics(s, XRange{1.7e9 + 86400.0045, 1.8e9}).count, 5u);
}

TEST(SeriesStatisticsCompute, AnXRangeKeepsOnlyTheSamplesInside)
{
    Figure     fig({.width = 400, .height = 300});
    auto&      ax = fig.subplot(1, 1, 1);
    const auto x  = ramp(100);
    auto&      s  = ax.line(x, x);   // y == x

    const SeriesStatistics st = compute_series_statistics(s, XRange{10.0, 19.5});
    EXPECT_EQ(st.count, 10u);   // x = 10 .. 19
    EXPECT_EQ(st.y_finite, 10u);
    EXPECT_DOUBLE_EQ(st.ymin, 10.0);
    EXPECT_DOUBLE_EQ(st.ymax, 19.0);
    EXPECT_DOUBLE_EQ(st.y_mean, 14.5);
    EXPECT_DOUBLE_EQ(st.xmin, 10.0);
    EXPECT_DOUBLE_EQ(st.xmax, 19.0);
}

TEST(SeriesStatisticsTable, OneRowPerVisibleSeriesWithTheRightAxisAndTheView)
{
    Figure     fig({.width = 400, .height = 300});
    auto&      ax = fig.subplot(1, 1, 1);
    const auto x  = ramp(100);
    auto&      a  = ax.line(x, x);
    a.label("alt");
    auto& hidden = ax.line(x, x);
    hidden.label("hidden");
    hidden.visible(false);
    auto&              twin = ax.twinx();
    std::vector<float> y2(100, 3.0f);
    auto&              b = twin.line(x, y2);
    (void)b;   // unlabeled: "Series 1" of the twin

    auto rows = statistics_rows(fig, {}, false);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].name, "alt");
    EXPECT_FALSE(rows[0].right_axis);
    EXPECT_EQ(rows[0].stats.y_finite, 100u);
    EXPECT_EQ(rows[1].name, "Series 1");
    EXPECT_TRUE(rows[1].right_axis);
    EXPECT_DOUBLE_EQ(rows[1].stats.y_mean, 3.0);

    // Visible range: the x limits of the plot (the twin shares them).
    ax.xlim(50.0, 59.0);
    rows = statistics_rows(fig, {}, true);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].stats.y_finite, 10u);
    EXPECT_DOUBLE_EQ(rows[0].stats.y_mean, 54.5);
    EXPECT_EQ(rows[1].stats.y_finite, 10u);

    // Only the selection.
    const Series* only[] = {&a};
    rows                 = statistics_rows(fig, only, false);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].series, &a);
}

TEST(SeriesStatisticsTable, TsvHasAHeaderAndOneLinePerRow)
{
    Figure fig({.width = 400, .height = 300});
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  s  = ax.line(std::vector<float>{0, 1, 2, 3}, std::vector<float>{1, 2, 3, 4});
    s.label("sig");
    ax.line(std::vector<float>{0, 1}, std::vector<float>{NaN, NaN}).label("empty");

    const std::string tsv = statistics_tsv(statistics_rows(fig, {}, false));
    EXPECT_EQ(tsv,
              "series\taxis\tn\tmin\tmax\tmean\tmedian\tstd\trms\tp5\tp95\tx from\tx to\tNaN\n"
              "sig\tleft\t4\t1\t4\t2.5\t2.5\t1.29099\t2.73861\t1.15\t3.85\t0\t3\t0\n"
              "empty\tleft\t0\t\t\t\t\t\t\t\t\t0\t1\t2\n");
}

// The Inspector asks on every frame; the samples are read only after a change.
TEST(AxesExtent, IsComputedAgainOnlyWhenTheDataChanged)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    AxesExtentCache    cache;
    std::vector<float> y = ramp(10);
    y[3]                 = NaN;
    auto& s              = ax.line(ramp(10), y);
    EXPECT_EQ(cache.get(ax).points, 10u);
    EXPECT_DOUBLE_EQ(cache.get(ax).x.hi, 9.0);
    EXPECT_DOUBLE_EQ(cache.get(ax).y.lo, 0.0);
    s.visible(false);   // hidden series count too
    cache.get(ax);
    EXPECT_LE(cache.computed(), 2u);

    auto expect_new = [&, last = cache.computed()](double x_hi, double y_hi) mutable
    {
        const AxesExtent e = cache.get(ax);
        EXPECT_DOUBLE_EQ(e.x.hi, x_hi);
        EXPECT_DOUBLE_EQ(e.y.hi, y_hi);
        EXPECT_EQ(cache.computed(), last + 1);
        cache.get(ax);
        EXPECT_EQ(cache.computed(), ++last);
    };
    s.append(10.0f, 50.0f);
    expect_new(10.0, 50.0);
    s.x_offset(100.0);
    expect_new(110.0, 50.0);
    ax.line(ramp(200), ramp(200));
    expect_new(199.0, 199.0);
    ax.remove_series(1);
    expect_new(110.0, 50.0);

    Figure      other;
    const auto& empty = other.subplot(1, 1, 1);
    EXPECT_EQ(cache.get(empty).points, 0u);
    EXPECT_GT(cache.get(empty).x.lo, cache.get(empty).x.hi);
}

#ifdef SPECTRA_USE_IMGUI
TEST(StatisticsPanelRefresh, RecomputesWhenDataViewOrSelectionChange)
{
    Figure     fig({.width = 400, .height = 300});
    auto&      ax = fig.subplot(1, 1, 1);
    const auto x  = ramp(100);
    auto&      s  = ax.line(x, x);

    ui::StatisticsPanel panel;
    EXPECT_TRUE(panel.refresh(&fig, {}));
    EXPECT_FALSE(panel.refresh(&fig, {}));   // nothing changed
    ASSERT_EQ(panel.rows().size(), 1u);

    ax.xlim(0.0, 9.0);   // the view
    EXPECT_TRUE(panel.refresh(&fig, {}));
    EXPECT_EQ(panel.rows()[0].stats.y_finite, 10u);

    std::vector<float> y(100, 1.0f);   // the data
    s.set_y(y);
    EXPECT_TRUE(panel.refresh(&fig, {}));
    EXPECT_DOUBLE_EQ(panel.rows()[0].stats.y_mean, 1.0);

    panel.set_visible_range(false);   // all data
    EXPECT_TRUE(panel.refresh(&fig, {}));
    EXPECT_EQ(panel.rows()[0].stats.y_finite, 100u);

    auto&         other  = ax.line(x, x);   // a new series, then a selection
    const Series* only[] = {&other};
    EXPECT_TRUE(panel.refresh(&fig, {}));
    EXPECT_EQ(panel.rows().size(), 2u);
    EXPECT_TRUE(panel.refresh(&fig, only));
    ASSERT_EQ(panel.rows().size(), 1u);
    EXPECT_EQ(panel.rows()[0].series, &other);

    EXPECT_NE(panel.tsv().find("Series 2\tleft\t100"), std::string::npos) << panel.tsv();
}
#endif
