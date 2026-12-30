#pragma once

// Series modules: everything the renderer and the vector export need to know
// about one 2D series type, in one file per type (draw/series/).
//
// A new type is a new file there plus a line in the table of
// series_module.cpp.  Plugin series bring their own draw and export functions
// (CustomSeries); 3D series have their own modules (draw/series3d_module.hpp).

#include <memory>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "core/series_columns.hpp"
#include "data/sample_view.hpp"
#include "draw/series_draws.hpp"

namespace spectra
{

// The arrays the primitives index.  Coordinates are relative to x_origin() /
// y_origin().  Views borrow from the series, or from `owned` when it has no
// such points to lend.
struct SeriesGeometry
{
    SeriesGeometry()                                 = default;
    SeriesGeometry(SeriesGeometry&&)                 = default;
    SeriesGeometry& operator=(SeriesGeometry&&)      = default;
    SeriesGeometry(const SeriesGeometry&)            = delete;   // spans into `owned`
    SeriesGeometry& operator=(const SeriesGeometry&) = delete;

    data::SampleView       x, y;
    std::span<const float> fill;   // interleaved x, y, alpha
    std::span<const float> outlier_x, outlier_y;
    std::span<const float> values;   // one per point: colour it through a colormap

    std::vector<float> owned[2];

    // Added to the series offsets.  Points stored in double precision are given
    // relative to a value near them, which floats resolve.
    double x_shift = 0.0;
    double y_shift = 0.0;

    // Where the points are in the stream of the series' appends: with the same
    // edition as before, only the new ones have to be uploaded.
    StreamPosition stream;

    // Only the points of the x range that was asked for: ask again when the view
    // moves.
    bool of_view = false;

    [[nodiscard]] double x_origin(const Series& s) const { return s.x_offset() + x_shift; }
    [[nodiscard]] double y_origin(const Series& s) const { return s.y_offset() + y_shift; }
};

// How a series is being looked at.
struct SeriesView
{
    const Series& series;           // with current geometry
    Color         color;            // as drawn (theme, overrides, dimming), alpha included
    Color         background;       // plot canvas
    float         opacity = 1.0f;   // of the series, for types without a colour
    int           part    = -1;     // list only this one (3D shapes: a colour range)
    // Pixels per data unit of 2D axes; 0 where it is not the same everywhere.
    double px_per_x = 0.0;
    double px_per_y = 0.0;

    // Applied to colours a series picks itself, such as colormap levels (the
    // renderer's colour vision preview); null leaves them as they are.
    Color (*recolor)(const void* ctx, const Color& c) = nullptr;
    const void* recolor_ctx                           = nullptr;

    [[nodiscard]] Color shown(const Color& c) const
    {
        return recolor ? recolor(recolor_ctx, c) : c;
    }
};

// What a pixel is on 2D axes, for parts sized in pixels.
struct PixelScale
{
    ScaleType xscale = ScaleType::Linear;
    ScaleType yscale = ScaleType::Linear;
    // Units per pixel, those in which the axis is linear (core/axis_scale.hpp): data
    // units on a linear axis, decades on a log one.  0: not known.
    double x_per_px = 0.0;
    double y_per_px = 0.0;
    // Data units per pixel, on average over a nonlinear axis.
    double data_per_px_x = 0.0;
    double data_per_px_y = 0.0;
    // Pixels per pixel of size (Renderer::stroke_scale).
    float stroke_scale = 1.0f;
};

struct SeriesModule
{
    const char* name;

    bool (*matches)(const Series&);
    SeriesGeometry (*geometry)(const Series&);
    // Lists what the series draws, in drawing order.
    void (*build)(const SeriesView&, SeriesDraws&);

    // Optional (null: not needed by the type).

    // geometry() for a view from x_min to x_max (absolute), for types with more
    // points than can be drawn.
    SeriesGeometry (*geometry_in)(const Series&, double x_min, double x_max) = nullptr;
    // Regenerates geometry() from the series' data.
    void (*rebuild)(Series&) = nullptr;
    // A copy with regenerated geometry when the series' own may be stale (an
    // export can run before the first render) or is for another scale, else null.
    std::unique_ptr<Series> (*rebuilt_copy)(const Series&, const PixelScale&) = nullptr;
    // Accent highlight drawn under the selected series; view.color is the accent.
    void (*halo)(const SeriesView&, SeriesDraws&) = nullptr;
    // The scale the series is drawn at, for parts sized in pixels.  True: rebuild.
    bool (*set_pixel_scale)(Series&, const PixelScale&) = nullptr;
};

// The points of `series` to draw in a view from x_min to x_max.
inline SeriesGeometry geometry_in_view(const SeriesModule& module,
                                       const Series&       series,
                                       double              x_min,
                                       double              x_max)
{
    return module.geometry_in ? module.geometry_in(series, x_min, x_max) : module.geometry(series);
}

// The module that draws `series`, or null.
const SeriesModule* find_series_module(const Series& series);

}   // namespace spectra
