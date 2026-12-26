// Statistics table (S5-27): per-series statistics shared with the Inspector,
// the rows of a figure, their TSV and the panel's refresh.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>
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

// "Title: label=value, ...; Title: ..." of what the Inspector lists.
std::string described(const Series& s)
{
    std::string out;
    for (const StatSection& section : describe_series(s).sections)
    {
        out += (out.empty() ? "" : "; ") + section.title + ":";
        for (const StatValue& v : section.values)
            out += std::string(" ") + v.label + "=" + std::format("{:.6g}", v.value);
    }
    return out;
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

TEST(SeriesStatisticsCompute, PercentilesNeedFourValues)
{
    Axes axes;
    // 0 .. 100 in another order: percentile p is the value p.
    std::vector<float> y(101);
    for (int i = 0; i <= 100; ++i)
        y[i] = static_cast<float>(i * 37 % 101);
    SeriesStatistics st = compute_series_statistics(axes.line(ramp(101), y));
    EXPECT_DOUBLE_EQ(st.p05, 5.0);
    EXPECT_DOUBLE_EQ(st.p25, 25.0);
    EXPECT_DOUBLE_EQ(st.y_median, 50.0);
    EXPECT_DOUBLE_EQ(st.p75, 75.0);
    EXPECT_DOUBLE_EQ(st.p95, 95.0);

    st = compute_series_statistics(axes.line(ramp(3), std::vector<float>{-4, 8, -2}));
    EXPECT_DOUBLE_EQ(st.y_median, -2.0);
    EXPECT_EQ(st.p25, 0.0);
    EXPECT_EQ(st.p75, 0.0);
}

TEST(SeriesStatisticsCompute, FewOrEqualValues)
{
    Axes             axes;
    SeriesStatistics st = compute_series_statistics(axes.line());
    EXPECT_EQ(st.count, 0u);
    EXPECT_EQ(st.y_std, 0.0);

    st = compute_series_statistics(axes.line(ramp(1), std::vector<float>{42}));
    EXPECT_DOUBLE_EQ(st.y_median, 42.0);
    EXPECT_DOUBLE_EQ(st.y_mean, 42.0);
    EXPECT_EQ(st.y_std, 0.0);

    st = compute_series_statistics(axes.line(ramp(2), std::vector<float>{10, 20}));
    EXPECT_DOUBLE_EQ(st.y_median, 15.0);

    st = compute_series_statistics(axes.line(ramp(5), std::vector<float>(5, 5.0f)));
    EXPECT_DOUBLE_EQ(st.p05, 5.0);
    EXPECT_DOUBLE_EQ(st.p95, 5.0);
    EXPECT_EQ(st.y_std, 0.0);
}

// The samples, not the points of the drawing: a stem is drawn from its baseline.
TEST(SeriesStatisticsCompute, StemsCountTheirSamples)
{
    Figure                 fig;
    const auto&            s  = fig.subplot(1, 1, 1).stem(std::vector<float>{0, 1, 2, 3, 4, 5},
                                              std::vector<float>{3, -1, 4, 1, 5, -2});
    const SeriesStatistics st = compute_series_statistics(s);
    EXPECT_EQ(st.count, 6u);
    EXPECT_EQ(st.y_finite, 6u);
    EXPECT_EQ(st.y_nonfinite, 0u);
    EXPECT_NEAR(st.y_mean, 10.0 / 6.0, 1e-12);
    EXPECT_DOUBLE_EQ(st.y_median, 2.0);
    EXPECT_NEAR(st.y_std, 2.80476, 1e-5);
}

TEST(SeriesDescription, NamesTheAxisOfTheValues)
{
    const std::vector<float> xs{0, 1, 2};
    const std::vector<float> ys{10, 20, 30};
    const std::vector<float> zs{5, NaN, 9};
    LineSeries3D             line(xs, ys, zs);
    EXPECT_EQ(describe_series(line).points, 3u);
    EXPECT_EQ(describe_series(line).nonfinite, 1u);
    EXPECT_EQ(described(line),
              "X Axis: Min=0 Max=2 Range=2 Mean=1; Y Axis: Min=10 Max=30 Range=20 Mean=20; "
              "Z Axis: Min=5 Max=9 Range=4 Mean=7 Median=7 Std (sample)=2.82843 RMS=7.28011");

    const std::vector<float> x{0, 1, 2};
    const std::vector<float> y{0, 5};
    const std::vector<float> z{0, 9, 18, 0, 18, 45};
    SurfaceSeries            surface(x, y, z);
    EXPECT_EQ(describe_series(surface).points, 6u);
    EXPECT_EQ(described(surface),
              "X Axis: Min=0 Max=2 Range=2 Mean=1; Y Axis: Min=0 Max=5 Range=5 Mean=2.5; "
              "Z Axis: Min=0 Max=45 Range=45 Mean=15 Median=13.5 Std (sample)=16.7571 RMS=21.4243; "
              "Percentiles: P5=0 P25 (Q1)=2.25 P50 (Med)=13.5 P75 (Q3)=18 P95=38.25 IQR=15.75");

    ImageSeries image(std::vector<float>{1, 2, 3}, 3, 1);
    EXPECT_EQ(described(image),
              "Values: Min=1 Max=3 Range=2 Mean=2 Median=2 Std (sample)=1 RMS=2.16025");
}

TEST(SeriesDescription, ReadsTheValuesOfBoxesViolinsBandsAndHistograms)
{
    const std::vector<float> values{1, 2, 3, 4, 100};
    BoxPlotSeries            box;
    box.add_box(1.0f, values);
    box.add_box(2.5f, 5.0f, 4.0f, 6.0f, 1.0f, 9.0f);   // from statistics: no count
    EXPECT_EQ(describe_series(box).points, 5u);
    EXPECT_EQ(described(box),
              "At x = 1: Values=5 Median=3 Q1=2 Q3=4 Whisker Low=1 Whisker High=4 Outliers=1; "
              "At x = 2.5: Median=5 Q1=4 Q3=6 Whisker Low=1 Whisker High=9 Outliers=0");
    EXPECT_TRUE(describe_series(box).preview.empty());

    ViolinSeries violin;
    violin.add_violin(1.0f, values);
    EXPECT_EQ(describe_series(violin).points, 5u);
    EXPECT_EQ(described(violin),
              "At x = 1: Min=1 Max=100 Range=99 Mean=22 Median=3 Std (sample)=43.6177 "
              "RMS=44.7884; Percentiles: P5=1.2 P25 (Q1)=2 P50 (Med)=3 P75 (Q3)=4 P95=80.8 IQR=2");
    violin.add_violin(2.0f, values);
    EXPECT_EQ(describe_series(violin).points, 10u);
    ASSERT_EQ(describe_series(violin).sections.size(), 2u);
    EXPECT_EQ(describe_series(violin).sections[1].title, "At x = 2");

    BandSeries band(std::vector<float>{0, 1}, std::vector<float>{1, 2}, std::vector<float>{3, 6});
    EXPECT_EQ(describe_series(band).points, 2u);
    EXPECT_EQ(described(band),
              "X Axis: Min=0 Max=1 Range=1 Mean=0.5; Lower Edge: Values=2 Min=1 Max=2 Range=1 "
              "Mean=1.5 Median=1.5 Std (sample)=0.707107 RMS=1.58114; Upper Edge: Values=2 Min=3 "
              "Max=6 Range=3 Mean=4.5 Median=4.5 Std (sample)=2.12132 RMS=4.74342");
    EXPECT_EQ(describe_series(band).preview, (std::vector<float>{2, 4}));

    HistogramSeries hist(std::vector<float>{1, 1, 2, 4}, 3);
    EXPECT_EQ(describe_series(hist).points, 4u);
    EXPECT_EQ(described(hist),
              "Values: Min=1 Max=4 Range=3 Mean=2 Median=1.5 Std (sample)=1.41421 RMS=2.34521; "
              "Percentiles: P5=1 P25 (Q1)=1 P50 (Med)=1.5 P75 (Q3)=2.5 P95=3.7 IQR=1.5; "
              "Counts: Min=1 Max=2 Range=1 Mean=1.33333");
    EXPECT_EQ(describe_series(hist).preview, (std::vector<float>{2, 1, 1}));   // the bars
    EXPECT_EQ(compute_series_statistics(hist).y_finite, 4u);
}

TEST(SeriesDescription, ThePreviewOfManyValuesKeepsASpike)
{
    Axes               axes;
    std::vector<float> y = ramp(200);
    EXPECT_EQ(describe_series(axes.line(ramp(200), y)).preview, y);

    y                  = ramp(10'000);
    y[4'321]           = 1e6f;
    y[7'000]           = NaN;
    const auto preview = describe_series(axes.line(ramp(10'000), y)).preview;
    EXPECT_EQ(preview.size(), 200u);
    EXPECT_EQ(preview.front(), 0.0f);
    EXPECT_EQ(preview.back(), 9'999.0f);
    EXPECT_EQ(std::count(preview.begin(), preview.end(), 1e6f), 1);
}

TEST(SeriesStatisticsTable, OneRowPerColumnOfValues)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.band(std::vector<float>{0, 1}, std::vector<float>{1, 2}, std::vector<float>{3, 6})
        .label("band");
    ax.violin().add_violin(1.0f, ramp(5)).label("v");
    ax.box_plot().add_box(1.0f, ramp(5)).label("b");
    const auto rows = statistics_rows(fig, {}, false);
    ASSERT_EQ(rows.size(), 4u);
    EXPECT_EQ(rows[0].name, "band (lower edge)");
    EXPECT_EQ(rows[1].name, "band (upper edge)");
    EXPECT_DOUBLE_EQ(rows[1].stats.y_mean, 4.5);
    EXPECT_DOUBLE_EQ(rows[1].stats.xmax, 1.0);
    EXPECT_EQ(rows[2].name, "v (at x = 1)");
    EXPECT_EQ(rows[2].stats.y_finite, 5u);
    EXPECT_EQ(rows[3].name, "b (at x = 1)");
    EXPECT_EQ(rows[3].stats.y_finite, 5u);
    EXPECT_DOUBLE_EQ(rows[3].stats.y_median, 2.0);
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
              "sig\tleft\t4\t1\t4\t2.5\t2.5\t1.2909944487358056\t2.73861278752583\t1.15\t3.85\t0"
              "\t3\t0\n"
              "empty\tleft\t0\t\t\t\t\t\t\t\t\t0\t1\t2\n");
}

// As many digits as tell the values of a series apart.
TEST(StatisticsText, HasTheDigitsThatTheRangeNeeds)
{
    const auto text = [](double v, double lo, double hi)
    { return statistics_text(nullptr, 'y', v, {lo, hi}); };
    EXPECT_EQ(text(2700754, 2700754, 23400000), "2700754");
    EXPECT_EQ(text(12345678.9, 2700754, 23400000), "12345679");
    EXPECT_EQ(text(47.3977419, 47.3977419, 47.3978418), "47.3977419");
    EXPECT_EQ(text(1735776000.25, 1735776000.0, 1735776010.0), "1735776000.25");
    EXPECT_EQ(text(1.0 / 3.0, 0.0, 1.0), "0.333333");
    EXPECT_EQ(text(5.0, 5.0, 5.0), "5");
    EXPECT_EQ(text(-0.00001234567, -1.0, 1.0), "-1.23457e-05");
    EXPECT_EQ(text(1.5e300, 0.0, 1.5e300), "1.5e+300");

    // The text to copy reads back as the value, without the noise of a sum.
    EXPECT_EQ(exact_text(nullptr, 'y', 47.0 + 0.3977419), "47.3977419");
    EXPECT_EQ(exact_text(nullptr, 'y', 1735776000.123456), "1735776000.123456");
    EXPECT_EQ(exact_text(nullptr, 'y', 1.0 / 3.0), "0.3333333333333333");
}

TEST(StatisticsText, ShowsDatesOnADateAxis)
{
    constexpr double DAY = 86400.0;
    constexpr double T   = 1735776000.0;   // 2025-01-02 00:00:00
    Figure           fig;
    Axes&            ax = fig.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    const XRange days{T, T + 60 * DAY};
    EXPECT_EQ(statistics_text(&ax, 'x', T, days), "2025-01-02");
    EXPECT_EQ(statistics_text(&ax, 'x', T + 0.5 * DAY, days), "2025-01-02 12:00:00");   // a mean
    EXPECT_EQ(statistics_text(&ax, 'x', T, {T, T + 2.0}), "2025-01-02 00:00:00.000");
    EXPECT_EQ(statistics_text(&ax, 'y', T, days), "1735776000");
    EXPECT_EQ(exact_text(&ax, 'x', T), "2025-01-02 00:00:00");
    EXPECT_EQ(exact_text(&ax, 'x', T + 0.25), "2025-01-02 00:00:00.250000");
    const StatSection section{"X Axis", 'x', days, {}};
    const auto        range = [&](double seconds)
    { return stat_value_text(&ax, section, {"Range", seconds, StatValue::Kind::Difference}); };
    EXPECT_EQ(range(60 * DAY), "60 days");
    EXPECT_EQ(range(9000.0), "2.5 h");
    EXPECT_EQ(range(90.0), "90 s");
    // A time of day has no date; a time on a plain axis is a number.
    EXPECT_EQ(statistics_text(&ax, 'x', 0.5 * DAY, {0.0, DAY}), "12:00:00");
    EXPECT_EQ(statistics_text(nullptr, 'x', T, days), "1735776000");

    auto& s = ax.line(std::vector<double>{T, T + DAY}, std::vector<double>{2700754, 9e6});
    s.label("volume");
    const std::string tsv = statistics_tsv(statistics_rows(fig, {}, false));
    EXPECT_NE(tsv.find("volume\tleft\t2\t2700754\t9000000\t"), std::string::npos) << tsv;
    EXPECT_NE(tsv.find("\t2025-01-02 00:00:00\t2025-01-03 00:00:00\t0\n"), std::string::npos)
        << tsv;
}

TEST(AxesExtent, CoversWhatEveryKindOfSeriesShows)
{
    Figure     fig;
    Axes&      ax     = fig.subplot(1, 1, 1);
    const auto extent = [&ax]
    {
        const AxesExtent e = compute_axes_extent(ax);
        ax.clear_series();
        return std::vector<double>{static_cast<double>(e.points), e.x.lo, e.x.hi, e.y.lo, e.y.hi};
    };
    ax.histogram(std::vector<float>{1, 1, 2, 4}, 3);
    EXPECT_EQ(extent(), (std::vector<double>{4, 1, 4, 1, 2}));
    ax.band(std::vector<float>{0, 1}, std::vector<float>{1, 2}, std::vector<float>{3, 6});
    EXPECT_EQ(extent(), (std::vector<double>{2, 0, 1, 1, 6}));
    ax.box_plot().box_width(1.0f).add_box(1.0f, std::vector<float>{1, 2, 3, 4, 100});
    EXPECT_EQ(extent(), (std::vector<double>{5, 0.5, 1.5, 1, 100}));
}

TEST(SeriesDescriptionStates, SaysHowOftenAndHowLong)
{
    Figure       fig;
    Axes&        ax = fig.subplot(1, 1, 1);
    StateSeries& s  = ax.states(std::vector<double>{10, 11, 14, 15, 20},
                               std::vector<std::string>{"OK", "FAULT", "", "OK", "OK"});
    const auto   d  = describe_series(s);
    EXPECT_EQ(d.points, 5u);
    EXPECT_EQ(d.nonfinite, 1u);
    ASSERT_EQ(d.sections.size(), 2u);
    EXPECT_EQ(d.sections[0].title, "OK");
    ASSERT_EQ(d.sections[0].values.size(), 2u);
    EXPECT_EQ(d.sections[0].values[0].value, 2.0) << "bands";
    EXPECT_EQ(d.sections[0].values[1].value, 6.0) << "seconds in all";
    EXPECT_EQ(d.sections[1].title, "FAULT");
    EXPECT_EQ(d.sections[1].values[1].value, 3.0);
    EXPECT_TRUE(statistics_rows(fig, {}, false).empty()) << "words have no mean";
    // It has an x and no y.
    const AxesExtent e = compute_axes_extent(ax);
    EXPECT_EQ(e.points, 5u);
    EXPECT_EQ(e.x.lo, 10.0);
    EXPECT_EQ(e.x.hi, 20.0);
    EXPECT_GT(e.y.lo, e.y.hi);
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

// Millions of samples are not read for every frame of a pan.
TEST(StatisticsPanelRefresh, WaitsForTheViewToRestWhenThereAreManySamples)
{
    using namespace std::chrono_literals;
    constexpr size_t N = 400'000;
    Figure           fig({.width = 400, .height = 300});
    auto&            ax = fig.subplot(1, 1, 1);
    const auto       x  = ramp(N);
    auto&            s  = ax.line(x, x);
    ax.xlim(0.0, static_cast<double>(N));

    ui::StatisticsPanel panel;
    auto                now = ui::StatisticsPanel::Clock::time_point{} + 1h;
    const auto          pan = [&](double by)
    {
        const AxisLimits lim = ax.x_limits();
        ax.xlim(lim.min + by, lim.max + by);
    };
    EXPECT_TRUE(panel.refresh(&fig, {}, now));
    EXPECT_FALSE(panel.waiting());
    for (int frame = 0; frame < 20; ++frame)
    {
        pan(1.0);
        now += 16ms;
        EXPECT_FALSE(panel.refresh(&fig, {}, now)) << frame;
        EXPECT_TRUE(panel.waiting());   // asks for frames until it is done
    }
    EXPECT_FALSE(panel.refresh(&fig, {}, now + 50ms));
    now += 100ms;
    EXPECT_TRUE(panel.refresh(&fig, {}, now));
    EXPECT_FALSE(panel.waiting());
    EXPECT_DOUBLE_EQ(panel.rows()[0].stats.ymin, 20.0);

    // A stream: twice a second, also while the view follows it.
    int computed = 0;
    for (int frame = 0; frame < 125; ++frame)
    {
        s.append(static_cast<float>(N + static_cast<size_t>(frame)), 0.0f);
        pan(1.0);
        now += 16ms;
        computed += panel.refresh(&fig, {}, now) ? 1 : 0;
    }
    EXPECT_GE(computed, 3);
    EXPECT_LE(computed, 5);

    // What was asked for is shown at once.
    panel.set_visible_range(false);
    EXPECT_TRUE(panel.refresh(&fig, {}, now));

    // Few samples in the view of a long series cost nothing.
    panel.set_visible_range(true);
    ax.xlim(10.0, 20.0);
    EXPECT_TRUE(panel.refresh(&fig, {}, now));
    pan(1.0);
    EXPECT_TRUE(panel.refresh(&fig, {}, now));
}
#endif
