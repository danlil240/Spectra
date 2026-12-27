#include "data/filters.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <complex>
#include <format>
#include <limits>
#include <numbers>

#include "data/running_window.hpp"

namespace spectra::data
{

std::vector<float> moving_average(std::span<const float> values, std::size_t window_size)
{
    const std::size_t n = values.size();
    if (n == 0)
        return {};
    if (window_size == 0)
        window_size = 1;

    std::vector<float> out(n);

    // Half-window (centered)
    const std::size_t half = window_size / 2;

    // Use a running sum for O(n) performance
    // First compute prefix sums
    std::vector<double> prefix(n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        prefix[i + 1] = prefix[i] + static_cast<double>(values[i]);

    for (std::size_t i = 0; i < n; ++i)
    {
        const std::size_t lo    = (i >= half) ? (i - half) : 0;
        const std::size_t hi    = std::min(i + half, n - 1);
        const auto        count = static_cast<double>(hi - lo + 1);
        out[i]                  = static_cast<float>((prefix[hi + 1] - prefix[lo]) / count);
    }

    return out;
}

std::vector<float> exponential_smoothing(std::span<const float> values, float alpha)
{
    const std::size_t n = values.size();
    if (n == 0)
        return {};

    assert(alpha > 0.0f && alpha <= 1.0f);

    std::vector<float> out(n);
    out[0] = values[0];

    const float one_minus_alpha = 1.0f - alpha;
    for (std::size_t i = 1; i < n; ++i)
        out[i] = alpha * values[i] + one_minus_alpha * out[i - 1];

    return out;
}

std::vector<float> gaussian_smooth(std::span<const float> values, float sigma, std::size_t radius)
{
    const std::size_t n = values.size();
    if (n == 0)
        return {};
    // Non-positive, NaN, infinite, or so-small-that-1/(2*sigma^2)-overflows
    // sigma: treat as identity (the kernel would otherwise be all NaN).
    if (!(sigma > 0.0f) || !std::isfinite(sigma) || !std::isfinite(1.0f / (2.0f * sigma * sigma)))
    {
        return {values.begin(), values.end()};
    }

    if (radius == 0)
        radius = static_cast<std::size_t>(std::ceil(3.0f * sigma));

    // Build kernel
    const std::size_t  kernel_size = 2 * radius + 1;
    std::vector<float> kernel(kernel_size);
    const float        inv_2sigma2 = 1.0f / (2.0f * sigma * sigma);
    float              sum         = 0.0f;
    for (std::size_t k = 0; k < kernel_size; ++k)
    {
        const auto d = static_cast<float>(static_cast<int>(k) - static_cast<int>(radius));
        kernel[k]    = std::exp(-d * d * inv_2sigma2);
        sum += kernel[k];
    }
    // Normalize
    for (auto& v : kernel)
        v /= sum;

    // Convolve
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i)
    {
        float acc   = 0.0f;
        float w_sum = 0.0f;
        for (std::size_t k = 0; k < kernel_size; ++k)
        {
            const auto j_signed =
                static_cast<int>(i) + static_cast<int>(k) - static_cast<int>(radius);
            if (j_signed >= 0 && static_cast<std::size_t>(j_signed) < n)
            {
                acc += kernel[k] * values[static_cast<std::size_t>(j_signed)];
                w_sum += kernel[k];
            }
        }
        out[i] = acc / w_sum;
    }

    return out;
}

// ─── The filters of the Transforms menu ─────────────────────────────────────

namespace
{

constexpr double NONE = std::numeric_limits<double>::quiet_NaN();

// Samples further apart than this many usual steps are not neighbours: the rule
// that Combine and formulas have.
constexpr double HOLE_STEPS = 10.0;

// Every sample whose distance from sample i is at most `half`.
template <typename Window>
void centred_window(std::span<const double> x,
                    std::span<const double> y,
                    double                  half,
                    std::span<double>       out)
{
    Window            window;
    const std::size_t n     = x.size();
    std::size_t       begin = 0;
    std::size_t       end   = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        for (; end < n && x[end] - x[i] <= half; ++end)
            window.push(y[end]);
        for (; x[i] - x[begin] > half; ++begin)
            window.pop();
        out[i] = window.value();
    }
}

// The bell curve as a sum of four decaying waves, within 3e-6 of its height:
// exp(-t^2/2) = Re sum c[k] exp(-(DECAY + i (2k + 1) TURN) t).  The sum over all
// samples before one is then that of the sample before, decayed: the time does
// not depend on the width, nor on how even the samples are.
class GaussianSum
{
   public:
    // Goes on by `t` standard deviations.
    void advance(double t)
    {
        if (t != step_)
        {
            step_                                  = t;
            const std::complex<double> first       = std::polar(std::exp(-DECAY * t), -TURN * t);
            const std::complex<double> double_turn = std::polar(1.0, -2.0 * TURN * t);
            factor_[0]                             = first;
            for (std::size_t k = 1; k < WAVES; ++k)
                factor_[k] = factor_[k - 1] * double_turn;
        }
        for (std::size_t k = 0; k < WAVES; ++k)
        {
            value_[k] *= factor_[k];
            weight_[k] *= factor_[k];
        }
    }
    void add(double v)
    {
        for (std::size_t k = 0; k < WAVES; ++k)
        {
            value_[k] += v;
            weight_[k] += 1.0;
        }
    }
    [[nodiscard]] double value() const { return sum(value_); }
    [[nodiscard]] double weight() const { return sum(weight_); }

