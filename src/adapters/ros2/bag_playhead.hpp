#pragma once

// bag_playhead — the pixel <-> bag-time mapping and the hit test behind the
// playhead line on bag plots.
//
// Pure functions without any UI types, so the click-to-seek and drag-to-scrub
// logic can be tested without a window.  A plot's X axis is bag time in seconds
// from the bag start; `PlotXAxis` carries the axes' pixel rectangle (left edge
// and width) and its visible X range.

#include <algorithm>
#include <cmath>

namespace spectra::adapters::ros2
{

struct PlotXAxis
{
    double left_px{0.0};    // left edge of the plot area, in pixels
    double width_px{0.0};   // width of the plot area, in pixels
    double x_min{0.0};      // bag time at the left edge, in seconds
    double x_max{1.0};      // bag time at the right edge, in seconds

    bool valid() const
    {
        return std::isfinite(left_px) && std::isfinite(width_px) && std::isfinite(x_min)
               && std::isfinite(x_max) && width_px > 0.0 && x_max > x_min;
    }
};

// A mouse press within this many pixels of the playhead line grabs it.
inline constexpr double PLAYHEAD_GRAB_PX = 8.0;

// Pixel column of bag time `t_sec`.  Not clipped: the result can lie outside the
// plot when `t_sec` is outside the visible range.  NaN for an invalid axis.
inline double playhead_pixel_x(const PlotXAxis& axis, double t_sec)
{
    if (!axis.valid())
        return std::nan("");
    return axis.left_px + (t_sec - axis.x_min) / (axis.x_max - axis.x_min) * axis.width_px;
}

// True when bag time `t_sec` falls inside the visible X range.
inline bool playhead_visible(const PlotXAxis& axis, double t_sec)
{
    return axis.valid() && t_sec >= axis.x_min && t_sec <= axis.x_max;
}

// Bag time under pixel column `px`, clamped to [0, duration_sec].  NaN for an
// invalid axis.
inline double pixel_to_bag_time(const PlotXAxis& axis, double px, double duration_sec)
{
    if (!axis.valid())
        return std::nan("");
    const double t = axis.x_min + (px - axis.left_px) / axis.width_px * (axis.x_max - axis.x_min);
    return std::clamp(t, 0.0, std::max(0.0, duration_sec));
}

// True when a press at pixel column `mouse_px` is on the playhead line (within
// `tolerance_px`) and the line is visible.
inline bool playhead_hit(const PlotXAxis& axis,
                         double           playhead_sec,
                         double           mouse_px,
                         double           tolerance_px = PLAYHEAD_GRAB_PX)
{
    if (!playhead_visible(axis, playhead_sec))
        return false;
    return std::abs(mouse_px - playhead_pixel_x(axis, playhead_sec)) <= tolerance_px;
}

// Bag time one keyboard step (Left / Right) moves the playhead: 1 % of the
// visible X span, at least `min_step_sec`.  `fallback_span_sec` is used when the
// axis is invalid.
inline double playhead_key_step(const PlotXAxis& axis,
                                double           fallback_span_sec,
                                double           min_step_sec = 0.001)
{
    const double span = axis.valid() ? axis.x_max - axis.x_min : fallback_span_sec;
    return std::max(min_step_sec, 0.01 * span);
}

}   // namespace spectra::adapters::ros2
