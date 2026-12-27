#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "data/sample_view.hpp"

namespace spectra::data
{

/// Simple moving average (SMA) filter.
/// Each output sample is the mean of the surrounding `window_size` input samples
/// (centered window).  Output has the same length as input.
/// Edge samples use a smaller, asymmetric window (no padding).
[[nodiscard]] std::vector<float> moving_average(std::span<const float> values,
                                                std::size_t            window_size);

/// Exponential moving average (EMA) filter.
/// alpha ∈ (0, 1] controls smoothing: higher alpha = less smoothing.
/// Output[0] = values[0]; Output[i] = alpha * values[i] + (1 - alpha) * Output[i-1].
[[nodiscard]] std::vector<float> exponential_smoothing(std::span<const float> values, float alpha);

/// Gaussian-weighted moving average.
/// `sigma` controls the width of the Gaussian kernel (in samples).
/// `radius` is the half-width of the kernel window (kernel size = 2*radius + 1).
/// If radius == 0, it is automatically set to ceil(3 * sigma).
[[nodiscard]] std::vector<float> gaussian_smooth(std::span<const float> values,
                                                 float                  sigma,
                                                 std::size_t            radius = 0);

// ─── The filters of the Transforms menu ─────────────────────────────────────

enum class FilterKind : uint8_t
{
    MovingAverage,   // mean of the samples in a window around each one
    Median,          // their median: takes single spikes out, keeps steps
    Gaussian,        // their mean, the near ones counting more
    Exponential,     // follows the signal with a time constant
    LowPass,         // second order (Butterworth)
    HighPass,
    BandStop,   // second order: takes a frequency out (50 Hz hum)
    Detrend,    // takes the straight line through all samples off
};

struct FilterSettings
{
    FilterKind kind = FilterKind::MovingAverage;
    // The first four kinds: the whole window, the standard deviation of the
    // Gaussian, the time constant of the exponential one.
    double window     = 11.0;
    bool   in_samples = true;   // the window is a number of samples, not of seconds
    // The next three: the frequency where the gain is 0.71 (-3 dB), or the middle
    // of the band that is taken out, and the width of that band; in Hz.
    double frequency = 5.0;
    double width     = 1.0;
    // Runs forwards and backwards over the samples, so that the result has no
    // delay.  Otherwise forwards only.
    bool zero_phase = true;

    bool operator==(const FilterSettings&) const = default;
};

// True when the filter has a window (in samples or seconds), a frequency.
bool filter_has_window(FilterKind kind);
bool filter_has_frequency(FilterKind kind);

// Filters `y`, sampled at `x`, of which one unit is `seconds_per_x` seconds.
// `out` gets as many samples as `y` has.  False, with the reason in `error`, when
// the settings do not fit the samples.
//
// The samples need not be evenly spread: a window in seconds has the samples in
// that time, the filters with a frequency go by the time between the samples.
// A sample that is not finite gives NaN and is left out of its neighbours'
// results.  Where samples are missing for more than 10 times the usual step, the
// filters with a frequency start anew.
bool apply_filter(const FilterSettings& settings,
                  double                seconds_per_x,
                  const SampleView&     x,
                  const SampleView&     y,
                  std::vector<double>&  out,
                  std::string&          error);

// The median distance between neighbouring samples in x, repeated ones left out;
// of evenly spread samples when there are many.  0 when there is none.
double usual_step(std::span<const double> x);

// The highest frequency of a filter times the time between two samples.  At 0.5,
// half of the sampling rate, nothing can be told any more.
inline constexpr double MOST_PER_STEP = 0.45;

// A second-order filter over samples at any distance: the trapezoidal rule, which
// for even samples gives the design by the bilinear transform.
class SecondOrderFilter
{
   public:
    // `kind`: LowPass, HighPass or BandStop.  `twice`: it runs forwards and backwards,
    // and the gain of both runs together is 0.71 at the frequency.
    SecondOrderFilter(FilterKind kind, double frequency, double width, bool twice);

    // Starts as if the signal had always been `x`.
    double start(double x);
    // The next sample, `dt` seconds after the last one, where they are `usual`
    // seconds apart: a few missing ones are on the straight line between the two.
    double next(double dt, double x, double usual);

   private:
    double next(double dt, double x);

    FilterKind kind_;
    double     frequency_;
    double     width_;
    double     scale_ = 1.0;   // of the frequency, or of the width
    double     input_ = 0.0;   // the last sample
    double     band_  = 0.0;   // what was made of it
    double     low_   = 0.0;
};

}   // namespace spectra::data