   private:
    static constexpr std::size_t WAVES = 4;
    static constexpr double      DECAY = 2.0244271003782188;
    static constexpr double      TURN  = 0.49214520888504965;

    using Waves = std::complex<double>[WAVES];
    static double sum(const Waves& w)
    {
        static constexpr double RE[WAVES] = {2.9384618410042651,
                                             -2.0266923882092538,
                                             0.075595139429733171,
                                             0.012636865030139055};
        static constexpr double IM[WAVES] = {4.5306102160648098,
                                             0.30759111643165782,
                                             -0.28434139141008108,
                                             0.0116743252612862};
        double                  out       = 0.0;
        for (std::size_t k = 0; k < WAVES; ++k)
            out += RE[k] * w[k].real() - IM[k] * w[k].imag();
        return out;
    }

    Waves  value_{};
    Waves  weight_{};
    Waves  factor_{};
    double step_ = NONE;
};

void gaussian(std::span<const double> x,
              std::span<const double> y,
              double                  sigma,
              std::span<double>       out)
{
    const std::size_t   n = x.size();
    std::vector<double> weight(n);
    // Relative to one value, so that a small change of a large one is not lost.
    const double origin = y[0];
    GaussianSum  before;
    for (std::size_t i = 0; i < n; ++i)
    {
        if (i > 0)
            before.advance((x[i] - x[i - 1]) / sigma);
        before.add(y[i] - origin);
        out[i]    = before.value();
        weight[i] = before.weight();
    }
    GaussianSum after;   // without the sample itself, which is in `before`
    for (std::size_t i = n - 1; i-- > 0;)
    {
        after.add(y[i + 1] - origin);
        after.advance((x[i + 1] - x[i]) / sigma);
        out[i] += after.value();
        weight[i] += after.weight();
    }
    for (std::size_t i = 0; i < n; ++i)
        out[i] = origin + out[i] / weight[i];
}

void exponential(std::span<const double> x,
                 std::span<const double> y,
                 double                  time_constant,
                 std::span<double>       out)
{
    double value = y[0];
    for (std::size_t i = 0; i < x.size(); ++i)
    {
        if (i > 0)
            value -= std::expm1(-(x[i] - x[i - 1]) / time_constant) * (y[i] - value);
        out[i] = value;
    }
}

void detrend(std::span<const double> x, std::span<const double> y, std::span<double> out)
{
    WindowMean mx;
    WindowMean my;
    for (std::size_t i = 0; i < x.size(); ++i)
    {
        mx.add(WindowMean::of(x[i]));
        my.add(WindowMean::of(y[i]));
    }
    double xx = 0.0;
    double xy = 0.0;
    for (std::size_t i = 0; i < x.size(); ++i)
    {
        xx += (x[i] - mx.mean) * (x[i] - mx.mean);
        xy += (x[i] - mx.mean) * (y[i] - my.mean);
    }
    const double slope = xx > 0.0 ? xy / xx : 0.0;
    for (std::size_t i = 0; i < x.size(); ++i)
        out[i] = (y[i] - my.mean) - slope * (x[i] - mx.mean);
}

// One stretch of samples without a hole, x in seconds.
class FrequencyFilter
{
   public:
    FrequencyFilter(const FilterSettings& settings, double step) : settings_(settings), step_(step)
    {
        // The samples in which the start is forgotten: 7 time constants.
        const double seconds =
            settings.kind == FilterKind::BandStop ? 2.2 / settings.width : 1.6 / settings.frequency;
        if (step > 0.0)
            settled_ = static_cast<std::size_t>(std::min(std::ceil(seconds / step), 1e9));
    }

