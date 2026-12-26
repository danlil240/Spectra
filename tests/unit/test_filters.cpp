#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "data/filters.hpp"
#include "data/running_window.hpp"

using namespace spectra::data;

// --- Moving average tests ---

TEST(MovingAverage, EmptyInput)
{
    auto result = moving_average({}, 5);
    EXPECT_TRUE(result.empty());
}

TEST(MovingAverage, WindowSizeOne)
{
    std::vector<float> v      = {1, 2, 3, 4, 5};
    auto               result = moving_average(v, 1);
    ASSERT_EQ(result.size(), 5u);
    for (std::size_t i = 0; i < 5; ++i)
        EXPECT_FLOAT_EQ(result[i], v[i]);
}

TEST(MovingAverage, ConstantSignal)
{
    std::vector<float> v(50, 7.0f);
    auto               result = moving_average(v, 11);
    ASSERT_EQ(result.size(), 50u);
    for (auto val : result)
        EXPECT_NEAR(val, 7.0f, 1e-5f);
}

TEST(MovingAverage, KnownValues)
{
    // [1, 2, 3, 4, 5] with window=3 (centered)
    // i=0: avg(1,2)       = 1.5   (half=1, lo=0, hi=1)
    // i=1: avg(1,2,3)     = 2.0
    // i=2: avg(2,3,4)     = 3.0
    // i=3: avg(3,4,5)     = 4.0
    // i=4: avg(4,5)        = 4.5   (half=1, lo=3, hi=4)
    std::vector<float> v      = {1, 2, 3, 4, 5};
    auto               result = moving_average(v, 3);
    ASSERT_EQ(result.size(), 5u);
    EXPECT_NEAR(result[0], 1.5f, 1e-5f);
    EXPECT_NEAR(result[1], 2.0f, 1e-5f);
    EXPECT_NEAR(result[2], 3.0f, 1e-5f);
    EXPECT_NEAR(result[3], 4.0f, 1e-5f);
    EXPECT_NEAR(result[4], 4.5f, 1e-5f);
}

TEST(MovingAverage, SmoothsNoise)
{
    // A noisy signal should have lower variance after smoothing
    std::vector<float> v(200);
    for (std::size_t i = 0; i < 200; ++i)
        v[i] = static_cast<float>(i) + ((i % 2 == 0) ? 5.0f : -5.0f);

    auto smoothed = moving_average(v, 21);

    // Compute variance of original vs smoothed (excluding edges)
    double            var_orig = 0, var_smooth = 0;
    const std::size_t start = 20, end = 180;
    for (std::size_t i = start; i < end; ++i)
    {
        double d1 = v[i] - static_cast<float>(i);
        double d2 = smoothed[i] - static_cast<float>(i);
        var_orig += d1 * d1;
        var_smooth += d2 * d2;
    }
    EXPECT_LT(var_smooth, var_orig) << "Smoothed signal should have lower variance";
}

TEST(MovingAverage, OutputSameSize)
{
    std::vector<float> v(100, 1.0f);
    auto               result = moving_average(v, 15);
    EXPECT_EQ(result.size(), 100u);
}

// --- Exponential smoothing tests ---

TEST(ExponentialSmoothing, EmptyInput)
{
    auto result = exponential_smoothing({}, 0.5f);
    EXPECT_TRUE(result.empty());
}

TEST(ExponentialSmoothing, AlphaOne)
{
    // alpha=1 means no smoothing: output == input
    std::vector<float> v      = {1, 5, 3, 8, 2};
    auto               result = exponential_smoothing(v, 1.0f);
    ASSERT_EQ(result.size(), 5u);
    for (std::size_t i = 0; i < 5; ++i)
        EXPECT_FLOAT_EQ(result[i], v[i]);
}

TEST(ExponentialSmoothing, FirstValuePreserved)
{
    std::vector<float> v      = {10, 20, 30};
    auto               result = exponential_smoothing(v, 0.3f);
    EXPECT_FLOAT_EQ(result[0], 10.0f);
}

TEST(ExponentialSmoothing, KnownRecurrence)
{
    // alpha=0.5: out[0]=1, out[1]=0.5*2+0.5*1=1.5, out[2]=0.5*3+0.5*1.5=2.25
    std::vector<float> v      = {1, 2, 3};
    auto               result = exponential_smoothing(v, 0.5f);
    ASSERT_EQ(result.size(), 3u);
    EXPECT_FLOAT_EQ(result[0], 1.0f);
    EXPECT_FLOAT_EQ(result[1], 1.5f);
    EXPECT_FLOAT_EQ(result[2], 2.25f);
}

