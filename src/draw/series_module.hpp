#pragma once

// Series modules: everything the renderer and the vector export need to know
// about one 2D series type, in one file per type (draw/series/).
//
// A new type is a new file there plus a line in the table of
// series_module.cpp.  Plugin series bring their own draw and export functions
// (CustomSeries); 3D series have their own modules (draw/series3d_module.hpp).

#include <memory>
#include <span>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "draw/series_draws.hpp"

namespace spectra
{

// The arrays the primitives index.  Coordinates are the series' stored floats
// (add Series::x_offset() / y_offset()).  Spans borrow from the series, or from
// `owned` when it has no contiguous points to lend.
struct SeriesGeometry
{
    SeriesGeometry()                                 = default;
    SeriesGeometry(SeriesGeometry&&)                 = default;
    SeriesGeometry& operator=(SeriesGeometry&&)      = default;
    SeriesGeometry(const SeriesGeometry&)            = delete;   // spans into `owned`
    SeriesGeometry& operator=(const SeriesGeometry&) = delete;

    std::span<const float> x, y;
    std::span<const float> fill;   // interleaved x, y, alpha
    std::span<const float> outlier_x, outlier_y;
    std::span<const float> values;   // one per point: colour it through a colormap

    std::vector<float> owned[2];
};

// How a series is being looked at.
struct SeriesView
{
    const Series& series;           // with current geometry
    Color         color;            // as drawn (theme, overrides, dimming), alpha included
    Color         background;       // plot canvas
    float         opacity = 1.0f;   // of the series, for types without a colour
    int           part    = -1;     // list only this one (3D shapes: a colour range)

    // Applied to colours a series picks itself, such as colormap levels (the
    // renderer's colour vision preview); null leaves them as they are.
    Color (*recolor)(const void* ctx, const Color& c) = nullptr;
    const void* recolor_ctx                           = nullptr;

    [[nodiscard]] Color shown(const Color& c) const
    {
        return recolor ? recolor(recolor_ctx, c) : c;
    }
};

struct SeriesModule
{
    const char* name;

    bool (*matches)(const Series&);
    SeriesGeometry (*geometry)(const Series&);
    // Lists what the series draws, in drawing order.
    void (*build)(const SeriesView&, SeriesDraws&);

    // Optional (null: not needed by the type).

    // Regenerates geometry() from the series' data.
    void (*rebuild)(Series&) = nullptr;
    // A copy with regenerated geometry when the series' own may be stale (an
    // export can run before the first render), else null.
    std::unique_ptr<Series> (*rebuilt_copy)(const Series&) = nullptr;
    // Accent highlight drawn under the selected series; view.color is the accent.
    void (*halo)(const SeriesView&, SeriesDraws&) = nullptr;
    // Data units per pixel, for parts sized in pixels.  True: rebuild.
    bool (*set_pixel_scale)(Series&, float data_per_px_x, float data_per_px_y) = nullptr;
};

// The module that draws `series`, or null.
const SeriesModule* find_series_module(const Series& series);

}   // namespace spectra
