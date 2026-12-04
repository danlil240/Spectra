#pragma once

// One-call spectrum helpers for a plotted PX4 field: turn (time, values) into
// Welch PSD arrays or a spectrogram matrix with a segment length derived from
// the series length.  Header only; the math lives in math/data_transform.hpp.
//
//   auto psd = px4_psd_us(times_us, values);           // or px4_psd(seconds, values)
//   if (psd.ok())
//       axes.line().set_x(psd.frequency_hz).set_y(psd.psd);
//
// The sample rate comes from the median time step (see welch_psd()), so a log
// with a jittery logging rate still gets a correct frequency axis; check
// `irregular_sampling` to warn about dropouts.

#include "math/data_transform.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace spectra::adapters::px4
{

struct Px4SpectrumOptions
{
    size_t         nperseg{0};   // 0 = pick from the series length (see px4_default_nperseg)
    double         overlap{0.5};
    SpectralWindow window{SpectralWindow::Hann};
};

// Segment length for `n` samples: the largest power of two not above n / 4
// (about seven averaged segments at 50 % overlap), at most 8192.  Returns 0
// when the series is too short (fewer than 64 samples).
inline size_t px4_default_nperseg(size_t n)
{
    constexpr size_t kMinSamples = 64;
    constexpr size_t kMaxSegment = 8192;
    if (n < kMinSamples)
        return 0;
    size_t p = 1;
    while (p * 2 <= n / 4 && p * 2 <= kMaxSegment)
        p *= 2;
    return p;
}

namespace detail
{
inline size_t px4_resolve_nperseg(size_t n, const Px4SpectrumOptions& opts)
{
    return opts.nperseg != 0 ? opts.nperseg : px4_default_nperseg(n);
}

inline std::vector<double> px4_us_to_seconds(std::span<const uint64_t> t_us)
{
    std::vector<double> t(t_us.size());
    for (size_t i = 0; i < t_us.size(); ++i)
        t[i] = static_cast<double>(t_us[i]) * 1e-6;
    return t;
}
}   // namespace detail

// PSD of a field sampled at `t_s` (seconds).  On too-short input the result has
// ok() == false and a message in `error`.
[[nodiscard]] inline PsdResult px4_psd(std::span<const double>   t_s,
                                       std::span<const float>    values,
                                       const Px4SpectrumOptions& opts = {})
{
    const size_t nperseg = detail::px4_resolve_nperseg(values.size(), opts);
    if (nperseg == 0)
    {
        PsdResult r;
        r.error = "too few samples for a spectrum (need at least 64, have "
                  + std::to_string(values.size()) + ")";
        return r;
    }
    return welch_psd(t_s, values, nperseg, opts.overlap, opts.window);
}

// Same, with ULog timestamps in microseconds.
[[nodiscard]] inline PsdResult px4_psd_us(std::span<const uint64_t> t_us,
                                          std::span<const float>    values,
                                          const Px4SpectrumOptions& opts = {})
{
    const std::vector<double> t = detail::px4_us_to_seconds(t_us);
    return px4_psd(t, values, opts);
}

// Spectrogram (dB, row-major, row 0 = highest frequency) ready for
// Axes::imshow(result.db, result.cols, result.rows).
[[nodiscard]] inline SpectrogramResult px4_spectrogram(std::span<const double>   t_s,
                                                       std::span<const float>    values,
                                                       const Px4SpectrumOptions& opts = {})
{
    const size_t nperseg = detail::px4_resolve_nperseg(values.size(), opts);
    if (nperseg == 0)
    {
        SpectrogramResult r;
        r.error = "too few samples for a spectrogram (need at least 64, have "
                  + std::to_string(values.size()) + ")";
        return r;
    }
    return spectrogram(t_s, values, nperseg, opts.overlap, opts.window);
}

[[nodiscard]] inline SpectrogramResult px4_spectrogram_us(std::span<const uint64_t> t_us,
                                                          std::span<const float>    values,
                                                          const Px4SpectrumOptions& opts = {})
{
    const std::vector<double> t = detail::px4_us_to_seconds(t_us);
    return px4_spectrogram(t, values, opts);
}

}   // namespace spectra::adapters::px4