TEST(ExponentialSmoothing, LowAlphaSmooths)
{
    // With very low alpha, output should lag behind input significantly
    std::vector<float> v      = {0, 0, 0, 0, 100, 100, 100, 100};
    auto               result = exponential_smoothing(v, 0.1f);
    // After the step at index 4, the output should still be well below 100
    EXPECT_LT(result[5], 50.0f);
}

TEST(ExponentialSmoothing, OutputSameSize)
{
    std::vector<float> v(100, 1.0f);
    auto               result = exponential_smoothing(v, 0.3f);
    EXPECT_EQ(result.size(), 100u);
}

// --- Gaussian smooth tests ---

TEST(GaussianSmooth, EmptyInput)
{
    auto result = gaussian_smooth({}, 1.0f);
    EXPECT_TRUE(result.empty());
}

TEST(GaussianSmooth, ZeroSigmaReturnsInput)
{
    std::vector<float> v      = {1, 2, 3, 4, 5};
    auto               result = gaussian_smooth(v, 0.0f);
    ASSERT_EQ(result.size(), 5u);
    for (std::size_t i = 0; i < 5; ++i)
        EXPECT_FLOAT_EQ(result[i], v[i]);
}

TEST(GaussianSmooth, ConstantSignal)
{
    std::vector<float> v(50, 3.0f);
    auto               result = gaussian_smooth(v, 5.0f);
    ASSERT_EQ(result.size(), 50u);
    for (auto val : result)
        EXPECT_NEAR(val, 3.0f, 1e-4f);
}

TEST(GaussianSmooth, SmoothsNoise)
{
    std::vector<float> v(200);
    for (std::size_t i = 0; i < 200; ++i)
        v[i] = static_cast<float>(i) + ((i % 2 == 0) ? 5.0f : -5.0f);

    auto smoothed = gaussian_smooth(v, 3.0f);

    double            var_orig = 0, var_smooth = 0;
    const std::size_t start = 20, end = 180;
    for (std::size_t i = start; i < end; ++i)
    {
        double d1 = v[i] - static_cast<float>(i);
        double d2 = smoothed[i] - static_cast<float>(i);
        var_orig += d1 * d1;
        var_smooth += d2 * d2;
    }
    EXPECT_LT(var_smooth, var_orig);
}

TEST(GaussianSmooth, OutputSameSize)
{
    std::vector<float> v(100, 1.0f);
    auto               result = gaussian_smooth(v, 2.0f);
    EXPECT_EQ(result.size(), 100u);
}

// --- The filters of the Transforms menu, in double precision ---

namespace
{

constexpr double GAP = std::numeric_limits<double>::quiet_NaN();

FilterSettings with_window(FilterKind kind, double window, bool in_samples)
{
    FilterSettings f;
    f.kind       = kind;
    f.window     = window;
    f.in_samples = in_samples;
    return f;
}

FilterSettings with_frequency(FilterKind kind,
                              double     frequency,
                              bool       zero_phase = true,
                              double     width      = 1.0)
{
    FilterSettings f;
    f.kind       = kind;
    f.frequency  = frequency;
    f.width      = width;
    f.zero_phase = zero_phase;
    return f;
}

std::vector<double> filtered(const FilterSettings&      f,
                             const std::vector<double>& x,
                             const std::vector<double>& y,
                             double                     seconds_per_x = 1.0)
{
    std::vector<double> out;
    std::string         error;
    EXPECT_TRUE(apply_filter(f, seconds_per_x, SampleView(x), SampleView(y), out, error)) << error;
    EXPECT_EQ(out.size(), y.size());
    return out;
}

std::string refusal(const FilterSettings&      f,
                    const std::vector<double>& x,
                    const std::vector<double>& y)
{
    std::vector<double> out;
    std::string         error;
    EXPECT_FALSE(apply_filter(f, 1.0, SampleView(x), SampleView(y), out, error));
    return error;
}

// Noise at uneven times, one sample in 20 missing.
struct Uneven
{
    std::vector<double> x;
    std::vector<double> y;

