// Unit tests for the Spectrum and Trajectory subplot kinds of spectra-px4: the
// pure data step (px4_plot_kinds.hpp) and the kind <-> text helpers.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_plot_groups.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

using namespace spectra::px4;

namespace
{

constexpr double kPi = 3.14159265358979323846;

}   // namespace

TEST(Px4PlotKindsTest, SpectrumOfASineSampledAtOneKilohertzPeaksAtItsFrequency)
{
    constexpr size_t    n  = 4096;
    constexpr double    hz = 50.0;
    std::vector<double> t(n);
    std::vector<float>  v(n);
    for (size_t i = 0; i < n; ++i)
    {
        t[i] = static_cast<double>(i) * 1e-3;
        v[i] = static_cast<float>(std::sin(2.0 * kPi * hz * t[i]));
    }

    const SpectrumSeries sp = spectrum_series(t, v);
    ASSERT_TRUE(sp.ok()) << sp.error;
    ASSERT_EQ(sp.frequency_hz.size(), sp.db.size());
    ASSERT_GT(sp.db.size(), 2u);

    const size_t peak =
        static_cast<size_t>(std::max_element(sp.db.begin(), sp.db.end()) - sp.db.begin());
    const double bin_hz = sp.frequency_hz[1] - sp.frequency_hz[0];
    EXPECT_LE(std::abs(sp.frequency_hz[peak] - hz), bin_hz);
    EXPECT_LE(sp.frequency_hz.back(), 500.0 + 1e-9);   // Nyquist

    // In dB: the tone stands well above the floor of the other bins, and nothing is NaN.
    EXPECT_GT(sp.db[peak], -100.0f);
    EXPECT_GT(sp.db[peak] - sp.db.back(), 20.0f);
    for (float d : sp.db)
        EXPECT_TRUE(std::isfinite(d));
}

TEST(Px4PlotKindsTest, SpectrogramShowsWhenAToneChanges)
{
    // 20 Hz for ten seconds, then 80 Hz, at 250 Hz.
    std::vector<double> t(5000);
    std::vector<float>  v(5000);
    for (size_t i = 0; i < t.size(); ++i)
    {
        t[i]            = 100.0 + static_cast<double>(i) * 0.004;
        const double hz = i < 2500 ? 20.0 : 80.0;
        v[i]            = static_cast<float>(std::sin(2.0 * kPi * hz * t[i]));
    }
    const SpectrogramImage img = spectrogram_image(t, v);
    ASSERT_TRUE(img.ok()) << img.error;
    ASSERT_EQ(img.db.size(), img.cols * img.rows);
    EXPECT_GT(img.cols, 30u);
    EXPECT_GT(img.rows, 30u);
    EXPECT_NEAR(img.t0, 100.0, 0.3);
    EXPECT_NEAR(img.t1, 120.0, 0.6);
    EXPECT_NEAR(img.f1, 125.0, 2.0);
    EXPECT_LT(img.db_min, img.db_max);
    EXPECT_LE(img.db_max - img.db_min, kSpectrogramRangeDb);

    const auto peak_hz = [&](double time)
    {
        const size_t c    = static_cast<size_t>((time - img.t0) / (img.t1 - img.t0)
                                             * static_cast<double>(img.cols));
        size_t       best = 0;
        for (size_t r = 1; r < img.rows; ++r)
            if (img.db[r * img.cols + c] > img.db[best * img.cols + c])
                best = r;
        // Row 0 is the highest frequency.
        return img.f1
               - (static_cast<double>(best) + 0.5) * (img.f1 - img.f0)
                     / static_cast<double>(img.rows);
    };
    EXPECT_NEAR(peak_hz(105.0), 20.0, 2.5);
    EXPECT_NEAR(peak_hz(115.0), 80.0, 2.5);
}

