#pragma once

#include <cmath>
#include <format>
#include <string>

#include "core/axis_scale.hpp"

namespace spectra
{

// Zoom factor of a view against the one it is measured from (1: the same span,
// 2: half of it).  Measured on screen: decades on a log axis.  1 when there is
// nothing to compare with, such as the fit of a plot holding only reference
// lines drawn as plain series, which run from -1e12 to 1e12.
inline double view_zoom_level(ScaleType scale, const AxisLimits& view, const AxisLimits& reference)
{
    if (reference.min <= -1e11 && reference.max >= 1e11)
        return 1.0;
    const AxisLimits v    = axis_space_limits(scale, view);
    const AxisLimits r    = axis_space_limits(scale, reference);
    const double     zoom = std::abs(r.max - r.min) / std::abs(v.max - v.min);
    return std::isfinite(zoom) && zoom > 0.0 ? zoom : 1.0;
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
