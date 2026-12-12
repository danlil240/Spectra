#pragma once

// Spectrum and spectrogram of one plotted series, ready to draw: the data step
// behind "Show Spectrum" / "Show Spectrogram" in the main app and in
// spectra-px4.  No ImGui, no Figure.  The Welch PSD and the STFT themselves
// are in math/data_transform.hpp.
//
//   SpectrumSeries   X = frequency [Hz], Y = PSD [dB]
//   SpectrogramImage X = time [s], Y = frequency [Hz], colour = PSD [dB], as a
//                    regular image for Axes::imshow (gaps in the data stay gaps)
//
// The sample rate comes from the median time step (see welch_psd()), so a
// series with a jittery rate still gets a correct frequency axis.

#include "math/data_transform.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{

struct SpectrumOptions
{
    size_t         nperseg{0};   // 0 = pick from the series length (see default_spectrum_segment)
    double         overlap{0.5};
    SpectralWindow window{SpectralWindow::Hann};
};

// Segment length for `n` samples: the largest power of two not above n / 4
// (about seven averaged segments at 50 % overlap), at most 8192.  Returns 0
// when the series is too short (fewer than 64 samples).
size_t default_spectrum_segment(size_t n);

// PSD of a series sampled at `t_s` (seconds).  On too-short input the result
// has ok() == false and a message in `error`.
[[nodiscard]] PsdResult series_psd(std::span<const double> t_s,
                                   std::span<const float>  values,
                                   const SpectrumOptions&  opts = {});

// Spectrogram (dB, row-major, row 0 = highest frequency) of a series sampled
// at `t_s` (seconds).  The columns are segment centres, which are further
// apart in time after a dropout.
[[nodiscard]] SpectrogramResult series_spectrogram(std::span<const double> t_s,
                                                   std::span<const float>  values,
                                                   const SpectrumOptions&  opts = {});

// ---------------------------------------------------------------------------
// Spectrum
// ---------------------------------------------------------------------------

struct SpectrumSeries
{
    std::vector<double> frequency_hz;
    std::vector<float>  db;           // 10 * log10(PSD), floored at kSpectrumFloorDb
    std::vector<double> psd;          // the PSD itself, units^2/Hz
    size_t              nperseg{0};   // segment length used
    std::string         error;        // empty on success
    bool                irregular_sampling{false};

    bool ok() const noexcept { return error.empty() && !db.empty(); }
};

inline constexpr float kSpectrumFloorDb = -200.0f;

// Welch PSD of `values` sampled at `t_seconds`, in dB.  Too-short input gives
// an error and no data.
[[nodiscard]] SpectrumSeries spectrum_series(std::span<const double> t_seconds,
                                             std::span<const float>  values,
                                             const SpectrumOptions&  opts = {});

// ---------------------------------------------------------------------------
// Spectrogram
// ---------------------------------------------------------------------------

// A spectrogram as a regular image: every column is `(t1 - t0) / cols` seconds wide.
struct SpectrogramImage
{
    std::vector<float> db;   // row-major, row 0 = highest frequency; NaN where the data has a gap
    size_t             cols{0};
    size_t             rows{0};
    double             t0{0.0};   // outer edges of the image: seconds on the series' clock ...
    double             t1{0.0};
    double             f0{0.0};   // ... and Hz
    double             f1{0.0};
    float              db_min{0.0f};   // colour range
    float              db_max{0.0f};
    size_t             nperseg{0};   // segment length used
    std::string        error;        // empty on success

    bool ok() const noexcept { return error.empty() && !db.empty(); }
};

// Images wider than this are not supported by every GPU.
inline constexpr size_t kSpectrogramMaxColumns = 4096;
// The colour range spans at most this much below the strongest cell.
inline constexpr float kSpectrogramRangeDb = 100.0f;

// Segment length for `n` samples: about as many time columns as frequency rows, so neither
// axis is too coarse (the Welch default has long segments and only about seven columns).
// 0 when the series is too short (fewer than 64 samples).
size_t spectrogram_nperseg(size_t n);

// The samples with one NaN inside every pause longer than `samples` sample periods.  Segments
// with a NaN are skipped, so no segment joins the data before and after such a pause.
std::pair<std::vector<double>, std::vector<float>> mark_gaps(std::span<const double> t,
                                                             std::span<const float>  v,
                                                             double                  samples);

// `opts.nperseg` 0 picks spectrogram_nperseg().
[[nodiscard]] SpectrogramImage spectrogram_image(std::span<const double> t_seconds,
                                                 std::span<const float>  values,
                                                 const SpectrumOptions&  opts = {});

}   // namespace spectra
