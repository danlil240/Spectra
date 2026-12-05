#pragma once

// Subplot kinds of spectra-px4 and the pure data step behind the ones that are
// not value-against-time: no ImGui, no Figure, so it is tested directly.
//
//   Time        every field is plotted against its log time (the default).
//   Spectrum    X = frequency [Hz], Y = Welch PSD [dB], one line per field.
//   Spectrogram X = log time, Y = frequency [Hz], colour = PSD [dB], of the
//               group's first field.  It shares the time axis of the Time plots.
//   Trajectory  X = one field, Y = another.  A group's fields are consumed in
//               pairs: fields[0] is X and fields[1] is Y of track 1, fields[2]
//               and [3] are track 2, and so on.  Y is resampled onto X's times.
//
// Header only (inline), like px4_spectrum.hpp.

#include "px4_derived.hpp"
#include "px4_spectrum.hpp"

#include <spectra/axes.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra::adapters::px4
{

enum class SubplotKind
{
    Time,
    Spectrum,
    Trajectory,
    Spectrogram
};

// True for the kinds whose X axis is the log time: they follow the time origin, the linked X
// range and "centre on time".
inline constexpr bool has_time_axis(SubplotKind kind)
{
    return kind == SubplotKind::Time || kind == SubplotKind::Spectrogram;
}

// Key stored in sessions and presets: "time", "spectrum", "trajectory", "spectrogram".
inline const char* subplot_kind_name(SubplotKind kind)
{
    switch (kind)
    {
        case SubplotKind::Spectrum:
            return "spectrum";
        case SubplotKind::Trajectory:
            return "trajectory";
        case SubplotKind::Spectrogram:
            return "spectrogram";
        case SubplotKind::Time:
            break;
    }
    return "time";
}

// Unknown or empty text is Time, so files written by other versions still load.
inline SubplotKind subplot_kind_from_name(std::string_view name)
{
    if (name == "spectrum")
        return SubplotKind::Spectrum;
    if (name == "trajectory")
        return SubplotKind::Trajectory;
    if (name == "spectrogram")
        return SubplotKind::Spectrogram;
    return SubplotKind::Time;
}

// ---------------------------------------------------------------------------
// Spectrum
// ---------------------------------------------------------------------------

struct SpectrumSeries
{
    std::vector<double> frequency_hz;
    std::vector<float>  db;      // 10 * log10(PSD), floored at kSpectrumFloorDb
    std::string         error;   // empty on success
    bool                irregular_sampling{false};

    bool ok() const noexcept { return error.empty() && !db.empty(); }
};

inline constexpr float kSpectrumFloorDb = -200.0f;

// Welch PSD of `values` sampled at `t_seconds`, in dB.  Too-short input gives
// an error and no data.
[[nodiscard]] inline SpectrumSeries spectrum_series(std::span<const double> t_seconds,
                                                    std::span<const float>  values)
{
    SpectrumSeries  out;
    const PsdResult psd = px4_psd(t_seconds, values);
    if (!psd.ok())
    {
        out.error = psd.error.empty() ? std::string("no spectrum") : psd.error;
        return out;
    }
    out.irregular_sampling = psd.irregular_sampling;
    out.frequency_hz       = psd.frequency_hz;
    out.db.resize(psd.psd.size());
    for (size_t i = 0; i < psd.psd.size(); ++i)
    {
        const double p = psd.psd[i];
        const double d = p > 0.0 ? 10.0 * std::log10(p) : static_cast<double>(kSpectrumFloorDb);
        out.db[i] =
            std::isfinite(d) ? std::max(static_cast<float>(d), kSpectrumFloorDb) : kSpectrumFloorDb;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Spectrogram
// ---------------------------------------------------------------------------

// A spectrogram as a regular image: every column is `(t1 - t0) / cols` seconds wide.
struct SpectrogramImage
{
    std::vector<float> db;   // row-major, row 0 = highest frequency; NaN where the log has a gap
    size_t             cols{0};
    size_t             rows{0};
    double             t0{0.0};   // outer edges of the image: seconds on the log's clock ...
    double             t1{0.0};
    double             f0{0.0};   // ... and Hz
    double             f1{0.0};
    float              db_min{0.0f};   // colour range
    float              db_max{0.0f};
    std::string        error;   // empty on success

    bool ok() const noexcept { return error.empty() && !db.empty(); }
};

// Images wider than this are not supported by every GPU.
inline constexpr size_t kSpectrogramMaxColumns = 4096;
// The colour range spans at most this much below the strongest cell.
inline constexpr float kSpectrogramRangeDb = 100.0f;

// Segment length for `n` samples: about as many time columns as frequency rows, so neither
// axis is too coarse (the Welch default has long segments and only about seven columns).
// 0 when the series is too short (fewer than 64 samples).
inline size_t spectrogram_nperseg(size_t n)
{
    if (n < 64)
        return 0;
    const double target = 2.0 * std::sqrt(static_cast<double>(n));
    size_t       p      = 16;
    while (p < 4096 && static_cast<double>(p * 2) <= target)
        p *= 2;
    return p;
}

// The samples with one NaN inside every pause longer than `samples` sample periods.  Segments
// with a NaN are skipped, so no segment joins the data before and after such a pause.
inline std::pair<std::vector<double>, std::vector<float>> mark_gaps(std::span<const double> t,
                                                                    std::span<const float>  v,
                                                                    double                  samples)
{
    const size_t        n = std::min(t.size(), v.size());
    std::vector<double> steps;
    for (size_t i = 1; i < n; ++i)
        if (t[i] > t[i - 1])
            steps.push_back(t[i] - t[i - 1]);
    double longest = std::numeric_limits<double>::infinity();
    if (!steps.empty())
    {
        const auto mid = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
        std::nth_element(steps.begin(), mid, steps.end());
        longest = *mid * samples;
    }
    std::pair<std::vector<double>, std::vector<float>> out;
    out.first.reserve(n);
    out.second.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        if (i > 0 && t[i] - t[i - 1] > longest)
        {
            out.first.push_back(0.5 * (t[i - 1] + t[i]));
            out.second.push_back(std::numeric_limits<float>::quiet_NaN());
        }
        out.first.push_back(t[i]);
        out.second.push_back(v[i]);
    }
    return out;
}

[[nodiscard]] inline SpectrogramImage spectrogram_image(std::span<const double> t_seconds,
                                                        std::span<const float>  values)
{
    SpectrogramImage   out;
    Px4SpectrumOptions opts;
    opts.nperseg = spectrogram_nperseg(values.size());
    const auto [gap_t, gap_v] =
        mark_gaps(t_seconds, values, 0.5 * static_cast<double>(opts.nperseg));
    const SpectrogramResult r = px4_spectrogram(gap_t, gap_v, opts);
    if (!r.ok())
    {
        out.error = r.error.empty() ? std::string("no spectrogram") : r.error;
        return out;
    }

    // The columns of the result are one segment apart in samples, not in time: after a dropout
    // they are further apart.  The image has columns of equal width, so a gap stays a gap.
    const double step  = static_cast<double>(r.nperseg) * (1.0 - opts.overlap) / r.sample_rate_hz;
    const double first = r.time_s.front();
    const double span  = std::max(0.0, r.time_s.back() - first);
    const double want  = std::floor(span / step + 0.5) + 1.0;
    out.cols = want < static_cast<double>(kSpectrogramMaxColumns) ? static_cast<size_t>(want)
                                                                  : kSpectrogramMaxColumns;
    const double width = out.cols > 1 ? span / static_cast<double>(out.cols - 1) : step;
    out.rows           = r.rows;
    out.t0             = first - 0.5 * width;
    out.t1             = first + (static_cast<double>(out.cols) - 0.5) * width;
    const double df    = r.sample_rate_hz / static_cast<double>(r.nfft);
    out.f0             = -0.5 * df;
    out.f1             = r.frequency_hz.front() + 0.5 * df;

    out.db.assign(out.rows * out.cols, std::numeric_limits<float>::quiet_NaN());
    size_t src = 0;
    for (size_t c = 0; c < out.cols; ++c)
    {
        const double t = first + static_cast<double>(c) * width;
        while (src + 1 < r.cols && std::abs(r.time_s[src + 1] - t) <= std::abs(r.time_s[src] - t))
            ++src;
        if (std::abs(r.time_s[src] - t) > std::max(width, step))
            continue;
        for (size_t row = 0; row < out.rows; ++row)
            out.db[row * out.cols + c] = r.db[row * r.cols + src];
    }

    // Colours from the 5th percentile to the maximum: a constant stretch is at the -300 dB
    // floor and would leave no contrast for the rest.
    std::vector<float> sorted;
    sorted.reserve(out.db.size());
    for (float v : out.db)
        if (std::isfinite(v))
            sorted.push_back(v);
    if (sorted.empty())
    {
        out.error = "no spectrogram";
        return out;
    }
    const auto low = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 20);
    std::nth_element(sorted.begin(), low, sorted.end());
    const float p5 = *low;
    out.db_max     = *std::max_element(low, sorted.end());
    out.db_min     = std::max(p5, out.db_max - kSpectrogramRangeDb);
    if (!(out.db_min < out.db_max))
        out.db_min = out.db_max - 1.0f;
    return out;
}

// ---------------------------------------------------------------------------
// Trajectory
// ---------------------------------------------------------------------------

struct TrajectorySeries
{
    std::vector<double> x;
    std::vector<float>  y;
};

// Pairs the field (tx, x) with (ty, y): y is linearly resampled onto tx and
// the samples outside the overlap of the two time ranges (where the resample
// has no value) are dropped.  Empty when either input is empty.
[[nodiscard]] inline TrajectorySeries trajectory_series(std::span<const double> tx,
                                                        std::span<const float>  x,
                                                        std::span<const double> ty,
                                                        std::span<const float>  y)
{
    TrajectorySeries out;
    const size_t     nx = std::min(tx.size(), x.size());
    const size_t     ny = std::min(ty.size(), y.size());
    if (nx == 0 || ny == 0)
        return out;

    const std::vector<float> y_on_x =
        resample_linear(SignalView{ty.first(ny), y.first(ny)}, tx.first(nx));
    out.x.reserve(nx);
    out.y.reserve(nx);
    for (size_t i = 0; i < nx && i < y_on_x.size(); ++i)
    {
        if (!std::isfinite(x[i]) || !std::isfinite(y_on_x[i]))
            continue;
        out.x.push_back(static_cast<double>(x[i]));
        out.y.push_back(y_on_x[i]);
    }
    return out;
}

// Limits that show the box (x, y) at the same scale on both axes of a plot area
// of `w` x `h` pixels: the axis with room to spare is widened around its centre.
// A box or a plot area without a size counts as 1 (a vehicle that never moved).
[[nodiscard]] inline std::pair<spectra::AxisLimits, spectra::AxisLimits>
equal_scale_limits(const spectra::AxisLimits& x, const spectra::AxisLimits& y, float w, float h)
{
    const auto   usable = [](double v) { return std::isfinite(v) && v > 0.0; };
    const double pw     = usable(w) ? static_cast<double>(w) : 1.0;
    const double ph     = usable(h) ? static_cast<double>(h) : 1.0;
    const double sx     = x.max - x.min;
    const double sy     = y.max - y.min;
    double       scale  = std::max(sx / pw, sy / ph);   // units per pixel
    if (!usable(scale))
        scale = 1.0 / std::min(pw, ph);
    const double cx = 0.5 * (x.min + x.max);
    const double cy = 0.5 * (y.min + y.max);
    return {{cx - 0.5 * scale * pw, cx + 0.5 * scale * pw},
            {cy - 0.5 * scale * ph, cy + 0.5 * scale * ph}};
}

// Keeps the items whose pair partner (index ^ 1, in the original numbering
// `orig`) is also kept, so a field dropped from a Trajectory group takes its
// partner with it and an odd leftover goes too.  `orig[i]` is the position
// `items[i]` had in the group before any field was dropped.
template <typename T>
void keep_complete_pairs(std::vector<T>& items, std::vector<size_t>& orig)
{
    std::vector<T>      kept;
    std::vector<size_t> kept_orig;
    for (size_t i = 0; i < items.size(); ++i)
    {
        const size_t partner = orig[i] ^ size_t { 1 };
        if (std::find(orig.begin(), orig.end(), partner) == orig.end())
            continue;
        kept.push_back(std::move(items[i]));
        kept_orig.push_back(orig[i]);
    }
    items = std::move(kept);
    orig  = std::move(kept_orig);
}

}   // namespace spectra::adapters::px4
