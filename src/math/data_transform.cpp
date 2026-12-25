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

// The usual step of increasing times, or 0 when there is none.  Pauses do not
// count, and the mean of the steps near the median evens out times that were
// rounded to float.
double typical_step(std::span<const double> x)
{
    std::vector<double> steps;
    steps.reserve(x.size());
    for (size_t i = 1; i < x.size(); ++i)
    {
        const double d = x[i] - x[i - 1];
        if (std::isfinite(d) && d > 0.0)
            steps.push_back(d);
    }
    if (steps.empty())
        return 0.0;
    const auto mid = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
    std::nth_element(steps.begin(), mid, steps.end());
    const double median = *mid;
    double       sum    = 0.0;
    size_t       count  = 0;
    for (double d : steps)
    {
        if (d >= 0.5 * median && d <= 1.5 * median)
        {
            sum += d;
            ++count;
        }
    }
    return sum / static_cast<double>(count);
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
                        y_out[i] = custom_->func(static_cast<float>(y_in[i]));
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
            return value * params_.scale_factor;
        case TransformType::Offset:
            return value + params_.offset_value;
        case TransformType::Clamp:
            return std::clamp(value, params_.clamp_min, params_.clamp_max);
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
        {
            std::ostringstream ss;
            ss << "y * " << params_.scale_factor;
            return ss.str();
        }
        case TransformType::Offset:
        {
            std::ostringstream ss;
            ss << "y + " << params_.offset_value;
            return ss.str();
        }
        case TransformType::Clamp:
        {
            std::ostringstream ss;
            ss << "Clamp [" << params_.clamp_min << ", " << params_.clamp_max << "]";
            return ss.str();
        }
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
    // numpy's diff(y) / diff(x) at the midpoints.  A step with no x change
    // gives 0.
    const size_t out_n = n - 1;
    x_out.resize(out_n);
    y_out.resize(out_n);

    for (size_t i = 0; i < out_n; ++i)
    {
        double dx = x_in[i + 1] - x_in[i];
        double dy = y_in[i + 1] - y_in[i];
        x_out[i]  = (x_in[i] + x_in[i + 1]) * 0.5;
        y_out[i]  = (dx != 0.0) ? (dy / dx) : 0.0;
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
    else if (const double dt = typical_step(x_in); dt > 0.0)
    {
        sample_rate = 1.0 / dt;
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
    register_transform("square", [](float v) { return v * v; }, "y²");
    register_transform(
        "sqrt",
        [](float v)
        { return (v >= 0.0f) ? std::sqrt(v) : std::numeric_limits<float>::quiet_NaN(); },
        "√y");
    register_transform(
        "reciprocal",
        [](float v) { return (v != 0.0f) ? (1.0f / v) : std::numeric_limits<float>::quiet_NaN(); },
        "1/y");
    register_transform("exp", [](float v) { return std::exp(v); }, "e^y");
    register_transform("sin", [](float v) { return std::sin(v); }, "sin(y)");
    register_transform("cos", [](float v) { return std::cos(v); }, "cos(y)");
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
    double              fs{0.0};
    bool                irregular{false};
    size_t              seg{0};
    size_t              nfft{0};
    size_t              step{1};
    size_t              count{0};
    double              window_power{0.0};   // sum(w^2)
    std::vector<double> window;
    std::string         error;
};

SpectralPlan make_spectral_plan(std::span<const double> t,
                                std::span<const float>  y,
                                size_t                  nperseg,
                                double                  overlap,
                                SpectralWindow          window)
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

    // Sample rate from the median time step.
    std::vector<double> dts;
    dts.reserve(t.size() - 1);
    for (size_t i = 1; i < t.size(); ++i)
    {
        const double dt = t[i] - t[i - 1];
        if (std::isfinite(dt) && dt > 0.0)
            dts.push_back(dt);
    }
    if (dts.empty())
    {
        plan.error = "timestamps are not increasing";
        return plan;
    }
    const size_t mid = dts.size() / 2;
    std::nth_element(dts.begin(), dts.begin() + static_cast<std::ptrdiff_t>(mid), dts.end());
    const double median_dt = dts[mid];
    plan.fs                = 1.0 / median_dt;
    for (size_t i = 1; i < t.size(); ++i)
    {
        const double dt = t[i] - t[i - 1];
        if (!std::isfinite(dt) || std::abs(dt - median_dt) > 0.2 * median_dt)
        {
            plan.irregular = true;
            break;
        }
    }

    if (!(overlap >= 0.0))
        overlap = 0.0;
    overlap         = std::min(overlap, 0.95);
    plan.seg        = nperseg;
    plan.nfft       = next_power_of_two(nperseg);
    const size_t ov = static_cast<size_t>(std::floor(overlap * static_cast<double>(nperseg)));
    plan.step       = std::max<size_t>(1, nperseg - ov);
    plan.count      = 1 + (y.size() - nperseg) / plan.step;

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
        plan.window_power += plan.window[i] * plan.window[i];
    }
    return plan;
}

