// SIMD scans of float data (data/float_scan.hpp) and the autoscale extent
// built on them: every result must equal the plain per-value scan.

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "core/series_columns.hpp"
#include "data/float_scan.hpp"

namespace spectra
{
namespace
{

constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
constexpr float Inf = std::numeric_limits<float>::infinity();

std::vector<float> random_values(std::mt19937& rng, size_t n)
{
    std::vector<float> v(n);
    const int          mode = static_cast<int>(rng() % 4);
    for (float& f : v)
    {
        if (mode == 0)
            f = static_cast<float>(rng() % 5) - 2.0f;   // ties, around zero
        else if (mode == 1)
            f = (rng() % 2) ? 0.0f : -0.0f;
        else if (mode == 2)
            f = static_cast<float>(static_cast<int>(rng() % 20001) - 10000) * 0.37f;
        else
            f = static_cast<float>(static_cast<int>(rng() % 2001) - 1000) * 1e-41f;   // denormals
    }
    return v;
}

TEST(FloatScan, MinMaxAndFirstIndexMatchAPlainScan)
{
    std::mt19937 rng(5);
    for (int it = 0; it < 4000; ++it)
    {
        const std::vector<float> v  = random_values(rng, 1 + rng() % 150);
        float                    mn = 0.0f, mx = 0.0f;
        ASSERT_TRUE(data::finite_min_max(v, mn, mx));
        EXPECT_EQ(mn, *std::min_element(v.begin(), v.end()));
        EXPECT_EQ(mx, *std::max_element(v.begin(), v.end()));

        size_t lo = 0, hi = 0;
        for (size_t i = 0; i < v.size(); ++i)
        {
            if (v[i] < v[lo])
                lo = i;
            if (v[i] > v[hi])
                hi = i;
        }
        size_t at_mn = v.size(), at_mx = v.size();
        data::first_index_of(v, mn, mx, at_mn, at_mx);
        ASSERT_EQ(at_mn, lo);
        ASSERT_EQ(at_mx, hi);
    }
}

TEST(FloatScan, RangeMatchesAPlainScan)
{
    std::mt19937 rng(6);
    for (int it = 0; it < 4000; ++it)
    {
        const std::vector<float> v     = random_values(rng, 1 + rng() % 150);
        const float              above = (it % 3 == 0) ? 0.0f : v[rng() % v.size()];
        const data::FiniteRange  r     = data::finite_range(v, above);
        ASSERT_TRUE(r.finite);
        EXPECT_EQ(r.min, *std::min_element(v.begin(), v.end()));
        EXPECT_EQ(r.max, *std::max_element(v.begin(), v.end()));
        bool  has = false;
        float up  = 0.0f;
        for (float f : v)
            if (f > above && (!has || f < up))
            {
                has = true;
                up  = f;
            }
        ASSERT_EQ(r.has_above, has);
        if (has)
        {
            ASSERT_EQ(r.min_above, up);
        }
    }
}

TEST(FloatScan, GivesUpOnANonFiniteValueAnywhere)
{
    for (size_t n : {1u, 3u, 15u, 16u, 17u, 31u, 32u, 33u, 100u})
        for (size_t at = 0; at < n; ++at)
            for (float bad : {NaN, Inf, -Inf})
            {
                std::vector<float> v(n, 1.0f);
                float              mn = 0.0f, mx = 0.0f;
                EXPECT_TRUE(data::finite_min_max(v, mn, mx));
                EXPECT_TRUE(data::finite_range(v, 0.0f).finite);
                v[at] = bad;
                EXPECT_FALSE(data::finite_min_max(v, mn, mx)) << "n=" << n << " at=" << at;
                EXPECT_FALSE(data::finite_range(v, 0.0f).finite) << "n=" << n << " at=" << at;
            }
    // The largest finite values are finite.
    std::vector<float> v(40, std::numeric_limits<float>::max());
    v[7]     = std::numeric_limits<float>::lowest();
    float mn = 0.0f, mx = 0.0f;
    EXPECT_TRUE(data::finite_min_max(v, mn, mx));
    EXPECT_EQ(mn, std::numeric_limits<float>::lowest());
    EXPECT_EQ(mx, std::numeric_limits<float>::max());
}

// What the autoscale keeps of one axis, scanned value by value.
struct Extent
{
    double min     = std::numeric_limits<double>::max();
    double max     = -std::numeric_limits<double>::max();
    double min_pos = std::numeric_limits<double>::max();
};

Extent plain_extent(const data::SampleView& values, double offset)
{
    Extent e;
    for (size_t i = 0; i < values.size(); ++i)
    {
        const double f = values[i];
        if (!std::isfinite(f))
            continue;
        const double v = f + offset;
        if (!std::isfinite(v))
            continue;
        e.min = std::min(e.min, v);
        e.max = std::max(e.max, v);
        if (v > 0.0)
            e.min_pos = std::min(e.min_pos, v);
    }
    return e;
}

// The autoscale of a line must not depend on which path found its extent:
// the SIMD scan (long, all finite), the per-value loop (short, or with NaN /
// inf), or the ends of a sorted x.  Tight limits are the raw extent; on a log
// axis they start at the lowest positive value.
TEST(AutoscaleExtent, EveryScanPathGivesThePlainExtent)
{
    std::mt19937 rng(77);
    int          log_checks = 0;
    for (int it = 0; it < 600; ++it)
    {
        const size_t        n = 2 + rng() % (it % 4 == 0 ? 40 : 3000);
        std::vector<double> x(n), y(n);

        // x: sorted (plain or epoch-scale, so the series stores an offset) or shuffled.
        const int    xmode = static_cast<int>(rng() % 4);
        const double x0    = xmode == 1 ? 1.7e9 : (xmode == 2 ? -500.0 : 0.25);
        double       acc   = x0;
        for (size_t i = 0; i < n; ++i)
        {
            acc += static_cast<double>(rng() % 100) * 0.01;
            x[i] = acc;
        }
        if (xmode == 3)
            std::shuffle(x.begin(), x.end(), rng);
        if (rng() % 6 == 0)
            x[n - 1] = std::numeric_limits<double>::infinity();   // still sorted
        if (rng() % 6 == 0)
            x[0] = -std::numeric_limits<double>::infinity();

        const double                     y0 = (rng() % 3 == 0) ? 1.0e7 : 0.0;
        std::normal_distribution<double> noise(0.0, 1.0);
        for (size_t i = 0; i < n; ++i)
            y[i] = y0 + noise(rng) * (it % 5 == 0 ? 1e-3 : 10.0);
        if (rng() % 3 == 0)
            for (size_t k = 0, bad = 1 + rng() % 4; k < bad; ++k)
            {
                const int which = static_cast<int>(rng() % 3);
                y[rng() % n]    = which == 0 ? std::numeric_limits<double>::quiet_NaN()
                                             : (which == 1 ? std::numeric_limits<double>::infinity()
                                                           : -std::numeric_limits<double>::infinity());
            }

        Axes  ax;
        auto& line = ax.line(std::span<const double>(x), std::span<const double>(y));
        ax.autoscale_mode(AutoscaleMode::Tight);

        const Extent ex = plain_extent(x_samples(line), line.x_offset());
        const Extent ey = plain_extent(y_samples(line), line.y_offset());
        if (!(ex.min < ex.max) || !(ey.min < ey.max))
            continue;   // degenerate extents are widened; not what this test is about

        ASSERT_EQ(ax.x_limits().min, ex.min) << "case " << it << " xmode=" << xmode << " n=" << n;
        ASSERT_EQ(ax.x_limits().max, ex.max) << "case " << it << " xmode=" << xmode << " n=" << n;
        ASSERT_EQ(ax.y_limits().min, ey.min) << "case " << it << " n=" << n;
        ASSERT_EQ(ax.y_limits().max, ey.max) << "case " << it << " n=" << n;

        ax.xscale(ScaleType::Log10);
        ax.yscale(ScaleType::Log10);
        if (ex.min_pos < ex.max)
        {
            ASSERT_EQ(ax.x_limits().min, ex.min_pos) << "case " << it << " xmode=" << xmode;
            ASSERT_EQ(ax.x_limits().max, ex.max) << "case " << it << " xmode=" << xmode;
            ++log_checks;
        }
        if (ey.min_pos < ey.max)
        {
            ASSERT_EQ(ax.y_limits().min, ey.min_pos) << "case " << it;
            ASSERT_EQ(ax.y_limits().max, ey.max) << "case " << it;
            ++log_checks;
        }
    }
    EXPECT_GT(log_checks, 100);
}

}   // namespace
}   // namespace spectra
