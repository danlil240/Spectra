#include "data_transform.hpp"

#include <algorithm>
#ifndef _USE_MATH_DEFINES
    #define _USE_MATH_DEFINES
#endif
#include <cmath>
#ifndef M_PI
    #define M_PI 3.14159265358979323846
#endif
#include <complex>
#include <format>
#include <limits>
#include <numeric>
#include <sstream>
#include <utility>

#include "core/plugin_guard.hpp"

namespace spectra
{

// ─── FFT internals (Cooley-Tukey radix-2 DIT) ──────────────────────────────

namespace
{

// Next power of two >= n
size_t next_power_of_two(size_t n)
{
    if (n == 0)
        return 1;
    size_t p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

}   // namespace

// In-place iterative Cooley-Tukey radix-2 DIT FFT.  Double precision: float
// rounding would limit the dynamic range of a spectrum in dB.
void fft_radix2(std::vector<std::complex<double>>& buf)
{
    const size_t N = buf.size();
    if (N <= 1)
        return;

    // Bit-reversal permutation
    for (size_t i = 1, j = 0; i < N; ++i)
    {
        size_t bit = N >> 1;
        while (j & bit)
        {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j)
            std::swap(buf[i], buf[j]);
    }

    // Rotation factors, each computed directly so that no error accumulates.
    std::vector<std::complex<double>> rotation(N / 2);
    for (size_t j = 0; j < N / 2; ++j)
    {
        const double angle = -2.0 * M_PI * static_cast<double>(j) / static_cast<double>(N);
        rotation[j]        = {std::cos(angle), std::sin(angle)};
    }

    // Butterfly stages
    for (size_t len = 2; len <= N; len <<= 1)
    {
        const size_t stride = N / len;
        for (size_t i = 0; i < N; i += len)
        {
            for (size_t j = 0; j < len / 2; ++j)
            {
                const std::complex<double> u = buf[i + j];
                const std::complex<double> v = buf[i + j + len / 2] * rotation[j * stride];
                buf[i + j]                   = u + v;
                buf[i + j + len / 2]         = u - v;
            }
        }
    }
}

namespace
{

// ─── Samples on an even grid of times ───────────────────────────────────────

// Longer than this many steps, a hole in the times is a pause.
constexpr double PAUSE_STEPS = 5.0;
// The place after times that go back: further than any segment reaches.
constexpr double NEVER_JOINED = 1e6;

// What the FFT, the spectrum and the spectrogram need: which sample is where,
// counted in steps of one length.
struct SampleGrid
{
    double              step{0.0};    // in the unit of the times; 0 when they do not increase
    std::vector<size_t> sample;       // the samples that have a time and a value, ...
    std::vector<double> at;           // ... and their places, ascending
    double              total{0.0};   // the time of all samples
    size_t              pauses{0};
    bool                even{false};     // the times are those of an even rate, rounded or not
    bool                uneven{false};   // more than 1 % of the steps are 20 % off the usual one
};

struct UsualStep
{
    double median{0.0};   // 0 when no step is positive
    double mean{0.0};     // of the steps near the median: evens out rounded times
    double shortest{0.0};
};

UsualStep usual_step(const std::vector<double>& steps)
{
    UsualStep           out;
    std::vector<double> up;
    up.reserve(steps.size());
    for (double d : steps)
        if (d > 0.0)
            up.push_back(d);
    if (up.empty())
        return out;
    out.shortest   = *std::min_element(up.begin(), up.end());
    const auto mid = up.begin() + static_cast<std::ptrdiff_t>(up.size() / 2);
    std::nth_element(up.begin(), mid, up.end());
    out.median   = *mid;
    double sum   = 0.0;
    size_t count = 0;
    for (double d : up)
    {
        if (d >= 0.5 * out.median && d <= 1.5 * out.median)
        {
            sum += d;
            ++count;
        }
    }
    out.mean = sum / static_cast<double>(count);
    return out;
}

// Times written in whole milliseconds, say, are multiples of a unit: returns
// it, or 0.
double unit_of_times(const std::vector<double>& steps, const UsualStep& usual)
{
    const auto counts = [&](double d) { return d >= 0.0 && d <= PAUSE_STEPS * usual.median; };
    double     sum = 0.0, units = 0.0;
    for (double d : steps)
    {
        if (counts(d))
        {
            sum += d;
            units += std::round(d / usual.shortest);
        }
    }
    const double unit = sum / units;
    for (double d : steps)
        if (counts(d) && std::abs(d - std::round(d / unit) * unit) > 0.15 * unit)
            return 0.0;
    return unit;
}

// The step of samples that follow each other evenly, or 0 when they do not.
// The best straight line through the times has the rate, whatever they are
// rounded to; the line starts anew after a pause.
double even_step(const std::vector<double>& steps, const UsualStep& usual)
{
    const auto pause = [&](size_t i)
    { return steps[i] < 0.0 || steps[i] > PAUSE_STEPS * usual.median; };
    // Calls fn(first, last) with the steps of each stretch without a pause.
    const auto stretches = [&](auto&& fn)
    {
        size_t first = 0;
        for (size_t i = 0; i <= steps.size(); ++i)
        {
            if (i < steps.size() && !pause(i))
                continue;
            if (i > first)
                fn(first, i);
            first = i + 1;
        }
    };
    double sxy = 0.0, sxx = 0.0;
    stretches(
        [&](size_t first, size_t last)
        {
            const auto n    = static_cast<double>(last - first);
            double     t    = 0.0;
            double     mean = 0.0;
            for (size_t i = first; i < last; ++i)
                mean += (t += steps[i]);
            mean /= n + 1.0;
            t = 0.0;
            for (size_t i = first; i <= last; ++i)
            {
                const double x = static_cast<double>(i - first) - 0.5 * n;
                sxy += x * (t - mean);
                sxx += x * x;
                if (i < last)
                    t += steps[i];
            }
        });
    if (!(sxx > 0.0) || !(sxy > 0.0))
        return 0.0;
    const double step  = sxy / sxx;
    double       worst = 0.0;   // half the width of the band the times are in
    stretches(
        [&](size_t first, size_t last)
        {
            double off = 0.0, low = 0.0, high = 0.0;
            for (size_t i = first; i < last; ++i)
            {
                off += steps[i] - step;
                low  = std::min(low, off);
                high = std::max(high, off);
            }
            worst = std::max(worst, 0.5 * (high - low));
        });
    if (worst <= 0.25 * step)
        return step;
    // Rounded times.  Steps of one and two units can also be an even rate with
    // missing samples: only a unit such as 1 ms is taken for that of a clock.
    const double unit = unit_of_times(steps, usual);
    if (!(unit > 0.0) || worst > 0.6 * unit)
        return 0.0;
    const double power = std::log10(unit);
    return step > 1.9 * unit || std::abs(power - std::round(power)) < 0.005 ? step : 0.0;
}

template <class T>
SampleGrid sample_grid(std::span<const double> t, std::span<const T> y)
{
    SampleGrid   grid;
    const size_t n = std::min(t.size(), y.size());

    std::vector<size_t> timed;
    timed.reserve(n);
    for (size_t i = 0; i < n; ++i)
        if (std::isfinite(t[i]))
            timed.push_back(i);
    std::vector<double> steps;
    steps.reserve(timed.size());
    for (size_t i = 1; i < timed.size(); ++i)
    {
        steps.push_back(t[timed[i]] - t[timed[i - 1]]);
        grid.total += std::max(0.0, steps.back());
    }
    const UsualStep usual = usual_step(steps);
    if (!(usual.median > 0.0))
        return grid;
    const auto pause = [&](double d) { return d < 0.0 || d > PAUSE_STEPS * usual.median; };
    const auto jump  = [&](double d, double step)
    { return d < 0.0 ? NEVER_JOINED : std::max(1.0, std::round(d / step)); };

    std::vector<double> at(timed.size(), 0.0);   // NaN: not used
    if (const double step = even_step(steps, usual); step > 0.0)
    {
        // One place after the other.
        grid.even = true;
        grid.step = step;
        for (size_t i = 0; i < steps.size(); ++i)
            at[i + 1] = at[i] + (pause(steps[i]) ? jump(steps[i], step) : 1.0);
    }
    else
    {
        size_t counted = 0, off = 0, odd = 0;
        for (double d : steps)
        {
            if (pause(d))
                continue;
            ++counted;
            odd += std::abs(d - usual.median) > 0.2 * usual.median ? 1 : 0;
        }
        grid.uneven = static_cast<double>(odd) > 0.01 * static_cast<double>(counted);

        // An even rate with missing samples: every step is a whole number of
        // usual ones.  What a time is off by is carried on, and forgotten in
        // some ten samples: a clock may drift.
        double place = 0.0, carried = 0.0, time = 0.0, places = 0.0;
        for (size_t i = 0; i < steps.size(); ++i)
        {
            const double d = steps[i];
            if (pause(d))
            {
                place += jump(d, usual.mean);
                carried   = 0.0;
                at[i + 1] = place;
                continue;
            }
            const double want  = carried + d / usual.mean;
            const double whole = std::max(0.0, std::round(want));
            carried            = want - whole;
            off += std::abs(carried) > 0.3 ? 1 : 0;
            carried *= 0.9;
            place += whole;
            time += d;
            places += whole;
            // Two samples at one place: the first stays.
            at[i + 1] = whole > 0.0 ? place : std::numeric_limits<double>::quiet_NaN();
        }
        grid.step = places > 0.0 ? time / places : usual.mean;
        if (static_cast<double>(off) > 0.05 * static_cast<double>(counted))
        {
            // Any other times: the values between the samples are read off the
            // line that joins them.
            grid.step = usual.mean;
            for (size_t i = 0; i < steps.size(); ++i)
                at[i + 1] = at[i] + (steps[i] < 0.0 ? NEVER_JOINED : steps[i] / grid.step);
        }
    }

    grid.sample.reserve(timed.size());
    grid.at.reserve(timed.size());
    for (size_t i = 0; i < timed.size(); ++i)
    {
        if (std::isnan(at[i]) || !std::isfinite(static_cast<double>(y[timed[i]])))
            continue;
        if (!grid.at.empty() && at[i] - grid.at.back() > PAUSE_STEPS)
            ++grid.pauses;
        grid.sample.push_back(timed[i]);
        grid.at.push_back(at[i]);
    }
    return grid;
}

// A stretch of the grid, from one sample to another.
struct GridRun
{
    size_t first{0}, last{0};   // of SampleGrid::sample
    double begin{0.0};          // the first place
    size_t length{0};           // the places
};

// The stretches with no hole longer than `longest` steps.
std::vector<GridRun> grid_runs(const SampleGrid& grid, double longest)
{
    std::vector<GridRun> runs;
    for (size_t i = 0, first = 0; i < grid.at.size(); ++i)
    {
        if (i + 1 < grid.at.size() && grid.at[i + 1] - grid.at[i] <= longest)
            continue;
        GridRun      run{first, i, std::ceil(grid.at[first] - 1e-6), 0};
        const double end = std::floor(grid.at[i] + 1e-6);
        if (end >= run.begin)
        {
            run.length = static_cast<size_t>(end - run.begin) + 1;
            runs.push_back(run);
        }
        first = i + 1;
    }
    return runs;
}

// The values at the places of `run`: those of the samples, and between two
// samples the line that joins them.  `measured` tells which are in no hole.
template <class T>
void grid_values(const SampleGrid&    grid,
                 const GridRun&       run,
                 std::span<const T>   y,
                 std::vector<double>& values,
                 std::vector<char>&   measured)
{
    values.resize(run.length);
    measured.resize(run.length);
    size_t i = run.first;
    for (size_t k = 0; k < run.length; ++k)
    {
        const double place = run.begin + static_cast<double>(k);
        while (i < run.last && grid.at[i + 1] <= place)
            ++i;
        const double a    = static_cast<double>(y[grid.sample[i]]);
        const double past = place - grid.at[i];
        if (i == run.last || past <= 0.0)
        {
            values[k]   = a;
            measured[k] = 1;
            continue;
        }
        const double b    = static_cast<double>(y[grid.sample[i + 1]]);
        const double hole = grid.at[i + 1] - grid.at[i];
        values[k]         = a + (b - a) * (past / hole);
        measured[k]       = hole < 2.0 ? 1 : 0;
    }
}

template <class LogFn>
void apply_positive_log(std::span<const double> x_in,
                        std::span<const double> y_in,
                        std::vector<double>&    x_out,
                        std::vector<double>&    y_out,
                        LogFn                   log_fn)
{
    // Every sample stays; a value <= 0 has no logarithm and becomes NaN, a
    // gap in the line.  Dropping it let the line join its neighbours across
    // the hole with nothing to show that samples were missing (S5-22).
    const size_t n = std::min(x_in.size(), y_in.size());
    x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
    y_out.resize(n);
    for (size_t i = 0; i < n; ++i)
        y_out[i] = y_in[i] > 0.0 ? log_fn(y_in[i]) : std::numeric_limits<double>::quiet_NaN();
}

template <class Fn>
void apply_elementwise_y(std::span<const double> x_in,
                         std::span<const double> y_in,
                         std::vector<double>&    x_out,
                         std::vector<double>&    y_out,
                         Fn                      fn)
{
    const size_t n = std::min(x_in.size(), y_in.size());
    x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
    y_out.resize(n);
    for (size_t i = 0; i < n; ++i)
        y_out[i] = fn(y_in[i]);
}

}   // namespace

// ─── DataTransform construction ─────────────────────────────────────────────

DataTransform::DataTransform(TransformType type, const TransformParams& params)
    : type_(type), name_(transform_type_name(type)), params_(params)
{
}

DataTransform::DataTransform(const std::string& name, CustomFunc func)
    : type_(TransformType::Custom), name_(name)
{
    if (func)
    {
        custom_kind_  = CustomKind::Scalar;
        custom_       = std::make_shared<CustomState>();
        custom_->func = std::move(func);
    }
}

DataTransform::DataTransform(const std::string& name, CustomXYFunc func)
    : type_(TransformType::Custom), name_(name)
{
    if (func)
    {
        custom_kind_     = CustomKind::XY;
        custom_          = std::make_shared<CustomState>();
        custom_->xy_func = std::move(func);
    }
}

DataTransform::DataTransform(const std::string&           name,
                             std::shared_ptr<CustomState> state,
                             CustomKind                   kind)
    : type_(TransformType::Custom), name_(name), custom_kind_(state ? kind : CustomKind::None),
      custom_(std::move(state))
{
}

bool DataTransform::is_available() const
{
    if (!custom_)
        return true;
    return custom_->alive.load(std::memory_order_acquire)
           && custom_->enabled.load(std::memory_order_acquire);
}

void DataTransform::set_custom_enabled(bool enabled) const
{
    if (custom_)
        custom_->enabled.store(enabled, std::memory_order_release);
}

void DataTransform::revoke_custom() const
{
    if (!custom_)
        return;
    CustomFunc   func;
    CustomXYFunc xy_func;
    {
        // Waits for calls in flight on other threads.
        std::unique_lock lock(custom_->mutex);
        custom_->alive.store(false, std::memory_order_release);
        func             = std::move(custom_->func);
        xy_func          = std::move(custom_->xy_func);
        custom_->func    = nullptr;
        custom_->xy_func = nullptr;
    }
    // The callables are destroyed here, while their owner is still loaded.
}

// ─── Apply ──────────────────────────────────────────────────────────────────

void DataTransform::apply_y(std::span<const float> x_in,
                            std::span<const float> y_in,
                            std::vector<float>&    x_out,
                            std::vector<float>&    y_out) const
{
    const std::vector<double> x(x_in.begin(), x_in.end());
    const std::vector<double> y(y_in.begin(), y_in.end());
    std::vector<double>       rx;
    std::vector<double>       ry;
    apply_y(x, y, rx, ry);
    const auto narrow = [](const std::vector<double>& from, std::vector<float>& to)
    {
        to.resize(from.size());
        std::transform(from.begin(),
                       from.end(),
                       to.begin(),
                       [](double v) { return static_cast<float>(v); });
    };
    narrow(rx, x_out);
    narrow(ry, y_out);
}

template <typename Fn>
bool DataTransform::run_custom(Fn&& fn) const
{
    if (plugin_guard_invoke(name_.c_str(), std::forward<Fn>(fn)) == PluginCallResult::Success)
        return true;
    custom_->enabled.store(false, std::memory_order_release);
    return false;
}

void DataTransform::apply_y(std::span<const double> x_in,
                            std::span<const double> y_in,
                            std::vector<double>&    x_out,
                            std::vector<double>&    y_out) const
{
    switch (type_)
    {
        case TransformType::Identity:
            apply_identity(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Log10:
            apply_log10(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Ln:
            apply_ln(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Abs:
            apply_abs(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Negate:
            apply_negate(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Normalize:
            apply_normalize(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Standardize:
            apply_standardize(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Derivative:
            apply_derivative(x_in, y_in, x_out, y_out);
            break;
        case TransformType::CumulativeSum:
            apply_cumulative_sum(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Diff:
            apply_diff(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Scale:
            apply_scale(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Offset:
            apply_offset(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Clamp:
            apply_clamp(x_in, y_in, x_out, y_out);
            break;
        case TransformType::FFT:
            apply_fft(x_in, y_in, x_out, y_out);
            break;
        case TransformType::Custom:
        {
            // Held for the whole call so revoke_custom() cannot drop (and the
            // owner cannot unload) the callback while it runs.
            std::shared_lock<std::shared_mutex> lock;
            if (custom_)
                lock = std::shared_lock(custom_->mutex);
            if (!is_available())
            {
                apply_identity(x_in, y_in, x_out, y_out);
            }
            else if (custom_ && custom_->xy_func)
            {
                // Its interface has floats.
                const std::vector<float> x(x_in.begin(), x_in.end());
                const std::vector<float> y(y_in.begin(), y_in.end());
                std::vector<float>       rx;
                std::vector<float>       ry;
                if (!run_custom([&]() { custom_->xy_func(x, y, rx, ry); }))
                {
                    apply_identity(x_in, y_in, x_out, y_out);
                    break;
                }
                // x left as it was: not rounded either.
                const bool same_x =
                    rx.size() <= x.size()
                    && std::equal(rx.begin(),
                                  rx.end(),
                                  x.begin(),
                                  [](float l, float r)
                                  { return l == r || (std::isnan(l) && std::isnan(r)); });
                if (same_x)
                    x_out.assign(x_in.begin(),
                                 x_in.begin() + static_cast<std::ptrdiff_t>(rx.size()));
                else
                    x_out.assign(rx.begin(), rx.end());
                y_out.assign(ry.begin(), ry.end());
            }
            else if (custom_ && custom_->func)
            {
                const size_t n = std::min(x_in.size(), y_in.size());
                x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
                y_out.resize(n);
                const auto each = [&]()
                {
                    for (size_t i = 0; i < n; ++i)
                        y_out[i] = custom_->exact ? custom_->exact(y_in[i])
                                                  : custom_->func(static_cast<float>(y_in[i]));
                };
                if (!run_custom(each))
                    apply_identity(x_in, y_in, x_out, y_out);
            }
            else
            {
                apply_identity(x_in, y_in, x_out, y_out);
            }
            break;
        }
    }
}

float DataTransform::apply_scalar(float value) const
{
    if (!is_elementwise())
        return std::numeric_limits<float>::quiet_NaN();

    switch (type_)
    {
        case TransformType::Identity:
            return value;
        case TransformType::Log10:
            return (value > 0.0f) ? std::log10(value) : std::numeric_limits<float>::quiet_NaN();
        case TransformType::Ln:
            return (value > 0.0f) ? std::log(value) : std::numeric_limits<float>::quiet_NaN();
        case TransformType::Abs:
            return std::abs(value);
        case TransformType::Negate:
            return -value;
        case TransformType::Scale:
            return static_cast<float>(value * params_.scale_factor);
        case TransformType::Offset:
            return static_cast<float>(value + params_.offset_value);
        case TransformType::Clamp:
            return static_cast<float>(
                std::clamp(static_cast<double>(value), params_.clamp_min, params_.clamp_max));
        case TransformType::Custom:
        {
            if (!custom_)
                return value;
            std::shared_lock lock(custom_->mutex);
            float            result = value;   // unavailable or failed: identity
            if (is_available() && custom_->func
                && !run_custom([&]() { result = custom_->func(value); }))
                return value;
            return result;
        }
        default:
            return std::numeric_limits<float>::quiet_NaN();
    }
}

bool DataTransform::is_elementwise() const
{
    switch (type_)
    {
        case TransformType::Identity:
        case TransformType::Log10:
        case TransformType::Ln:
        case TransformType::Abs:
        case TransformType::Negate:
        case TransformType::Scale:
        case TransformType::Offset:
        case TransformType::Clamp:
            return true;
        case TransformType::Custom:
            return custom_kind_ == CustomKind::Scalar;
        default:
            return false;
    }
}

bool DataTransform::changes_length() const
{
    switch (type_)
    {
        case TransformType::Derivative:
        case TransformType::Diff:
        case TransformType::FFT:   // output is N/2+1 frequency bins (left-sided)
            return true;
        case TransformType::Custom:
            return custom_kind_ == CustomKind::XY;
        default:
            return false;
    }
}

std::string DataTransform::description() const
{
    switch (type_)
    {
        case TransformType::Identity:
            return "Identity (no change)";
        case TransformType::Log10:
            return "Log10(y)";
        case TransformType::Ln:
            return "Ln(y)";
        case TransformType::Abs:
            return "|y|";
        case TransformType::Negate:
            return "-y";
        case TransformType::Normalize:
            return "Normalize to [0, 1]";
        case TransformType::Standardize:
            return "Standardize (z-score)";
        case TransformType::Derivative:
            return "dy/dx";
        case TransformType::CumulativeSum:
            return "Cumulative sum";
        case TransformType::Diff:
            return "First difference";
        case TransformType::Scale:
            return std::format("y * {}", params_.scale_factor);
        case TransformType::Offset:
            return params_.offset_value < 0.0 ? std::format("y - {}", -params_.offset_value)
                                              : std::format("y + {}", params_.offset_value);
        case TransformType::Clamp:
            return std::format("Clamp [{}, {}]", params_.clamp_min, params_.clamp_max);
        case TransformType::FFT:
        {
            std::ostringstream ss;
            ss << "FFT magnitude";
            if (params_.fft_db)
                ss << " (dB)";
            return ss.str();
        }
        case TransformType::Custom:
            return is_available() ? "Custom: " + name_ : "Custom: " + name_ + " (unavailable)";
    }
    return "Unknown";
}

// ─── Built-in transform implementations ─────────────────────────────────────

void DataTransform::apply_identity(std::span<const double> x_in,
                                   std::span<const double> y_in,
                                   std::vector<double>&    x_out,
                                   std::vector<double>&    y_out) const
{
    const size_t n = std::min(x_in.size(), y_in.size());
    x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
    y_out.assign(y_in.begin(), y_in.begin() + static_cast<std::ptrdiff_t>(n));
}

void DataTransform::apply_log10(std::span<const double> x_in,
                                std::span<const double> y_in,
                                std::vector<double>&    x_out,
                                std::vector<double>&    y_out) const
{
    apply_positive_log(x_in, y_in, x_out, y_out, [](double v) { return std::log10(v); });
}

void DataTransform::apply_ln(std::span<const double> x_in,
                             std::span<const double> y_in,
                             std::vector<double>&    x_out,
                             std::vector<double>&    y_out) const
{
    apply_positive_log(x_in, y_in, x_out, y_out, [](double v) { return std::log(v); });
}

void DataTransform::apply_abs(std::span<const double> x_in,
                              std::span<const double> y_in,
                              std::vector<double>&    x_out,
                              std::vector<double>&    y_out) const
{
    apply_elementwise_y(x_in, y_in, x_out, y_out, [](double v) { return std::abs(v); });
}

void DataTransform::apply_negate(std::span<const double> x_in,
                                 std::span<const double> y_in,
                                 std::vector<double>&    x_out,
                                 std::vector<double>&    y_out) const
{
    apply_elementwise_y(x_in, y_in, x_out, y_out, [](double v) { return -v; });
}

void DataTransform::apply_normalize(std::span<const double> x_in,
                                    std::span<const double> y_in,
                                    std::vector<double>&    x_out,
                                    std::vector<double>&    y_out) const
{
    const size_t n = std::min(x_in.size(), y_in.size());
    x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
    y_out.resize(n);

    if (n == 0)
        return;

    // Range over finite samples only: NaN gaps and +/-Inf must not poison every output.
    double ymin       = std::numeric_limits<double>::infinity();
    double ymax       = -std::numeric_limits<double>::infinity();
    bool   any_finite = false;
    for (size_t i = 0; i < n; ++i)
    {
        const double v = y_in[i];
        if (!std::isfinite(v))
            continue;
        any_finite = true;
        ymin       = std::min(ymin, v);
        ymax       = std::max(ymax, v);
    }

    if (!any_finite)
    {
        std::copy(y_in.begin(), y_in.begin() + static_cast<std::ptrdiff_t>(n), y_out.begin());
        return;
    }

    // Range in double so that e.g. [-3e38, 3e38] does not overflow.
    const double range = ymax - ymin;
    for (size_t i = 0; i < n; ++i)
    {
        const double v = y_in[i];
        if (!std::isfinite(v))
        {
            // Pass non-finite samples through (NaN stays a gap, +/-Inf keeps its sign).
            y_out[i] = v;
        }
        else if (range == 0.0)
        {
            // All finite values are the same — map to 0.5
            y_out[i] = 0.5;
        }
        else
        {
            y_out[i] = (v - ymin) / range;
        }
    }
}

void DataTransform::apply_standardize(std::span<const double> x_in,
                                      std::span<const double> y_in,
                                      std::vector<double>&    x_out,
                                      std::vector<double>&    y_out) const
{
    const size_t n = std::min(x_in.size(), y_in.size());
    x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
    y_out.resize(n);

    if (n == 0)
        return;

    // Mean / stddev over finite samples only; non-finite samples pass through unchanged.
    double sum   = 0.0;
    size_t count = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(y_in[i]))
            continue;
        sum += y_in[i];
        ++count;
    }

    if (count == 0)
    {
        std::copy(y_in.begin(), y_in.begin() + static_cast<std::ptrdiff_t>(n), y_out.begin());
        return;
    }

    const double mean = sum / static_cast<double>(count);

    double var_sum = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(y_in[i]))
            continue;
        double d = y_in[i] - mean;
        var_sum += d * d;
    }
    const double stddev = std::sqrt(var_sum / static_cast<double>(count));

    for (size_t i = 0; i < n; ++i)
    {
        const double v = y_in[i];
        if (!std::isfinite(v))
            y_out[i] = v;
        else if (stddev == 0.0 || !std::isfinite(stddev))
            y_out[i] = 0.0;
        else
            y_out[i] = (v - mean) / stddev;
    }
}

void DataTransform::apply_derivative(std::span<const double> x_in,
                                     std::span<const double> y_in,
                                     std::vector<double>&    x_out,
                                     std::vector<double>&    y_out) const
{
    const size_t n = std::min(x_in.size(), y_in.size());
    if (n < 2)
    {
        x_out.clear();
        y_out.clear();
        return;
    }

    // The slope of each step between neighbouring samples, (y[i+1] - y[i]) /
    // (x[i+1] - x[i]), placed at the step's midpoint x: n - 1 points.  This is
    // numpy's diff(y) / diff(x) at the midpoints.  Of samples with one x the
    // first counts, as in deriv(): the slope to the next x holds all that
    // happened since.
    x_out.clear();
    y_out.clear();
    x_out.reserve(n - 1);
    y_out.reserve(n - 1);
    size_t from = 0;
    for (size_t i = 1; i < n; ++i)
    {
        const double dx = x_in[i] - x_in[from];
        if (dx == 0.0)
        {
            if (!std::isfinite(y_in[from]))
                from = i;
            continue;
        }
        x_out.push_back((x_in[from] + x_in[i]) * 0.5);
        y_out.push_back((y_in[i] - y_in[from]) / dx);
        from = i;
    }
}

void DataTransform::apply_cumulative_sum(std::span<const double> x_in,
                                         std::span<const double> y_in,
                                         std::vector<double>&    x_out,
                                         std::vector<double>&    y_out) const
{
    const size_t n = std::min(x_in.size(), y_in.size());
    x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
    y_out.resize(n);

    if (n == 0)
        return;

    double running = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(y_in[i]))
        {
            y_out[i] = std::numeric_limits<double>::quiet_NaN();
            continue;
        }
        running += y_in[i];
        y_out[i] = running;
    }
}

void DataTransform::apply_diff(std::span<const double> x_in,
                               std::span<const double> y_in,
                               std::vector<double>&    x_out,
                               std::vector<double>&    y_out) const
{
    const size_t n = std::min(x_in.size(), y_in.size());
    if (n < 2)
    {
        x_out.clear();
        y_out.clear();
        return;
    }

    const size_t out_n = n - 1;
    x_out.resize(out_n);
    y_out.resize(out_n);

    for (size_t i = 0; i < out_n; ++i)
    {
        x_out[i] = x_in[i + 1];
        y_out[i] = y_in[i + 1] - y_in[i];
    }
}

void DataTransform::apply_scale(std::span<const double> x_in,
                                std::span<const double> y_in,
                                std::vector<double>&    x_out,
                                std::vector<double>&    y_out) const
{
    const double s = params_.scale_factor;
    apply_elementwise_y(x_in, y_in, x_out, y_out, [s](double v) { return v * s; });
}

void DataTransform::apply_offset(std::span<const double> x_in,
                                 std::span<const double> y_in,
                                 std::vector<double>&    x_out,
                                 std::vector<double>&    y_out) const
{
    const double o = params_.offset_value;
    apply_elementwise_y(x_in, y_in, x_out, y_out, [o](double v) { return v + o; });
}

void DataTransform::apply_clamp(std::span<const double> x_in,
                                std::span<const double> y_in,
                                std::vector<double>&    x_out,
                                std::vector<double>&    y_out) const
{
    const double lo = params_.clamp_min;
    const double hi = params_.clamp_max;
    apply_elementwise_y(x_in,
                        y_in,
                        x_out,
                        y_out,
                        [lo, hi](double v) { return std::clamp(v, lo, hi); });
}

// ─── FFT (left-sided magnitude spectrum) ────────────────────────────────────
//
// Computes the one-sided (left-sided) FFT of the input signal:
//   - Zero-pads input to the next power of two
//   - Applies Cooley-Tukey radix-2 DIT FFT
//   - Outputs N/2+1 frequency bins (DC to Nyquist)
//   - X-axis: frequency in Hz (using params_.fft_sample_rate)
//   - Y-axis: magnitude (or dB if params_.fft_db is true)
//   - Magnitudes are normalized by 2/n (except DC and Nyquist which are 1/n), where n is
//     the real (unpadded) sample count

void DataTransform::apply_fft(std::span<const double> x_in,
                              std::span<const double> y_in,
                              std::vector<double>&    x_out,
                              std::vector<double>&    y_out) const
{
    // Samples that are not evenly spaced are put on an even grid; where the
    // times pause, the samples before and after follow each other.
    double              step = 0.0;
    std::vector<double> evened;
    if (!(params_.fft_sample_rate > 0.0 && std::isfinite(params_.fft_sample_rate)))
    {
        const SampleGrid grid = sample_grid(x_in, y_in);
        step                  = grid.step;
        if (step > 0.0 && !grid.even)
        {
            std::vector<double> values;
            std::vector<char>   measured;
            for (const GridRun& run : grid_runs(grid, PAUSE_STEPS))
            {
                grid_values(grid, run, y_in, values, measured);
                evened.insert(evened.end(), values.begin(), values.end());
            }
            y_in = evened;
        }
    }

    const size_t n = y_in.size();
    if (n == 0)
    {
        x_out.clear();
        y_out.clear();
        return;
    }

    // Sanitize non-finite samples and optionally subtract finite mean (DC) and apply Hann window.
    double finite_sum   = 0.0;
    size_t finite_count = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (std::isfinite(y_in[i]))
        {
            finite_sum += y_in[i];
            ++finite_count;
        }
    }
    const double mean_y =
        (finite_count > 0) ? (finite_sum / static_cast<double>(finite_count)) : 0.0;

    // Zero-pad to next power of two
    const size_t N = next_power_of_two(n);

    // Fill complex buffer (real signal, zero imaginary)
    std::vector<std::complex<double>> buf(N, {0.0, 0.0});
    double                            window_sum = 0.0;
    const double                      denom_w    = (n > 1) ? static_cast<double>(n - 1) : 1.0;
    for (size_t i = 0; i < n; ++i)
    {
        double sample = std::isfinite(y_in[i]) ? y_in[i] : mean_y;
        if (params_.fft_remove_dc)
            sample -= mean_y;
        double w = 1.0;
        if (params_.fft_hann_window && n > 1)
            w = 0.5 * (1.0 - std::cos(2.0 * M_PI * static_cast<double>(i) / denom_w));
        window_sum += w;
        buf[i] = {sample * w, 0.0};
    }

    // In-place FFT
    fft_radix2(buf);

    // Left-sided: output bins 0..N/2 (DC to Nyquist inclusive)
    const size_t out_n = N / 2 + 1;
    // Normalize by the coherent window sum (equals n for rectangular window;
    // compensates for Hann window's 0.5 coherent gain).
    const double inv_n = 1.0 / (window_sum > 0.0 ? window_sum : static_cast<double>(n));

    // Calculate sampling rate: use explicit parameter if provided, otherwise infer in double
    double sample_rate = 1.0;   // default fallback
    if (params_.fft_sample_rate > 0.0 && std::isfinite(params_.fft_sample_rate))
    {
        sample_rate = static_cast<double>(params_.fft_sample_rate);
    }
    else if (step > 0.0)
    {
        sample_rate = 1.0 / step;
    }

    const double freq_step = sample_rate / static_cast<double>(N);

    x_out.resize(out_n);
    y_out.resize(out_n);

    for (size_t i = 0; i < out_n; ++i)
    {
        x_out[i] = static_cast<double>(i) * freq_step;

        double mag = std::abs(buf[i]) * inv_n;
        // Double the magnitude for non-DC, non-Nyquist bins (energy from negative freqs)
        if (i > 0 && i < N / 2)
        {
            mag *= 2.0;
        }

        if (params_.fft_db)
        {
            // Convert to dB: 20*log10(mag), floor at -200 dB
            y_out[i] = mag > 0.0 ? std::max(20.0 * std::log10(mag), -200.0) : -200.0;
        }
        else
        {
            y_out[i] = mag;
        }
    }
}

// ─── TransformPipeline ──────────────────────────────────────────────────────

void TransformPipeline::push_back(const DataTransform& transform)
{
    steps_.push_back({transform, true});
}

void TransformPipeline::push_back(DataTransform&& transform)
{
    steps_.push_back({std::move(transform), true});
}

void TransformPipeline::insert(size_t index, const DataTransform& transform)
{
    if (index > steps_.size())
        index = steps_.size();
    steps_.insert(steps_.begin() + static_cast<std::ptrdiff_t>(index), {transform, true});
}

void TransformPipeline::remove(size_t index)
{
    if (index < steps_.size())
    {
        steps_.erase(steps_.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

void TransformPipeline::clear()
{
    steps_.clear();
}

void TransformPipeline::move_step(size_t from, size_t to)
{
    if (from >= steps_.size() || to >= steps_.size() || from == to)
        return;
    auto step = std::move(steps_[from]);
    steps_.erase(steps_.begin() + static_cast<std::ptrdiff_t>(from));
    steps_.insert(steps_.begin() + static_cast<std::ptrdiff_t>(to), std::move(step));
}

void TransformPipeline::set_enabled(size_t index, bool enabled)
{
    if (index < steps_.size())
    {
        steps_[index].enabled = enabled;
    }
}

bool TransformPipeline::is_enabled(size_t index) const
{
    if (index < steps_.size())
        return steps_[index].enabled;
    return false;
}

void TransformPipeline::apply(std::span<const float> x_in,
                              std::span<const float> y_in,
                              std::vector<float>&    x_out,
                              std::vector<float>&    y_out) const
{
    if (is_identity())
    {
        const size_t n = std::min(x_in.size(), y_in.size());
        x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
        y_out.assign(y_in.begin(), y_in.begin() + static_cast<std::ptrdiff_t>(n));
        return;
    }

    // Apply first enabled step
    std::vector<float> tmp_x1;
    std::vector<float> tmp_y1;
    std::vector<float> tmp_x2;
    std::vector<float> tmp_y2;
    bool               first_step = true;

    for (const auto& step : steps_)
    {
        if (!step.enabled)
            continue;

        if (first_step)
        {
            step.transform.apply_y(x_in, y_in, tmp_x1, tmp_y1);
            first_step = false;
        }
        else
        {
            // Ping-pong between buffers
            step.transform.apply_y(tmp_x1, tmp_y1, tmp_x2, tmp_y2);
            std::swap(tmp_x1, tmp_x2);
            std::swap(tmp_y1, tmp_y2);
        }
    }

    if (first_step)
    {
        // No enabled steps — identity
        const size_t n = std::min(x_in.size(), y_in.size());
        x_out.assign(x_in.begin(), x_in.begin() + static_cast<std::ptrdiff_t>(n));
        y_out.assign(y_in.begin(), y_in.begin() + static_cast<std::ptrdiff_t>(n));
    }
    else
    {
        x_out = std::move(tmp_x1);
        y_out = std::move(tmp_y1);
    }
}

std::string TransformPipeline::description() const
{
    if (steps_.empty())
        return "Empty pipeline";

    std::ostringstream ss;
    bool               first = true;
    for (const auto& step : steps_)
    {
        if (!step.enabled)
            continue;
        if (!first)
            ss << " → ";
        first = false;
        ss << step.transform.description();
    }
    return first ? "All steps disabled" : ss.str();
}

bool TransformPipeline::is_identity() const
{
    if (steps_.empty())
        return true;
    for (const auto& step : steps_)
    {
        if (step.enabled && step.transform.type() != TransformType::Identity
            && step.transform.is_available())
        {
            return false;
        }
    }
    return true;
}

bool TransformPipeline::is_available() const
{
    for (const auto& step : steps_)
    {
        if (step.enabled && !step.transform.is_available())
            return false;
    }
    return true;
}

// ─── TransformRegistry ──────────────────────────────────────────────────────

TransformRegistry::TransformRegistry() : make_state_(&TransformRegistry::make_custom_state)
{
    register_builtins();
}

std::shared_ptr<DataTransform::CustomState> TransformRegistry::make_custom_state()
{
    return std::make_shared<DataTransform::CustomState>();
}

TransformRegistry& TransformRegistry::instance()
{
    static TransformRegistry inst;
    return inst;
}

void TransformRegistry::register_transform(const std::string&        name,
                                           DataTransform::CustomFunc func,
                                           const std::string&        desc,
                                           const void*               owner)
{
    DataTransform added(name, DataTransform::CustomFunc{});
    if (func)
    {
        auto state  = make_state_();   // host-side allocation, see make_state_
        state->func = std::move(func);
        added       = DataTransform(name, std::move(state), DataTransform::CustomKind::Scalar);
    }
    DataTransform replaced;
    {
        std::lock_guard lock(mutex_);
        auto            it = custom_transforms_.find(name);
        if (it != custom_transforms_.end() && it->second.owner)
            replaced = std::move(it->second.transform);
        custom_transforms_[name] = {std::move(added), desc, owner};
    }
    replaced.revoke_custom();
}

void TransformRegistry::register_xy_transform(const std::string&          name,
                                              DataTransform::CustomXYFunc func,
                                              const std::string&          desc,
                                              const void*                 owner)
{
    DataTransform added(name, DataTransform::CustomXYFunc{});
    if (func)
    {
        auto state     = make_state_();   // host-side allocation, see make_state_
        state->xy_func = std::move(func);
        added          = DataTransform(name, std::move(state), DataTransform::CustomKind::XY);
    }
    DataTransform replaced;
    {
        std::lock_guard lock(mutex_);
        auto            it = custom_transforms_.find(name);
        if (it != custom_transforms_.end() && it->second.owner)
            replaced = std::move(it->second.transform);
        custom_transforms_[name] = {std::move(added), desc, owner};
    }
    replaced.revoke_custom();
}

// Revocation happens outside mutex_: it waits for calls in flight, and a
// plugin callback may itself use the registry.

bool TransformRegistry::unregister_transform(const std::string& name)
{
    DataTransform removed;
    {
        std::lock_guard lock(mutex_);
        auto            it = custom_transforms_.find(name);
        if (it == custom_transforms_.end())
            return false;
        if (it->second.owner)
            removed = std::move(it->second.transform);
        custom_transforms_.erase(it);
    }
    removed.revoke_custom();
    return true;
}

size_t TransformRegistry::unregister_owner(const void* owner)
{
    if (!owner)
        return 0;
    std::vector<DataTransform> removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = custom_transforms_.begin(); it != custom_transforms_.end();)
        {
            if (it->second.owner == owner)
            {
                removed.push_back(std::move(it->second.transform));
                it = custom_transforms_.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    // Every copy shares the revoked state: get_transform() results, pipeline
    // steps and saved-pipeline steps stop calling into the owner.
    for (const auto& t : removed)
        t.revoke_custom();
    return removed.size();
}

void TransformRegistry::set_owner_enabled(const void* owner, bool enabled)
{
    if (!owner)
        return;
    std::lock_guard lock(mutex_);
    for (auto& [name, entry] : custom_transforms_)
    {
        if (entry.owner == owner)
        {
            entry.enabled = enabled;
            entry.transform.set_custom_enabled(enabled);
        }
    }
}

size_t TransformRegistry::count_owned(const void* owner) const
{
    if (!owner)
        return 0;
    std::lock_guard lock(mutex_);
    size_t          n = 0;
    for (const auto& [name, entry] : custom_transforms_)
    {
        if (entry.owner == owner)
            ++n;
    }
    return n;
}

bool TransformRegistry::get_transform(const std::string& name, DataTransform& out) const
{
    std::lock_guard lock(mutex_);

    // Check custom transforms first
    auto it = custom_transforms_.find(name);
    // (Transforms of a disabled plugin and failed ones are skipped.)
    if (it != custom_transforms_.end() && it->second.enabled && it->second.transform.is_available())
    {
        out = it->second.transform;
        return true;
    }

    // Resolve built-in type names
    static const std::unordered_map<std::string, TransformType> builtin_map = {
        {"Identity", TransformType::Identity},
        {"Log10", TransformType::Log10},
        {"Ln", TransformType::Ln},
        {"Abs", TransformType::Abs},
        {"Negate", TransformType::Negate},
        {"Normalize", TransformType::Normalize},
        {"Standardize", TransformType::Standardize},
        {"Derivative", TransformType::Derivative},
        {"CumulativeSum", TransformType::CumulativeSum},
        {"Diff", TransformType::Diff},
        {"Scale", TransformType::Scale},
        {"Offset", TransformType::Offset},
        {"Clamp", TransformType::Clamp},
        {"FFT", TransformType::FFT},
    };
    auto bit = builtin_map.find(name);
    if (bit != builtin_map.end())
    {
        out = create(bit->second);
        return true;
    }

    return false;
}

std::vector<std::string> TransformRegistry::available_transforms() const
{
    std::lock_guard          lock(mutex_);
    std::vector<std::string> names;

    // Built-in transforms
    names.emplace_back("Identity");
    names.emplace_back("Log10");
    names.emplace_back("Ln");
    names.emplace_back("Abs");
    names.emplace_back("Negate");
    names.emplace_back("Normalize");
    names.emplace_back("Standardize");
    names.emplace_back("Derivative");
    names.emplace_back("CumulativeSum");
    names.emplace_back("Diff");
    names.emplace_back("Scale");
    names.emplace_back("Offset");
    names.emplace_back("Clamp");
    names.emplace_back("FFT");

    // Custom transforms
    for (const auto& [k, entry] : custom_transforms_)
    {
        if (entry.enabled && entry.transform.is_available())
            names.push_back(k);
    }

    return names;
}

std::string TransformRegistry::custom_description(const std::string& name) const
{
    std::lock_guard lock(mutex_);
    const auto      it = custom_transforms_.find(name);
    return it != custom_transforms_.end() ? it->second.description : std::string();
}

void TransformRegistry::save_pipeline(const std::string& name, const TransformPipeline& pipeline)
{
    std::lock_guard lock(mutex_);
    saved_pipelines_[name] = pipeline;
}

bool TransformRegistry::load_pipeline(const std::string& name, TransformPipeline& out) const
{
    std::lock_guard lock(mutex_);
    auto            it = saved_pipelines_.find(name);
    if (it == saved_pipelines_.end())
        return false;

    TransformPipeline result = it->second;
    for (size_t i = 0; i < result.step_count(); ++i)
    {
        const DataTransform& step = result.step(i);
        if (step.is_available())
            continue;
        // Rebind a step whose registration is gone to the transform now
        // registered under its name (a disabled one stays unavailable).
        auto cit = custom_transforms_.find(step.name());
        if (cit != custom_transforms_.end() && cit->second.enabled
            && cit->second.transform.is_available() && !cit->second.transform.same_custom(step))
        {
            const TransformParams params    = step.params();
            result.step_mut(i)              = cit->second.transform;
            result.step_mut(i).params_mut() = params;
            continue;
        }
        if (result.is_enabled(i))
            return false;
    }
    out = std::move(result);
    return true;
}

std::vector<std::string> TransformRegistry::saved_pipelines() const
{
    std::lock_guard          lock(mutex_);
    std::vector<std::string> names;
    names.reserve(saved_pipelines_.size());
    for (const auto& [k, _] : saved_pipelines_)
    {
        names.push_back(k);
    }
    std::sort(names.begin(), names.end());
    return names;
}

bool TransformRegistry::remove_pipeline(const std::string& name)
{
    std::lock_guard lock(mutex_);
    return saved_pipelines_.erase(name) > 0;
}

DataTransform TransformRegistry::create(TransformType type, const TransformParams& params)
{
    return DataTransform(type, params);
}

void TransformRegistry::register_builtins()
{
    // Built-in convenience transforms registered as custom entries
    // so they can be looked up by name
    const auto add = [this](const char* name, double (*fn)(double), const char* desc)
    {
        register_transform(name, [fn](float v) { return static_cast<float>(fn(v)); }, desc);
        custom_transforms_[name].transform.custom_->exact = fn;
    };
    static constexpr double NONE = std::numeric_limits<double>::quiet_NaN();
    add("square", [](double v) { return v * v; }, "y²");
    add("sqrt", [](double v) { return v >= 0.0 ? std::sqrt(v) : NONE; }, "√y");
    add("reciprocal", [](double v) { return v != 0.0 ? 1.0 / v : NONE; }, "1/y");
    add("exp", [](double v) { return std::exp(v); }, "e^y");
    add("sin", [](double v) { return std::sin(v); }, "sin(y)");
    add("cos", [](double v) { return std::cos(v); }, "cos(y)");
}

// ─── Free functions ─────────────────────────────────────────────────────────

std::vector<float> transform_y(std::span<const float> y,
                               TransformType          type,
                               const TransformParams& params)
{
    DataTransform t(type, params);
    // Create dummy x data [0, 1, 2, ...]
    std::vector<float> x_in(y.size());
    std::iota(x_in.begin(), x_in.end(), 0.0f);

    std::vector<float> x_out;
    std::vector<float> y_out;
    t.apply_y(x_in, y, x_out, y_out);
    return y_out;
}

void transform_xy(std::span<const float> x_in,
                  std::span<const float> y_in,
                  std::vector<float>&    x_out,
                  std::vector<float>&    y_out,
                  TransformType          type,
                  const TransformParams& params)
{
    DataTransform t(type, params);
    t.apply_y(x_in, y_in, x_out, y_out);
}

const char* transform_type_name(TransformType type)
{
    switch (type)
    {
        case TransformType::Identity:
            return "Identity";
        case TransformType::Log10:
            return "Log10";
        case TransformType::Ln:
            return "Ln";
        case TransformType::Abs:
            return "Abs";
        case TransformType::Negate:
            return "Negate";
        case TransformType::Normalize:
            return "Normalize";
        case TransformType::Standardize:
            return "Standardize";
        case TransformType::Derivative:
            return "Derivative";
        case TransformType::CumulativeSum:
            return "CumulativeSum";
        case TransformType::Diff:
            return "Diff";
        case TransformType::Scale:
            return "Scale";
        case TransformType::Offset:
            return "Offset";
        case TransformType::Clamp:
            return "Clamp";
        case TransformType::FFT:
            return "FFT";
        case TransformType::Custom:
            return "Custom";
    }
    return "Unknown";
}

// ─── Spectral estimation (Welch PSD, spectrogram) ───────────────────────────

namespace
{

struct SpectralPlan
{
    SampleGrid           grid;
    std::vector<GridRun> runs;   // long enough for a segment
    double               fs{0.0};
    size_t               seg{0};
    size_t               nfft{0};
    size_t               step{1};
    size_t               count{0};   // segments, at most
    std::vector<double>  window;
    SpectralDetrend      detrend{SpectralDetrend::Mean};
    std::string          error;
};

// The stretches that segments of `seg` samples are taken from.  A segment
// reaches over a hole of up to a quarter of its length.
std::vector<GridRun> segment_runs(const SampleGrid& grid, size_t seg)
{
    std::vector<GridRun> runs =
        grid_runs(grid, std::max(PAUSE_STEPS, 0.25 * static_cast<double>(seg)));
    double places = 0.0;
    for (const GridRun& run : runs)
        places += static_cast<double>(run.length);
    // Mostly holes: do not fill them.
    if (places > 8.0 * static_cast<double>(grid.at.size()))
        runs = grid_runs(grid, PAUSE_STEPS);
    std::erase_if(runs, [&](const GridRun& run) { return run.length < seg; });
    return runs;
}

SpectralPlan make_spectral_plan(std::span<const double> t,
                                std::span<const float>  y,
                                size_t                  nperseg,
                                double                  overlap,
                                SpectralWindow          window,
                                bool                    may_shorten)
{
    SpectralPlan plan;
    if (t.size() != y.size())
    {
        plan.error = "time and value arrays differ in length";
        return plan;
    }
    if (nperseg < kMinSpectralSegment)
    {
        plan.error = "segment length must be at least " + std::to_string(kMinSpectralSegment);
        return plan;
    }
    if (y.size() < nperseg)
    {
        plan.error = "signal has " + std::to_string(y.size()) + " samples, fewer than the "
                     + std::to_string(nperseg) + " of one segment";
        return plan;
    }

    plan.grid = sample_grid(t, y);
    if (!(plan.grid.step > 0.0))
    {
        plan.error = "timestamps are not increasing";
        return plan;
    }
    plan.fs   = 1.0 / plan.grid.step;
    plan.runs = segment_runs(plan.grid, nperseg);
    if (may_shorten)
    {
        // Pauses can leave no room for the length asked for: the longest one
        // that has room in three quarters of the samples, else the one with
        // room in most of them.
        const auto room = [](const std::vector<GridRun>& runs)
        {
            size_t samples = 0;
            for (const GridRun& run : runs)
                samples += run.last - run.first + 1;
            return samples;
        };
        const size_t enough = plan.grid.at.size() - plan.grid.at.size() / 4;
        size_t       best   = room(plan.runs);
        for (size_t seg = nperseg / 2; best < enough && seg >= 2 * kMinSpectralSegment; seg /= 2)
        {
            std::vector<GridRun> runs = segment_runs(plan.grid, seg);
            if (const size_t samples = room(runs); samples > best)
            {
                best      = samples;
                nperseg   = seg;
                plan.runs = std::move(runs);
            }
        }
    }
    if (plan.runs.empty())
    {
        size_t longest = 0;
        for (const GridRun& run : grid_runs(plan.grid, PAUSE_STEPS))
            longest = std::max(longest, run.length);
        plan.error = longest == 0 ? std::string("no sample has a value")
                                  : "the longest stretch without a pause has "
                                        + std::to_string(longest) + " samples, fewer than the "
                                        + std::to_string(nperseg) + " of one segment";
        return plan;
    }

    if (!(overlap >= 0.0))
        overlap = 0.0;
    overlap         = std::min(overlap, 0.95);
    plan.seg        = nperseg;
    plan.nfft       = next_power_of_two(nperseg);
    const size_t ov = static_cast<size_t>(std::floor(overlap * static_cast<double>(nperseg)));
    plan.step       = std::max<size_t>(1, nperseg - ov);
    for (const GridRun& run : plan.runs)
        plan.count += 2 + (run.length - nperseg) / plan.step;

    plan.window.resize(nperseg);
    for (size_t i = 0; i < nperseg; ++i)
    {
        const double phase = 2.0 * M_PI * static_cast<double>(i) / static_cast<double>(nperseg);
        switch (window)
        {
            case SpectralWindow::Hann:
                plan.window[i] = 0.5 - 0.5 * std::cos(phase);
                break;
            case SpectralWindow::Hamming:
                plan.window[i] = 0.54 - 0.46 * std::cos(phase);
                break;
            case SpectralWindow::Rectangular:
                plan.window[i] = 1.0;
                break;
        }
    }
    return plan;
}

// One-sided periodogram of the segment starting at `first` of `values`; false
// when more than half of it are holes.  `out` gets nfft / 2 + 1 values.
bool segment_periodogram(const SpectralPlan&                plan,
                         const std::vector<double>&         values,
                         const std::vector<char>&           measured,
                         size_t                             first,
                         std::vector<std::complex<double>>& buf,
                         std::vector<double>&               out)
{
    double mean         = 0.0;
    double slope        = 0.0;   // per sample
    double window_power = 0.0;   // sum(w^2) of what was measured
    size_t count        = 0;
    for (size_t i = 0; i < plan.seg; ++i)
    {
        mean += values[first + i];
        if (!measured[first + i])
            continue;
        window_power += plan.window[i] * plan.window[i];
        ++count;
    }
    if (2 * count < plan.seg || !(window_power > 0.0))
        return false;
    const auto   n   = static_cast<double>(plan.seg);
    const double mid = 0.5 * (n - 1.0);
    mean             = plan.detrend == SpectralDetrend::None ? 0.0 : mean / n;
    if (plan.detrend == SpectralDetrend::Linear)
    {
        for (size_t i = 0; i < plan.seg; ++i)
            slope += (static_cast<double>(i) - mid) * (values[first + i] - mean);
        slope /= n * (n * n - 1.0) / 12.0;   // the sum of (i - mid)^2
    }

    buf.assign(plan.nfft, std::complex<double>(0.0, 0.0));
    for (size_t i = 0; i < plan.seg; ++i)
    {
        const double trend = mean + slope * (static_cast<double>(i) - mid);
        buf[i] = std::complex<double>((values[first + i] - trend) * plan.window[i], 0.0);
    }
    fft_radix2(buf);

    const size_t half  = plan.nfft / 2;
    const double scale = 1.0 / (plan.fs * window_power);
    out.resize(half + 1);
    for (size_t k = 0; k <= half; ++k)
    {
        double p = std::norm(buf[k]) * scale;
        if (k > 0 && k < half)
            p *= 2.0;   // energy of the negative frequencies
        out[k] = p;
    }
    return true;
}

// Calls fn(run, first place in the run, periodogram) for every segment, in the
// order of time, and tells how much of the samples they cover.
template <class Fn>
SpectralSampling for_each_segment(const SpectralPlan& plan, std::span<const float> y, Fn&& fn)
{
    size_t                            covered = 0;
    std::vector<double>               values, one;
    std::vector<char>                 measured;
    std::vector<std::complex<double>> buf;
    for (const GridRun& run : plan.runs)
    {
        grid_values(plan.grid, run, y, values, measured);
        const size_t last = run.length - plan.seg;
        size_t       end  = 0;   // of the places covered in this run
        for (size_t first = 0;;)
        {
            if (segment_periodogram(plan, values, measured, first, buf, one))
            {
                covered += first + plan.seg - std::max(first, end);
                end = first + plan.seg;
                fn(run, first, one);
            }
            if (first + plan.step <= last)
                first += plan.step;
            else if (first < last && plan.runs.size() > 1)
                first = last;   // up to the pause
            else
                break;
        }
    }
    SpectralSampling out;
    out.rate_hz = plan.fs;
    out.uneven  = plan.grid.uneven;
    out.pauses  = plan.grid.pauses;
    out.used_s  = std::min(static_cast<double>(covered) * plan.grid.step, plan.grid.total);
    out.total_s = plan.grid.total;
    return out;
}

}   // namespace

PsdResult welch_psd(std::span<const double> t,
                    std::span<const float>  y,
                    size_t                  nperseg,
                    double                  overlap,
                    SpectralWindow          window,
                    bool                    may_shorten,
                    SpectralDetrend         detrend)
{
    PsdResult    res;
    SpectralPlan plan = make_spectral_plan(t, y, nperseg, overlap, window, may_shorten);
    plan.detrend      = detrend;
    if (!plan.error.empty())
    {
        res.error = plan.error;
        return res;
    }
    res.sample_rate_hz = plan.fs;
    res.nperseg        = plan.seg;
    res.nfft           = plan.nfft;

    const size_t        bins = plan.nfft / 2 + 1;
    std::vector<double> acc(bins, 0.0);
    size_t              used = 0;
    res.sampling             = for_each_segment(plan,
                                    y,
                                    [&](const GridRun&, size_t, const std::vector<double>& one)
                                    {
                                        for (size_t k = 0; k < bins; ++k)
                                            acc[k] += one[k];
                                        ++used;
                                    });
    if (used == 0)
    {
        res.error = "every segment is mostly pauses";
        return res;
    }
    res.segments = used;
    double sum   = 0.0;
    double power = 0.0;
    for (const double w : plan.window)
    {
        sum += w;
        power += w * w;
    }
    res.enbw_hz = plan.fs * power / (sum * sum);
    res.psd.resize(bins);
    res.frequency_hz.resize(bins);
    for (size_t k = 0; k < bins; ++k)
    {
        res.psd[k]          = acc[k] / static_cast<double>(used);
        res.frequency_hz[k] = static_cast<double>(k) * plan.fs / static_cast<double>(plan.nfft);
    }
    return res;
}

SpectrogramResult spectrogram(std::span<const double> t,
                              std::span<const float>  y,
                              size_t                  nperseg,
                              double                  overlap,
                              SpectralWindow          window,
                              bool                    may_shorten,
                              SpectralDetrend         detrend)
{
    SpectrogramResult res;
    SpectralPlan      plan = make_spectral_plan(t, y, nperseg, overlap, window, may_shorten);
    plan.detrend           = detrend;
    if (!plan.error.empty())
    {
        res.error = plan.error;
        return res;
    }
    const size_t     rows      = plan.nfft / 2 + 1;
    constexpr size_t kMaxCells = size_t{1} << 26;
    if (plan.count > kMaxCells / rows)
    {
        res.error = "spectrogram too large: use a longer segment or less overlap";
        return res;
    }
    res.sample_rate_hz = plan.fs;
    res.nperseg        = plan.seg;
    res.nfft           = plan.nfft;

    // The time at a place of the grid.
    const auto time_at = [&](double place)
    {
        const std::vector<double>& at   = plan.grid.at;
        const auto                 next = std::upper_bound(at.begin(), at.end(), place + 1e-6);
        const auto   i  = static_cast<size_t>(std::max<std::ptrdiff_t>(1, next - at.begin())) - 1;
        const double t0 = t[plan.grid.sample[i]];
        if (i + 1 >= at.size() || at[i] >= place)
            return t0;
        const double t1 = t[plan.grid.sample[i + 1]];
        return t0 + (t1 - t0) * (place - at[i]) / (at[i + 1] - at[i]);
    };
    std::vector<std::vector<double>> columns;
    std::vector<double>              centres;
    res.sampling =
        for_each_segment(plan,
                         y,
                         [&](const GridRun& run, size_t first, const std::vector<double>& one)
                         {
                             const double place = run.begin + static_cast<double>(first);
                             const double end   = place + static_cast<double>(plan.seg - 1);
                             columns.push_back(one);
                             centres.push_back(0.5 * (time_at(place) + time_at(end)));
                         });
    if (columns.empty())
    {
        res.error = "every segment is mostly pauses";
        return res;
    }

    res.cols   = columns.size();
    res.rows   = rows;
    res.time_s = std::move(centres);
    res.frequency_hz.resize(rows);
    for (size_t r = 0; r < rows; ++r)
        res.frequency_hz[r] =
            static_cast<double>(rows - 1 - r) * plan.fs / static_cast<double>(plan.nfft);
    res.db.resize(rows * res.cols);
    for (size_t c = 0; c < res.cols; ++c)
        for (size_t r = 0; r < rows; ++r)
        {
            const double p           = std::max(columns[c][rows - 1 - r], 1e-30);
            res.db[r * res.cols + c] = static_cast<float>(10.0 * std::log10(p));
        }
    return res;
}

}   // namespace spectra
