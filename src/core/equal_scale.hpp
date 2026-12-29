#pragma once

// equal_scale.hpp — limits with which a unit is as long on y as it is on x.

#include <algorithm>
#include <cmath>
#include <spectra/axes.hpp>
#include <utility>

namespace spectra
{

// Limits that show the box (x, y) at the same scale on both axes of a plot area
// of `w` x `h` pixels: the axis with room to spare is widened around its centre.
// A box or a plot area without a size counts as 1 (a vehicle that never moved).
[[nodiscard]] inline std::pair<AxisLimits, AxisLimits> equal_scale_limits(const AxisLimits& x,
                                                                          const AxisLimits& y,
                                                                          float             w,
                                                                          float             h)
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

}   // namespace spectra
