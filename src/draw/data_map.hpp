#pragma once

// The 2D data -> pixel mapping of a vector export: the viewport rectangle and
// the axis-space limits every emitter maps through.  It lives in draw/ because
// the recorded marker series (draw/draw_list.hpp) carries it; io/ uses it too.

#include <span>

#include "core/axis_scale.hpp"

namespace spectra
{

// Data -> SVG pixel coordinates.  SVG is Y-down, data is Y-up.  Limits are in
// axis space (log of the data on log axes).
struct DataMap2D
{
    float     vp_x, vp_y, vp_w, vp_h;
    double    x_min, x_max, y_min, y_max;
    ScaleType xscale = ScaleType::Linear;
    ScaleType yscale = ScaleType::Linear;

    [[nodiscard]] double map_x(double data_x) const
    {
        double range = x_max - x_min;
        if (range == 0.0)
            range = 1.0;
        return vp_x + (to_axis_space(xscale, data_x) - x_min) / range * vp_w;
    }

    [[nodiscard]] double map_y(double data_y) const
    {
        double range = y_max - y_min;
        if (range == 0.0)
            range = 1.0;
        return vp_y + (1.0 - (to_axis_space(yscale, data_y) - y_min) / range) * vp_h;
    }
};

// Markers at the points of a series, mapped to pixels when drawn: the spans
// borrow the series' data, which must outlive every replay of a list holding it.
struct MarkerSeries
{
    std::span<const float> x, y;
    DataMap2D              map;
    double                 x_offset = 0.0, y_offset = 0.0;
    double                 margin = 0.0;   // a point this far outside the viewport is still drawn
};

}   // namespace spectra