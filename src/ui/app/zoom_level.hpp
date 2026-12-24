#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <string>

#include "data/block_bounds.hpp"
#include "data/sample_view.hpp"

namespace spectra
{

// Coordinates at or beyond this magnitude are reference-line sentinels, not
// data: Axes::axhline()/axvline() and the Python hline()/vline() helpers draw
// their lines out to +-1e12 so they span any view.
inline constexpr float ZOOM_EXTENT_SENTINEL = 1e11f;

// Grow [lo, hi] to cover the finite, non-sentinel values of @p values.
// Used for the status-bar zoom: an infinite reference line must not count as
// data extent (it made a plain plot read "Zoom: 1.40e+13%").
inline void accumulate_zoom_extent(std::span<const float> values, float& lo, float& hi)
{
    for (float v : values)
    {
        if (!std::isfinite(v) || std::fabs(v) >= ZOOM_EXTENT_SENTINEL)
            continue;
        if (v < lo)
            lo = v;
        if (v > hi)
            hi = v;
    }
}

// The same from the known bounds of the values; reads them only when there is a
// sentinel among them.
inline void accumulate_zoom_extent(const data::SampleView& values,
                                   const data::Bounds&     bounds,
                                   float&                  lo,
                                   float&                  hi)
{
    if (!bounds.has)
        return;
    if (std::max(std::fabs(bounds.min), std::fabs(bounds.max)) < ZOOM_EXTENT_SENTINEL)
    {
        lo = std::min(lo, static_cast<float>(bounds.min));
        hi = std::max(hi, static_cast<float>(bounds.max));
        return;
    }
    for (size_t i = 0; i < values.size(); ++i)
    {
        const auto v = static_cast<float>(values[i]);
        accumulate_zoom_extent(std::span(&v, 1), lo, hi);
    }
}

// Names the data an axes shows: other axes, other series and changed samples
// give another key.  Extents kept under one key are not another plot's.
inline std::uint64_t zoom_data_key(const Axes& axes)
{
    std::uint64_t key = 1469598103934665603ULL;
    const auto    add = [&key](std::uint64_t v) { key = (key ^ v) * 1099511628211ULL; };
    add(reinterpret_cast<std::uintptr_t>(&axes));
    for (const auto& s : axes.series())
    {
        if (!s)
            continue;
        add(s->instance_id());
        add(s->change_generation());
    }
    return key;
}

// Fraction of the data range that autoscale adds on each side of an axis in
// the Fit/Padded modes (mirrors finalize_extent() in src/core/axes.cpp).
inline constexpr double AUTOSCALE_PAD_FRACTION = 0.05;

// Zoom level reported by the status bar ("Zoom: N%"), as a factor.
//
// The view counts as unzoomed (1.0) whenever it frames the data the way
// autoscale does: anywhere from a tight fit (view == data extent) up to the
// padded fit (data extent plus @p pad_fraction on each side).  Without this
// band a freshly autoscaled plot read "Zoom: 91%" because the 5% padding made
// the view wider than the raw data.  Zooming in past the tight fit gives a
// factor > 1, zooming out past the padded fit a factor < 1; the function is
// continuous at both edges.
//
// Returns 1.0 when either range is not positive (nothing to compare).
inline double zoom_level_for_ranges(double data_range,
                                    double view_range,
                                    double pad_fraction = AUTOSCALE_PAD_FRACTION)
{
    if (!(data_range > 0.0) || !(view_range > 0.0))
        return 1.0;
    if (view_range < data_range)
        return data_range / view_range;
    const double padded_range = data_range * (1.0 + 2.0 * pad_fraction);
    if (view_range > padded_range)
        return padded_range / view_range;
    return 1.0;
}

// Status-bar zoom chip text for the horizontal (@p zx) and vertical (@p zy)
// zoom factors: empty while neither axis is zoomed, "Zoom 3.5×" when both
// are zoomed alike, else the zoomed axes by name ("Zoom Y 3.0×",
// "Zoom X 3.5×  Y 2.0×").  A Y-only zoom used to show nothing (S3-17).
inline std::string zoom_chip_label(double zx, double zy)
{
    auto zoomed = [](double z) { return std::isfinite(z) && std::abs(z - 1.0) > 0.005; };
    auto number = [](double z)
    {
        if (z >= 1e4 || z < 1e-3)
            return std::format("{:.1e}\u00d7", z);
        if (z >= 10.0)
            return std::format("{:.0f}\u00d7", z);
        return std::format("{:.2g}\u00d7", z);
    };
    const bool x = zoomed(zx);
    const bool y = zoomed(zy);
    if (!x && !y)
        return {};
    if (x && y && std::abs(zx / zy - 1.0) <= 0.02)
        return "Zoom " + number(zx);
    if (x && y)
        return "Zoom X " + number(zx) + "  Y " + number(zy);
    return x ? "Zoom X " + number(zx) : "Zoom Y " + number(zy);
}

}   // namespace spectra