    explicit Uneven(std::size_t n, double origin = 0.0)
    {
        std::mt19937                           rng(7);
        std::uniform_real_distribution<double> step(0.002, 0.03);
        std::normal_distribution<double>       noise(0.0, 1.0);
        double                                 t = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            t += step(rng);
            x.push_back(origin + t);
            y.push_back(i % 20 == 13 ? GAP : 3.0 * std::sin(t) + noise(rng));
        }
    }
};

// The samples at most `half` from sample i that have a value.
std::vector<double> around(const Uneven& s, std::size_t i, double half, bool in_samples)
{
    std::vector<double> out;
    for (std::size_t k = 0; k < s.x.size(); ++k)
    {
        const double d =
            in_samples ? static_cast<double>(k) - static_cast<double>(i) : s.x[k] - s.x[i];
        if (std::abs(d) <= half && std::isfinite(s.y[k]))
            out.push_back(s.y[k]);
    }
    return out;
}

double median_of(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return n % 2 == 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

std::vector<double> times(std::size_t n, double rate)
{
    std::vector<double> t(n);
    for (std::size_t i = 0; i < n; ++i)
        t[i] = static_cast<double>(i) / rate;
    return t;
}

std::vector<double> sine(const std::vector<double>& t, double frequency, double phase = 0.0)
{
    std::vector<double> y(t.size());
    for (std::size_t i = 0; i < t.size(); ++i)
        y[i] = std::sin(2.0 * std::numbers::pi * frequency * t[i] + phase);
    return y;
}

// Amplitude and phase of a sine of `frequency` in the middle half of `y`.
std::pair<double, double> amplitude_phase(const std::vector<double>& t,
                                          const std::vector<double>& y,
                                          double                     frequency)
{
    double s = 0.0;
    double c = 0.0;
    double n = 0.0;
    for (std::size_t i = t.size() / 4; i < 3 * t.size() / 4; ++i)
    {
        const double a = 2.0 * std::numbers::pi * frequency * t[i];
        s += y[i] * std::sin(a);
        c += y[i] * std::cos(a);
        n += 0.5;
    }
    return {std::hypot(s, c) / n, std::atan2(c, s)};
}

}   // namespace

TEST(Filter, WindowsHoldTheSamplesAroundEachOne)
{
    const Uneven s(1500);
    for (const bool in_samples : {true, false})
    {
        const double window = in_samples ? 21.0 : 0.5;
        const double half   = in_samples ? 10.0 : 0.25;
        const auto   mean =
            filtered(with_window(FilterKind::MovingAverage, window, in_samples), s.x, s.y);
        const auto median = filtered(with_window(FilterKind::Median, window, in_samples), s.x, s.y);
        for (std::size_t i = 0; i < s.x.size(); ++i)
        {
            if (!std::isfinite(s.y[i]))
            {
                EXPECT_TRUE(std::isnan(mean[i]) && std::isnan(median[i])) << i;
                continue;
            }
            const auto in = around(s, i, half, in_samples);
            if (in.size() != around(s, i, half + 2e-4, in_samples).size())
                continue;   // a sample on the edge: in or out by a rounding
            double sum = 0.0;
            for (double v : in)
                sum += v;
            ASSERT_NEAR(mean[i], sum / static_cast<double>(in.size()), 1e-12) << i;
            ASSERT_DOUBLE_EQ(median[i], median_of(in)) << i;
        }
    }
}

TEST(Filter, GaussianWeighsByTheDistance)
{
    const Uneven s(1200);
    for (const bool in_samples : {true, false})
    {
        const double sigma = in_samples ? 6.0 : 0.1;
        const auto   out = filtered(with_window(FilterKind::Gaussian, sigma, in_samples), s.x, s.y);
        for (std::size_t i = 0; i < s.x.size(); ++i)
        {
            if (!std::isfinite(s.y[i]))
            {
                EXPECT_TRUE(std::isnan(out[i])) << i;
                continue;
            }
            double sum = 0.0;
            double all = 0.0;
            for (std::size_t k = 0; k < s.x.size(); ++k)
            {
                if (!std::isfinite(s.y[k]))
                    continue;
                const double d =
                    (in_samples ? static_cast<double>(k) - static_cast<double>(i) : s.x[k] - s.x[i])
                    / sigma;
                sum += std::exp(-0.5 * d * d) * s.y[k];
                all += std::exp(-0.5 * d * d);
            }
            ASSERT_NEAR(out[i], sum / all, 3e-5) << i;
        }
    }
}