TEST(Px4PlotKindsTest, ADropoutIsAHoleInTheSpectrogram)
{
    std::vector<double> t;
    std::vector<float>  v;
    for (size_t i = 0; i < 4000; ++i)
    {
        t.push_back(static_cast<double>(i) * 0.01 + (i < 2000 ? 0.0 : 30.0));
        v.push_back(static_cast<float>(std::sin(static_cast<double>(i))));
    }
    const SpectrogramImage img = spectrogram_image(t, v);
    ASSERT_TRUE(img.ok()) << img.error;
    const auto column = [&](double time)
    {
        return static_cast<size_t>((time - img.t0) / (img.t1 - img.t0)
                                   * static_cast<double>(img.cols));
    };
    EXPECT_TRUE(std::isfinite(img.db[column(10.0)]));
    EXPECT_TRUE(std::isnan(img.db[column(35.0)]));   // the log stops from 20 s to 50 s
    EXPECT_TRUE(std::isfinite(img.db[column(60.0)]));
    EXPECT_TRUE(std::isfinite(img.db_min));
}

TEST(Px4PlotKindsTest, SpectrogramSizeStaysBounded)
{
    EXPECT_EQ(spectrogram_nperseg(0), 0u);
    EXPECT_EQ(spectrogram_nperseg(63), 0u);
    EXPECT_EQ(spectrogram_nperseg(64), 16u);
    EXPECT_EQ(spectrogram_nperseg(75'000), 512u);
    EXPECT_EQ(spectrogram_nperseg(100'000'000), 4096u);

    // A gap of days must not make an image with millions of columns.
    std::vector<double> t;
    std::vector<float>  v;
    for (size_t i = 0; i < 2000; ++i)
    {
        t.push_back(static_cast<double>(i) * 0.01 + (i < 1000 ? 0.0 : 1e6));
        v.push_back(static_cast<float>(i % 7));
    }
    const SpectrogramImage img = spectrogram_image(t, v);
    ASSERT_TRUE(img.ok()) << img.error;
    EXPECT_LE(img.cols, kSpectrogramMaxColumns);
}

// Bursts of 0.1 s in 2000 s: with short segments there are eight for every
// column of the image, and each burst must be in one.
TEST(Px4PlotKindsTest, SpectrogramWithMoreSegmentsThanColumnsShowsEveryBurst)
{
    std::vector<double> t(2'000'000);
    std::vector<float>  v(t.size());
    for (size_t i = 0; i < t.size(); ++i)
    {
        t[i] = static_cast<double>(i) * 1e-3;
        v[i] = (i % 7 < 3 ? 0.01f : -0.01f);
        if (i % 20'000 < 100)
            v[i] += static_cast<float>(std::sin(2.0 * kPi * 200.0 * t[i]));
    }
    spectra::SpectrumOptions options;
    options.nperseg            = 128;
    const SpectrogramImage img = spectrogram_image(t, v, options);
    ASSERT_TRUE(img.ok()) << img.error;
    EXPECT_EQ(img.cols, kSpectrogramMaxColumns);
    EXPECT_GT(img.segments, 31'000u);
    const auto row =
        static_cast<size_t>((img.f1 - 200.0) / (img.f1 - img.f0) * static_cast<double>(img.rows));
    int seen = 0;
    for (size_t burst = 0; burst < 100; ++burst)
    {
        const double at = (static_cast<double>(burst) * 20.0 + 0.05 - img.t0) / (img.t1 - img.t0)
                          * static_cast<double>(img.cols);
        bool loud = false;
        for (double c = std::max(0.0, at - 1.0); c <= at + 1.0; ++c)
            loud = loud || img.db[row * img.cols + static_cast<size_t>(c)] > -40.0f;
        seen += loud ? 1 : 0;
    }
    EXPECT_EQ(seen, 100);
}

TEST(Px4PlotKindsTest, SpectrogramOfAConstantOrShortSeries)
{
    std::vector<double> t(1000);
    std::vector<float>  v(1000, 3.0f);
    for (size_t i = 0; i < t.size(); ++i)
        t[i] = static_cast<double>(i) * 0.01;
    const SpectrogramImage flat = spectrogram_image(t, v);
    ASSERT_TRUE(flat.ok()) << flat.error;
    EXPECT_LT(flat.db_min, flat.db_max);

    const SpectrogramImage none = spectrogram_image(std::span<const double>(t).first(10),
                                                    std::span<const float>(v).first(10));
    EXPECT_FALSE(none.ok());
    EXPECT_FALSE(none.error.empty());
    EXPECT_TRUE(none.db.empty());
}

TEST(Px4PlotKindsTest, SpectrumOfATooShortSeriesIsAnErrorWithNoData)
{
    std::vector<double> t(10);
    std::vector<float>  v(10, 1.0f);
    for (size_t i = 0; i < t.size(); ++i)
        t[i] = static_cast<double>(i) * 1e-3;

    const SpectrumSeries sp = spectrum_series(t, v);
    EXPECT_FALSE(sp.ok());
    EXPECT_FALSE(sp.error.empty());
    EXPECT_TRUE(sp.db.empty());
    EXPECT_TRUE(sp.frequency_hz.empty());
}

TEST(Px4PlotKindsTest, SpectrumOfAnEmptySeriesIsAnError)
{
    const SpectrumSeries sp = spectrum_series({}, {});
    EXPECT_FALSE(sp.ok());
    EXPECT_FALSE(sp.error.empty());
}

TEST(Px4PlotKindsTest, TrajectoryPairsYOntoTheTimesOfX)
{
    // X is sampled at 1 s, Y at half-second offsets; y(t) = 2 t.
    std::vector<double> tx;
    std::vector<double> x;
    for (int i = 0; i <= 9; ++i)
    {
        tx.push_back(static_cast<double>(i));
        x.push_back(static_cast<float>(10 * i));
    }
    std::vector<double> ty;
    std::vector<double> y;
    for (int i = 0; i <= 8; ++i)
    {
        const double t = 0.5 + static_cast<double>(i);
        ty.push_back(t);
        y.push_back(static_cast<float>(2.0 * t));
    }

    const TrajectorySeries tr = trajectory_series(tx, x, ty, y);
    // Only the times inside Y's range [0.5, 8.5] have a partner: t = 1 .. 8.
    ASSERT_EQ(tr.x.size(), 8u);
    ASSERT_EQ(tr.y.size(), 8u);
    for (size_t k = 0; k < tr.x.size(); ++k)
    {
        const double t = static_cast<double>(k + 1);
        EXPECT_DOUBLE_EQ(tr.x[k], 10.0 * t);
        EXPECT_NEAR(tr.y[k], 2.0 * t, 1e-5);
    }
}

TEST(Px4PlotKindsTest, TrajectoryOfNonOverlappingRangesIsEmpty)
{
    const std::vector<double> tx{0.0, 1.0, 2.0};
    const std::vector<double> x{1.0f, 2.0f, 3.0f};
    const std::vector<double> ty{10.0, 11.0, 12.0};
    const std::vector<double> y{1.0f, 2.0f, 3.0f};
    const TrajectorySeries    tr = trajectory_series(tx, x, ty, y);
    EXPECT_TRUE(tr.x.empty());
    EXPECT_TRUE(tr.y.empty());
}

TEST(Px4PlotKindsTest, TrajectoryWithAnEmptyInputIsEmpty)
{
    const std::vector<double> t{0.0, 1.0};
    const std::vector<double> v{1.0f, 2.0f};
    const std::vector<double> none_t;
    const std::vector<double> none_v;
    EXPECT_TRUE(trajectory_series(none_t, none_v, t, v).x.empty());
    EXPECT_TRUE(trajectory_series(t, v, none_t, none_v).x.empty());
    EXPECT_TRUE(trajectory_series(none_t, none_v, none_t, none_v).x.empty());
}

TEST(Px4PlotKindsTest, KindNamesRoundTripAndUnknownTextIsTime)
{
    for (SubplotKind k : {SubplotKind::Time,
                          SubplotKind::Spectrum,
                          SubplotKind::Trajectory,
                          SubplotKind::Spectrogram})
        EXPECT_EQ(subplot_kind_from_name(subplot_kind_name(k)), k);
    EXPECT_STREQ(subplot_kind_name(SubplotKind::Spectrum), "spectrum");
    EXPECT_STREQ(subplot_kind_name(SubplotKind::Trajectory), "trajectory");
    EXPECT_EQ(subplot_kind_from_name(""), SubplotKind::Time);
    EXPECT_EQ(subplot_kind_from_name("waterfall"), SubplotKind::Time);
    EXPECT_EQ(subplot_kind_from_name("Spectrum"), SubplotKind::Time);   // exact match only
}

TEST(Px4PlotKindsTest, KeepCompletePairsDropsAnOrphanedPartnerAndAnOddLeftover)
{
    std::vector<std::string> items{"x1", "x2", "y2", "x3"};
    std::vector<size_t>      orig{0, 2, 3, 4};   // field 1 (the Y of track 1) was dropped
    keep_complete_pairs(items, orig);
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0], "x2");
    EXPECT_EQ(items[1], "y2");
    EXPECT_EQ(orig, (std::vector<size_t>{2, 3}));
}

TEST(Px4PlotKinds, EqualScaleLimitsWidenTheAxisWithRoom)
{
    // A 10 x 10 m box in a 400 x 200 px plot: Y fills, X shows 20 m around the centre.
    const auto [x, y] = equal_scale_limits({0.0, 10.0}, {-5.0, 5.0}, 400.0f, 200.0f);
    EXPECT_DOUBLE_EQ(x.min, -5.0);
    EXPECT_DOUBLE_EQ(x.max, 15.0);
    EXPECT_DOUBLE_EQ(y.min, -5.0);
    EXPECT_DOUBLE_EQ(y.max, 5.0);
    EXPECT_DOUBLE_EQ((x.max - x.min) / 400.0, (y.max - y.min) / 200.0);
}

TEST(Px4PlotKinds, ATrackStaysToScaleUntilTheUserZooms)
{
    SubplotGroup              g;
    const spectra::AxisLimits bx{0.0, 10.0};
    const spectra::AxisLimits by{-5.0, 5.0};
    EXPECT_FALSE(next_track_limits(g, bx, by, 0.0f, 0.0f));   // no layout yet
    const auto wide = next_track_limits(g, bx, by, 400.0f, 200.0f);
    ASSERT_TRUE(wide);
    EXPECT_DOUBLE_EQ(wide->first.max - wide->first.min, 20.0);
    EXPECT_DOUBLE_EQ(wide->second.max - wide->second.min, 10.0);
    EXPECT_FALSE(next_track_limits(g, wide->first, wide->second, 400.0f, 200.0f));

    // Another window size: from the box of the track, not from the widened one.
    const auto tall = next_track_limits(g, wide->first, wide->second, 200.0f, 400.0f);
    ASSERT_TRUE(tall);
    EXPECT_DOUBLE_EQ(tall->first.max - tall->first.min, 10.0);
    EXPECT_DOUBLE_EQ(tall->second.max - tall->second.min, 20.0);

    // Zoomed by hand: left alone, also when the size changes.  Fit brings it back.
    EXPECT_FALSE(next_track_limits(g, {2.0, 3.0}, {0.0, 1.0}, 200.0f, 400.0f));
    EXPECT_FALSE(next_track_limits(g, {2.0, 3.0}, {0.0, 1.0}, 300.0f, 400.0f));
    EXPECT_TRUE(next_track_limits(g, bx, by, 300.0f, 400.0f));
}

TEST(Px4PlotKinds, EqualScaleLimitsOfAPointAreUsable)
{
    const auto [x, y] = equal_scale_limits({3.0, 3.0}, {4.0, 4.0}, 0.0f, 0.0f);
    EXPECT_LT(x.min, 3.0);
    EXPECT_GT(x.max, 3.0);
    EXPECT_LT(y.min, y.max);
}