// One-sided periodogram of the segment starting at `first`; false when the
// segment holds a non-finite sample.  `out` gets nfft / 2 + 1 values.
bool segment_periodogram(const SpectralPlan&                plan,
                         std::span<const float>             y,
                         size_t                             first,
                         std::vector<std::complex<double>>& buf,
                         std::vector<double>&               out)
{
    double mean = 0.0;
    for (size_t i = 0; i < plan.seg; ++i)
    {
        const double v = static_cast<double>(y[first + i]);
        if (!std::isfinite(v))
            return false;
        mean += v;
    }
    mean /= static_cast<double>(plan.seg);

    buf.assign(plan.nfft, std::complex<double>(0.0, 0.0));
    for (size_t i = 0; i < plan.seg; ++i)
        buf[i] =
            std::complex<double>((static_cast<double>(y[first + i]) - mean) * plan.window[i], 0.0);
    fft_radix2(buf);

    const size_t half  = plan.nfft / 2;
    const double scale = 1.0 / (plan.fs * plan.window_power);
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

}   // namespace

PsdResult welch_psd(std::span<const double> t,
                    std::span<const float>  y,
                    size_t                  nperseg,
                    double                  overlap,
                    SpectralWindow          window)
{
    PsdResult          res;
    const SpectralPlan plan = make_spectral_plan(t, y, nperseg, overlap, window);
    if (!plan.error.empty())
    {
        res.error = plan.error;
        return res;
    }
    res.sample_rate_hz     = plan.fs;
    res.nperseg            = plan.seg;
    res.nfft               = plan.nfft;
    res.irregular_sampling = plan.irregular;

    const size_t                      bins = plan.nfft / 2 + 1;
    std::vector<double>               acc(bins, 0.0);
    std::vector<double>               one;
    std::vector<std::complex<double>> buf;
    size_t                            used = 0;
    for (size_t s = 0; s < plan.count; ++s)
    {
        if (!segment_periodogram(plan, y, s * plan.step, buf, one))
            continue;
        for (size_t k = 0; k < bins; ++k)
            acc[k] += one[k];
        ++used;
    }
    if (used == 0)
    {
        res.error = "every segment contains a non-finite sample";
        return res;
    }
    res.segments = used;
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
                              SpectralWindow          window)
{
    SpectrogramResult  res;
    const SpectralPlan plan = make_spectral_plan(t, y, nperseg, overlap, window);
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
    res.sample_rate_hz     = plan.fs;
    res.nperseg            = plan.seg;
    res.nfft               = plan.nfft;
    res.irregular_sampling = plan.irregular;

    std::vector<std::vector<double>>  columns;
    std::vector<double>               centres;
    std::vector<double>               one;
    std::vector<std::complex<double>> buf;
    for (size_t s = 0; s < plan.count; ++s)
    {
        const size_t first = s * plan.step;
        if (!segment_periodogram(plan, y, first, buf, one))
            continue;
        columns.push_back(one);
        centres.push_back(0.5 * (t[first] + t[first + plan.seg - 1]));
    }
    if (columns.empty())
    {
        res.error = "every segment contains a non-finite sample";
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