TEST(Filter, ExponentialGoesByTheTimeBetweenTheSamples)
{
    // A step at t = 0: 1 - e^-1 is reached one time constant later, however the
    // samples are spread.
    std::vector<double> x{-1.0, 0.0, 0.3, 0.45, 1.1, 2.0};
    std::vector<double> y{0.0, 0.0, 1.0, 1.0, 1.0, 1.0};
    const auto          out = filtered(with_window(FilterKind::Exponential, 2.0, false), x, y);
    for (std::size_t i = 2; i < x.size(); ++i)
        EXPECT_NEAR(out[i], 1.0 - std::exp(-x[i] / 2.0), 1e-12);

    // By samples: each one counts the same.
    const auto counted = filtered(with_window(FilterKind::Exponential, 2.0, true), x, y);
    for (std::size_t i = 2; i < x.size(); ++i)
        EXPECT_NEAR(counted[i], 1.0 - std::exp(-static_cast<double>(i - 1) / 2.0), 1e-12);
}

// The gain at the frequency is 0.71 (-3 dB) in both ways to run it; only without
// "zero phase" the result is late.
TEST(Filter, TheFrequencyIsWhereTheGainIsThreeDecibelsDown)
{
    const auto t = times(8000, 200.0);
    for (const FilterKind kind : {FilterKind::LowPass, FilterKind::HighPass})
        for (const bool zero_phase : {true, false})
        {
            const auto f           = with_frequency(kind, 30.0, zero_phase);
            const auto [at, phase] = amplitude_phase(t, filtered(f, t, sine(t, 30.0)), 30.0);
            EXPECT_NEAR(at, std::sqrt(0.5), 1e-3);
            if (zero_phase)
            {
                EXPECT_NEAR(phase, 0.0, 1e-6);
            }
            else
            {
                EXPECT_GT(std::abs(phase), 1.0);
            }
            const bool   low  = kind == FilterKind::LowPass;
            const double pass = low ? 5.0 : 90.0;
            const double stop = low ? 90.0 : 5.0;
            EXPECT_GT(amplitude_phase(t, filtered(f, t, sine(t, pass)), pass).first, 0.99);
            EXPECT_LT(amplitude_phase(t, filtered(f, t, sine(t, stop)), stop).first, 0.04);
        }
}

TEST(Filter, BandStopTakesOneFrequencyOut)
{
    const auto t = times(8000, 200.0);
    for (const bool zero_phase : {true, false})
    {
        const auto f    = with_frequency(FilterKind::BandStop, 50.0, zero_phase, 4.0);
        const auto gain = [&](double hz)
        { return amplitude_phase(t, filtered(f, t, sine(t, hz)), hz).first; };
        EXPECT_LT(gain(50.0), 1e-6);
        EXPECT_GT(gain(20.0), 0.99);
        // Its edges: 4 Hz apart, 0.71 each.
        double low = 45.0, high = 50.0;
        for (int i = 0; i < 40; ++i)
            (gain(0.5 * (low + high)) > std::sqrt(0.5) ? low : high) = 0.5 * (low + high);
        const double lower = low;
        low                = 50.0;
        high               = 55.0;
        for (int i = 0; i < 40; ++i)
            (gain(0.5 * (low + high)) > std::sqrt(0.5) ? high : low) = 0.5 * (low + high);
        EXPECT_NEAR(low - lower, 4.0, 0.02);
    }
}

// Whatever the phase of the hum is where the samples begin and end.
TEST(Filter, BandStopLeavesNothingAtTheEnds)
{
    const auto f = with_frequency(FilterKind::BandStop, 50.0, true, 2.0);
    for (const double seconds : {40.0, 11.373, 6.018})
    {
        const auto          t = times(static_cast<std::size_t>(seconds * 1000.0), 1000.0);
        std::vector<double> y;
        for (double v : t)
            y.push_back(3.0 + 0.5 * v + std::sin(2.0 * std::numbers::pi * 50.0 * v + 0.7));
        const auto out = filtered(f, t, y);
        for (std::size_t i = 0; i < t.size(); ++i)
            ASSERT_NEAR(out[i], 3.0 + 0.5 * t[i], 0.01) << i << " of " << t.size();
    }
}

