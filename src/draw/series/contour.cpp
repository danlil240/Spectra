#include <spectra/series_image.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

SeriesGeometry geometry(const Series& s)
{
    const auto&    contour = static_cast<const ContourSeries&>(s);
    SeriesGeometry g;
    g.x       = contour.x_data();
    g.y       = contour.y_data();
    g.x_shift = contour.x_origin();
    g.y_shift = contour.y_origin();
    return g;
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s     = series_module::as<ContourSeries>(view);
    const auto& style = s.plot_style();
    if (!style.has_line() || s.point_count() < 2)
        return;
    if (!s.uses_colormap())
    {
        out.polyline("contour", 0, s.point_count(), view.color, s.width(), style.line_style);
        return;
    }
    // One line per level, each in its colormap colour.
    for (const auto& r : s.level_ranges())
        if (r.point_count > 1)
            out.polyline("contour",
                         r.first_point,
                         r.point_count,
                         series_module::faded(view.shown(s.level_color(r.level)), view.color.a),
                         s.width(),
                         style.line_style);
}

}   // namespace

// Every ContourSeries setter regenerates the geometry, so it is never stale.
const SeriesModule CONTOUR_MODULE = {
    .name     = "contour",
    .matches  = series_module::matches<ContourSeries>,
    .geometry = geometry,
    .build    = build,
};

}   // namespace spectra