    void run(std::span<const double> x, std::span<const double> y, std::span<double> out)
    {
        const std::size_t n      = x.size();
        const double      origin = settings_.kind == FilterKind::HighPass ? 0.0 : y[0];
        if (!settings_.zero_phase)
        {
            SecondOrderFilter filter = make();
            out[0]                   = origin + filter.start(y[0] - origin);
            for (std::size_t i = 1; i < n; ++i)
                out[i] = origin + filter.next(x[i] - x[i - 1], y[i] - origin, step_);
            return;
        }

        // The signal goes on beyond both ends, turned about its end point, so
        // that the filter has settled where the samples start.
        t_.clear();
        v_.clear();
        const std::size_t ahead = std::min(settled_, n - 1);
        // Turned about a point, the frequency to take out would lose its phase, and some of
        // it would be left at the ends.  It goes on as it is.
        const Tone first  = tone(x.first(ahead + 1), y.first(ahead + 1), x[0]);
        const Tone last   = tone(x.last(ahead + 1), y.last(ahead + 1), x[n - 1]);
        const auto turned = [&](const Tone& h, double end_y, double end_x, double at_y, double at_x)
        {
            const double away = at_x - end_x;
            return 2.0 * (end_y - origin - h.at(0.0)) - (at_y - origin - h.at(away)) + h.at(-away);
        };
        for (std::size_t k = ahead; k > 0; --k)
        {
            t_.push_back(x[0] - (x[k] - x[0]));
            v_.push_back(turned(first, y[0], x[0], y[k], x[k]));
        }
        for (std::size_t i = 0; i < n; ++i)
        {
            t_.push_back(x[i]);
            v_.push_back(y[i] - origin);
        }
        for (std::size_t k = n - 1; k-- > n - 1 - ahead;)
        {
            t_.push_back(x[n - 1] + (x[n - 1] - x[k]));
            v_.push_back(turned(last, y[n - 1], x[n - 1], y[k], x[k]));
        }

        SecondOrderFilter forwards = make();
        v_[0]                      = forwards.start(v_[0]);
        for (std::size_t i = 1; i < v_.size(); ++i)
            v_[i] = forwards.next(t_[i] - t_[i - 1], v_[i], step_);
        SecondOrderFilter backwards = make();
        v_.back()                   = backwards.start(v_.back());
        for (std::size_t i = v_.size() - 1; i-- > 0;)
            v_[i] = backwards.next(t_[i + 1] - t_[i], v_[i], step_);
        for (std::size_t i = 0; i < n; ++i)
            out[i] = origin + v_[ahead + i];
    }

   private:
    // s·sin(w·t) + c·cos(w·t)
    struct Tone
    {
        double w = 0.0;
        double s = 0.0;
        double c = 0.0;

        [[nodiscard]] double at(double t) const
        {
            return s == 0.0 && c == 0.0 ? 0.0 : s * std::sin(w * t) + c * std::cos(w * t);
        }
    };

    // What the samples have of the frequency that a band-stop takes out, beside a straight
    // line; t counts from `zero`.
    [[nodiscard]] Tone tone(std::span<const double> x, std::span<const double> y, double zero) const
    {
        Tone         out{2.0 * std::numbers::pi * settings_.frequency};
        const double span = x.back() - x.front();
        if (settings_.kind != FilterKind::BandStop || x.size() < 8
            || span * settings_.frequency < 2.0)
            return out;
        // Least squares; over two periods and more the four are nearly independent.
        constexpr std::size_t                    N = 4;
        std::array<std::array<double, N + 1>, N> m{};
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            const double                    t = x[i] - zero;
            const std::array<double, N + 1> row{std::sin(out.w * t),
                                                std::cos(out.w * t),
                                                1.0,
                                                t / span,
                                                y[i] - y.front()};
            for (std::size_t a = 0; a < N; ++a)
                for (std::size_t b = a; b <= N; ++b)
                    m[a][b] += row[a] * row[b];
        }
        for (std::size_t a = 0; a < N; ++a)
            for (std::size_t b = 0; b < a; ++b)
                m[a][b] = m[b][a];
        for (std::size_t a = N; a-- > 0;)
        {
            if (!(m[a][a] > 1e-6 * static_cast<double>(x.size())))
                return out;
            for (std::size_t b = 0; b < a; ++b)
            {
                const double times = m[b][a] / m[a][a];
                for (std::size_t c = 0; c <= N; ++c)
                    m[b][c] -= times * m[a][c];
            }
        }
        // The last ones went first: sin and cos are left with what is before them.
        out.s = m[0][N] / m[0][0];
        out.c = (m[1][N] - m[1][0] * out.s) / m[1][1];
        return out;
    }