// Even samples give the textbook filter: bilinear transform of the second-order
// Butterworth low-pass, as a recursion of the last two inputs and outputs.
TEST(Filter, EvenSamplesGiveTheBilinearButterworth)
{
    const auto          t = times(400, 100.0);
    std::vector<double> y(t.size());
    std::mt19937        rng(3);
    for (double& v : y)
        v = std::uniform_real_distribution<double>(-1.0, 1.0)(rng);
    const double        g  = std::tan(std::numbers::pi * 12.0 / 100.0);
    const double        a0 = 1.0 + std::numbers::sqrt2 * g + g * g;
    const double        a1 = 2.0 * (g * g - 1.0) / a0;
    const double        a2 = (1.0 - std::numbers::sqrt2 * g + g * g) / a0;
    const double        b  = g * g / a0;
    std::vector<double> want(y.size());
    double              x1 = y[0], x2 = y[0], o1 = y[0], o2 = y[0];
    for (std::size_t i = 0; i < y.size(); ++i)
    {
        want[i] = b * (y[i] + 2.0 * x1 + x2) - a1 * o1 - a2 * o2;
        x2      = x1;
        x1      = y[i];
        o2      = o1;
        o1      = want[i];
    }
    const auto low = filtered(with_frequency(FilterKind::LowPass, 12.0, false), t, y);
    for (std::size_t i = 0; i < y.size(); ++i)
        ASSERT_NEAR(low[i], want[i], 1e-9) << i;
}

// The same slow signal with a fast one on it, at times that jump about.
TEST(Filter, UnevenSamplesKeepTheFilter)
{
    for (const auto& [shortest, longest] : {std::pair{0.001, 0.009}, std::pair{0.0045, 0.0055}})
    {
        std::mt19937                           rng(5);
        std::uniform_real_distribution<double> step(shortest, longest);
        std::vector<double>                    x;
        std::vector<double>                    slow;
        std::vector<double>                    y;
        for (double t = 0.0; t < 20.0; t += step(rng))
        {
            x.push_back(t);
            slow.push_back(std::sin(2.0 * std::numbers::pi * 0.5 * t));
            y.push_back(slow.back() + 0.5 * std::sin(2.0 * std::numbers::pi * 50.0 * t));
        }
        const auto low  = filtered(with_frequency(FilterKind::LowPass, 5.0), x, y);
        const auto high = filtered(with_frequency(FilterKind::HighPass, 5.0), x, y);
        const auto stop = filtered(with_frequency(FilterKind::BandStop, 50.0, true, 10.0), x, y);
        double     left = 0.0;   // of the fast one, whose mean square is 0.125
        double     n    = 0.0;
        for (std::size_t i = x.size() / 10; i < 9 * x.size() / 10; ++i)
        {
            ASSERT_NEAR(low[i], slow[i], 0.1) << i;
            ASSERT_NEAR(high[i], y[i] - slow[i], 0.1) << i;
            left += (stop[i] - slow[i]) * (stop[i] - slow[i]);
            n += 1.0;
        }
        EXPECT_LT(std::sqrt(left / n), longest > 0.006 ? 0.16 : 0.04);
    }
}

// Steps longer than half a period of the frequency do not make it swing up.
TEST(Filter, NoStepsMakeTheFilterUnstable)
{
    std::mt19937                           rng(9);
    std::uniform_real_distribution<double> step(0.001, 0.009);
    std::uniform_real_distribution<double> value(-1.0, 1.0);
    std::vector<double>                    x;
    std::vector<double>                    y;
    for (double t = 0.0; t < 60.0; t += step(rng))
    {
        x.push_back(t);
        y.push_back(value(rng));
    }
    for (const FilterKind kind : {FilterKind::LowPass, FilterKind::HighPass, FilterKind::BandStop})
        for (const bool zero_phase : {true, false})
            for (const double hz : {5.0, 50.0, 89.0})
                for (double v : filtered(with_frequency(kind, hz, zero_phase, 10.0), x, y))
                    ASSERT_LT(std::abs(v), 5.0) << static_cast<int>(kind) << " " << hz;
}

