#pragma once

// The spectrum helpers of spectra-px4, with ULog timestamps in microseconds.
// The code is shared with the main app in math/spectrum_view.hpp; these names
// stay for the PX4 code and its tests.
//
//   auto psd = px4_psd_us(times_us, values);           // or px4_psd(seconds, values)
//   if (psd.ok())
//       axes.line().set_x(psd.frequency_hz).set_y(psd.psd);

#include "math/spectrum_view.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace spectra::px4
{

using Px4SpectrumOptions = spectra::SpectrumOptions;

inline size_t px4_default_nperseg(size_t n)
{
    return spectra::default_spectrum_segment(n);
}

namespace detail
{
inline std::vector<double> px4_us_to_seconds(std::span<const uint64_t> t_us)
{
    std::vector<double> t(t_us.size());
    for (size_t i = 0; i < t_us.size(); ++i)
        t[i] = static_cast<double>(t_us[i]) * 1e-6;
    return t;
}
}   // namespace detail

[[nodiscard]] inline PsdResult px4_psd(std::span<const double>   t_s,
                                       std::span<const float>    values,
                                       const Px4SpectrumOptions& opts = {})
{
    return spectra::series_psd(t_s, values, opts);
}

[[nodiscard]] inline PsdResult px4_psd_us(std::span<const uint64_t> t_us,
                                          std::span<const float>    values,
                                          const Px4SpectrumOptions& opts = {})
{
    const std::vector<double> t = detail::px4_us_to_seconds(t_us);
    return spectra::series_psd(t, values, opts);
}

[[nodiscard]] inline SpectrogramResult px4_spectrogram(std::span<const double>   t_s,
                                                       std::span<const float>    values,
                                                       const Px4SpectrumOptions& opts = {})
{
    return spectra::series_spectrogram(t_s, values, opts);
}

[[nodiscard]] inline SpectrogramResult px4_spectrogram_us(std::span<const uint64_t> t_us,
                                                          std::span<const float>    values,
                                                          const Px4SpectrumOptions& opts = {})
{
    const std::vector<double> t = detail::px4_us_to_seconds(t_us);
    return spectra::series_spectrogram(t, values, opts);
}

}   // namespace spectra::px4

namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