    [[nodiscard]] SecondOrderFilter make() const
    {
        return {settings_.kind, settings_.frequency, settings_.width, settings_.zero_phase};
    }

    FilterSettings      settings_;
    double              step_;
    std::size_t         settled_ = 0;
    std::vector<double> t_;
    std::vector<double> v_;
};

}   // namespace

bool filter_has_window(FilterKind kind)
{
    return kind == FilterKind::MovingAverage || kind == FilterKind::Median
           || kind == FilterKind::Gaussian || kind == FilterKind::Exponential;
}

bool filter_has_frequency(FilterKind kind)
{
    return kind == FilterKind::LowPass || kind == FilterKind::HighPass
           || kind == FilterKind::BandStop;
}

double usual_step(std::span<const double> x)
{
    constexpr std::size_t MOST = 100000;
    std::vector<double>   steps;
    const std::size_t     intervals = x.empty() ? 0 : x.size() - 1;
    const std::size_t     used      = std::min(intervals, MOST);
    steps.reserve(used);
    for (std::size_t k = 0; k < used; ++k)
    {
        const std::size_t i = used == intervals ? k : k * intervals / used;
        if (x[i + 1] > x[i])
            steps.push_back(x[i + 1] - x[i]);
    }
    if (steps.empty())
        return 0.0;
    const auto mid = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
    std::nth_element(steps.begin(), mid, steps.end());
    return *mid;
}

SecondOrderFilter::SecondOrderFilter(FilterKind kind, double frequency, double width, bool twice)
    : kind_(kind), frequency_(frequency), width_(width)
{
    assert(filter_has_frequency(kind));
    if (!twice)
        return;
    // Each run has the square root of the gain, which moves its own -3 dB point.
    const double root = std::sqrt(std::numbers::sqrt2 - 1.0);
    scale_            = kind == FilterKind::LowPass    ? 1.0 / std::sqrt(root)
                        : kind == FilterKind::HighPass ? std::sqrt(root)
                                                       : root;
}

double SecondOrderFilter::start(double x)
{
    input_ = x;
    band_  = 0.0;
    low_   = x;
    return kind_ == FilterKind::HighPass ? 0.0 : x;
}

double SecondOrderFilter::next(double dt, double x, double usual)
{
    if (!(dt > 1.5 * usual))
        return next(dt, x);
    const double from  = input_;
    const double parts = std::ceil(dt / usual);
    double       out   = 0.0;
    for (double k = 1.0; k <= parts; k += 1.0)
        out = next(dt / parts, from + (x - from) * (k / parts));
    return out;
}

double SecondOrderFilter::next(double dt, double x)
{
    // The state-variable form: high = x - k band - low, band' = w high, low' = w band.
    // The tangent is to infinity at half of the sampling rate, which one long step among
    // short ones can be beyond.
    const double turn = std::numbers::pi * std::min(frequency_ * dt, MOST_PER_STEP);
    double       g    = std::tan(turn);
    double       k    = std::numbers::sqrt2;
    if (kind_ != FilterKind::BandStop)
        g *= scale_;
    else if (turn > 0.0)
        k = scale_ * 2.0 * std::tan(std::numbers::pi * std::min(width_ * dt, MOST_PER_STEP))
            / std::sin(2.0 * turn);
    else
        k = scale_ * width_ / frequency_;   // another sample at the same time

    // Both ends of the step with the k of this step: then it dies away whatever the
    // steps are.
    const double band = band_ + g * (input_ - k * band_ - low_);
    const double low  = low_ + g * band_;
    const double high = (x - (k + g) * band - low) / (1.0 + g * (k + g));
    input_            = x;
    band_             = band + g * high;
    low_              = low + g * band_;
    if (kind_ == FilterKind::LowPass)
        return low_;
    return kind_ == FilterKind::HighPass ? high : high + low_;
}