// Without a delay a straight line stays one up to both ends, where the filter
// has no samples on one side.
TEST(Filter, ALineStaysOneUpToTheEnds)
{
    const auto          t = times(600, 100.0);
    std::vector<double> y;
    for (double v : t)
        y.push_back(2.0 + 3.0 * v);
    const auto low  = filtered(with_frequency(FilterKind::LowPass, 2.0), t, y);
    const auto high = filtered(with_frequency(FilterKind::HighPass, 2.0), t, y);
    const auto stop = filtered(with_frequency(FilterKind::BandStop, 10.0, true, 5.0), t, y);
    for (std::size_t i = 0; i < y.size(); ++i)
    {
        ASSERT_NEAR(low[i], y[i], 2e-3) << i;
        ASSERT_NEAR(high[i], 0.0, 2e-3) << i;
        ASSERT_NEAR(stop[i], y[i], 2e-3) << i;
    }
}

TEST(Filter, AConstantStaysWhatItIs)
{
    Uneven s(300, 1.8e9);
    for (double& v : s.y)
        v = std::isfinite(v) ? 1.0e9 + 0.1 : v;
    for (const FilterKind kind : {FilterKind::MovingAverage,
                                  FilterKind::Median,
                                  FilterKind::Gaussian,
                                  FilterKind::Exponential,
                                  FilterKind::LowPass,
                                  FilterKind::BandStop,
                                  FilterKind::HighPass,
                                  FilterKind::Detrend})
    {
        FilterSettings f = with_frequency(kind, 8.0);
        f.window         = 0.2;
        f.in_samples     = false;
        const auto   out = filtered(f, s.x, s.y);
        const double is =
            kind == FilterKind::HighPass || kind == FilterKind::Detrend ? 0.0 : 1.0e9 + 0.1;
        for (std::size_t i = 0; i < out.size(); ++i)
            if (std::isfinite(s.y[i]))
            {
                ASSERT_NEAR(out[i], is, 5e-7) << static_cast<int>(kind) << " " << i;
            }
    }
}

// What a value that has left the window was does not matter.
TEST(Filter, AHugeSampleLeavesNoTrace)
{
    auto                t = times(200, 1.0);
    std::vector<double> y(t.size(), 0.25);
    y[50]          = 1e18;
    const auto out = filtered(with_window(FilterKind::MovingAverage, 5.0, true), t, y);
    for (std::size_t i = 53; i < y.size(); ++i)
        ASSERT_EQ(out[i], 0.25) << i;
}

TEST(Filter, AHoleIsABorderForTheFiltersWithAMemory)
{
    // 100 samples at 0, 5 s of nothing, 100 samples at 10.
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i < 200; ++i)
    {
        x.push_back(i * 0.01 + (i >= 100 ? 5.0 : 0.0));
        y.push_back(i >= 100 ? 10.0 : 0.0);
    }
    for (const bool zero_phase : {true, false})
    {
        const auto low = filtered(with_frequency(FilterKind::LowPass, 0.5, zero_phase), x, y);
        for (std::size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(low[i], y[i], 1e-12) << i;
    }
    // A window in time does not reach over it.
    const auto mean = filtered(with_window(FilterKind::MovingAverage, 1.0, false), x, y);
    EXPECT_EQ(mean[99], 0.0);
    EXPECT_EQ(mean[100], 10.0);
}

TEST(Filter, DetrendTakesTheLineOff)
{
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i < 50; ++i)
    {
        x.push_back(1.8e9 + i * i * 0.5);
        y.push_back(i == 7 ? GAP : 4.0 - 0.25 * (x.back() - 1.8e9));
    }
    FilterSettings f;
    f.kind         = FilterKind::Detrend;
    const auto out = filtered(f, x, y);
    for (std::size_t i = 0; i < y.size(); ++i)
        EXPECT_TRUE(i == 7 ? std::isnan(out[i]) : std::abs(out[i]) < 1e-9) << i;
}

TEST(Filter, TheUnitOfXCounts)
{
    const auto          t = times(2000, 100.0);
    std::vector<double> ms;
    for (double v : t)
        ms.push_back(v * 1000.0);
    const auto y = sine(t, 3.0);
    for (const FilterSettings& f : {with_window(FilterKind::MovingAverage, 0.2, false),
                                    with_window(FilterKind::Gaussian, 0.05, false),
                                    with_frequency(FilterKind::LowPass, 2.0)})
    {
        const auto a = filtered(f, t, y);
        const auto b = filtered(f, ms, y, 1e-3);
        for (std::size_t i = 0; i < a.size(); ++i)
            ASSERT_NEAR(a[i], b[i], 1e-9);
    }
}

