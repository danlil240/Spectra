#pragma once

// Subplot kinds of spectra-px4 and the pure data step behind the two that are
// not value-against-time: no ImGui, no Figure, so it is tested directly.
//
//   Time        every field is plotted against its log time (the default).
//   Spectrum    X = frequency [Hz], Y = Welch PSD [dB], one line per field.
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
    Trajectory
};

// Key stored in sessions and presets: "time", "spectrum", "trajectory".
inline const char* subplot_kind_name(SubplotKind kind)
{
    switch (kind)
    {
        case SubplotKind::Spectrum:
            return "spectrum";
        case SubplotKind::Trajectory:
            return "trajectory";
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