bool apply_filter(const FilterSettings& settings,
                  double                seconds_per_x,
                  const SampleView&     x,
                  const SampleView&     y,
                  std::vector<double>&  out,
                  std::string&          error)
{
    const std::size_t n         = std::min(x.size(), y.size());
    const bool        by_window = filter_has_window(settings.kind);
    const bool        by_freq   = filter_has_frequency(settings.kind);
    const bool        by_index  = by_window && settings.in_samples;
    error.clear();
    out.assign(n, NONE);
    const auto positive = [](double v) { return std::isfinite(v) && v > 0.0; };
    if (by_window && !positive(settings.window))
        error = "The window must be more than 0";
    else if (by_freq && !positive(settings.frequency))
        error = "The frequency must be more than 0 Hz";
    else if (settings.kind == FilterKind::BandStop && !positive(settings.width))
        error = "The width must be more than 0 Hz";
    if (!error.empty())
        return false;

    // The samples there are, x in seconds or counted.  The others stay NaN.
    const auto missing = [&](std::size_t i)
    { return !std::isfinite(y[i]) || (!by_index && !std::isfinite(x[i])); };
    std::vector<double>      at;
    std::vector<double>      value;
    std::vector<std::size_t> index;   // of each, when some are missing
    std::size_t              first = 0;
    while (first < n && missing(first))
        ++first;
    bool some_missing = first > 0;
    for (std::size_t i = first; i < n && !some_missing; ++i)
        some_missing = missing(i);
    at.reserve(n);
    value.reserve(n);
    for (std::size_t i = first; i < n; ++i)
    {
        if (some_missing && missing(i))
            continue;
        const double t = by_index ? static_cast<double>(i) : (x[i] - x[first]) * seconds_per_x;
        if (!by_index && settings.kind != FilterKind::Detrend && !at.empty() && t < at.back())
        {
            error = std::format("x goes back at sample {}. {}",
                                i + 1,
                                by_window ? "Use a window in samples"
                                          : "This filter needs samples in the order of time");
            return false;
        }
        at.push_back(t);
        value.push_back(y[i]);
        if (some_missing)
            index.push_back(i);
    }
    if (at.empty())
        return true;

    const double step = by_index ? 1.0 : usual_step(at);
    if (by_freq && step > 0.0 && settings.frequency * step > MOST_PER_STEP * (1.0 + 1e-9))
    {
        error =
            std::format("{:.6g} Hz is too high for {:.4g} samples per second: at most {:.4g} Hz",
                        settings.frequency,
                        1.0 / step,
                        MOST_PER_STEP / step);
        return false;
    }

    std::vector<double> result(at.size());
    // Of a window in samples the middle one is one; the time between samples is
    // not exact.
    const double half =
        (by_index ? (settings.window - 1.0) * 0.5 : settings.window * 0.5) + 0.01 * step;
    switch (settings.kind)
    {
        case FilterKind::MovingAverage:
            centred_window<RunningWindow<WindowMean>>(at, value, half, result);
            break;
        case FilterKind::Median:
            centred_window<RunningMedian>(at, value, half, result);
            break;
        case FilterKind::Gaussian:
            gaussian(at, value, settings.window, result);
            break;
        case FilterKind::Exponential:
            exponential(at, value, settings.window, result);
            break;
        case FilterKind::Detrend:
            detrend(at, value, result);
            break;
        case FilterKind::LowPass:
        case FilterKind::HighPass:
        case FilterKind::BandStop:
        {
            FrequencyFilter filter(settings, step);
            for (std::size_t begin = 0; begin < at.size();)
            {
                std::size_t end = begin + 1;
                while (end < at.size() && !(at[end] - at[end - 1] > HOLE_STEPS * step))
                    ++end;
                filter.run(std::span(at).subspan(begin, end - begin),
                           std::span(value).subspan(begin, end - begin),
                           std::span(result).subspan(begin, end - begin));
                begin = end;
            }
            break;
        }
    }
    if (!some_missing)
        out = std::move(result);
    else
        for (std::size_t k = 0; k < index.size(); ++k)
            out[index[k]] = result[k];
    return true;
}

}   // namespace spectra::data