TEST(Filter, SaysWhatDoesNotFit)
{
    const std::vector<double> x{0.0, 1.0, 2.0, 1.5, 3.0};
    const std::vector<double> y{1.0, 2.0, 3.0, 4.0, 5.0};
    EXPECT_EQ(refusal(with_window(FilterKind::Median, 1.0, false), x, y),
              "x goes back at sample 4. Use a window in samples");
    EXPECT_NE(refusal(with_frequency(FilterKind::LowPass, 0.1), x, y).find("goes back"),
              std::string::npos);
    filtered(with_window(FilterKind::Median, 3.0, true), x, y);   // the order of the samples

    const std::vector<double> even{0.0, 1.0, 2.0, 3.0, 4.0};
    EXPECT_EQ(refusal(with_frequency(FilterKind::LowPass, 5.0), even, y),
              "5 Hz is too high for 1 samples per second: at most 0.45 Hz");
    EXPECT_FALSE(refusal(with_window(FilterKind::MovingAverage, 0.0, true), even, y).empty());
    EXPECT_FALSE(refusal(with_frequency(FilterKind::BandStop, 0.2, true, 0.0), even, y).empty());
}

TEST(Filter, NoneOneOrNoValue)
{
    for (const FilterKind kind : {FilterKind::MovingAverage,
                                  FilterKind::Median,
                                  FilterKind::Gaussian,
                                  FilterKind::Exponential,
                                  FilterKind::LowPass,
                                  FilterKind::HighPass,
                                  FilterKind::BandStop,
                                  FilterKind::Detrend})
    {
        const FilterSettings f = with_frequency(kind, 1.0);
        EXPECT_TRUE(filtered(f, {}, {}).empty());
        EXPECT_TRUE(std::isnan(filtered(f, {0.0, 1.0}, {GAP, GAP})[0]));
        const auto one = filtered(f, {0.0, 1.0}, {GAP, 4.0});
        EXPECT_TRUE(std::isnan(one[0]));
        EXPECT_EQ(one[1], kind == FilterKind::HighPass || kind == FilterKind::Detrend ? 0.0 : 4.0);
    }
}

// --- Windows that only move on ---

TEST(RunningWindow, FollowsAWindowOfAnyLength)
{
    std::mt19937                     rng(11);
    std::normal_distribution<double> noise(1e6, 1.0);
    std::vector<double>              v;
    RunningWindow<WindowDeviation>   deviation;
    RunningWindow<WindowMin>         lowest;
    RunningWindow<WindowMax>         highest;
    RunningMedian                    median;
    std::size_t                      begin = 0;
    for (std::size_t i = 0; i < 4000; ++i)
    {
        // A slope for a while: the samples that left are then never at the front.
        const double value = noise(rng) + (i > 2000 ? static_cast<double>(i) : 0.0);
        v.push_back(value);
        deviation.push(value);
        lowest.push(value);
        highest.push(value);
        median.push(value);
        for (int drop = static_cast<int>(rng() % 3); drop > 0 && begin < i; --drop, ++begin)
        {
            deviation.pop();
            lowest.pop();
            highest.pop();
            median.pop();
        }
        const std::vector<double> in(v.begin() + static_cast<std::ptrdiff_t>(begin), v.end());
        double                    mean = 0.0;
        for (double w : in)
            mean += w / static_cast<double>(in.size());
        double squares = 0.0;
        for (double w : in)
            squares += (w - mean) * (w - mean);
        ASSERT_EQ(median.size(), in.size());
        ASSERT_EQ(lowest.value(), *std::min_element(in.begin(), in.end())) << i;
        ASSERT_EQ(highest.value(), *std::max_element(in.begin(), in.end())) << i;
        ASSERT_DOUBLE_EQ(median.value(), median_of(in)) << i;
        if (in.size() > 1)
        {
            ASSERT_NEAR(deviation.value(),
                        std::sqrt(squares / static_cast<double>(in.size() - 1)),
                        1e-6)
                << i;
        }
        else
        {
            ASSERT_TRUE(std::isnan(deviation.value()));
        }
    }
}
