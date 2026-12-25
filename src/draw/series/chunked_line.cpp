#include <limits>
#include <spectra/chunked_series.hpp>
#include <vector>

#include "core/data_origin.hpp"
#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

// Most points drawn at once.
constexpr size_t MAX_POINTS = 65536;

SeriesGeometry geometry_in(const Series& series, double x_min, double x_max)
{
    const auto&    s = static_cast<const ChunkedLineSeries&>(series);
    SeriesGeometry g;
    if (s.point_count() <= MAX_POINTS && !s.has_doubles())
    {
        g.owned[0] = s.x_range(0, s.point_count());
        g.owned[1] = s.y_range(0, s.point_count());
    }
    else
    {
        const auto          points = s.visible_points(x_min, x_max, MAX_POINTS);
        std::vector<double> xs;
        std::vector<double> ys;
        xs.reserve(points.size());
        ys.reserve(points.size());
        for (const size_t i : points)
        {
            xs.push_back(s.x_at(i));
            ys.push_back(s.y_at(i));
        }
        if (s.has_doubles())
        {
            g.x_shift = detail::choose_data_origin(xs);
            g.y_shift = detail::choose_data_origin(ys);
        }
        g.owned[0] = detail::to_float_offsets(xs, g.x_shift);
        g.owned[1] = detail::to_float_offsets(ys, g.y_shift);
        g.of_view  = true;
    }
    g.x = g.owned[0];
    g.y = g.owned[1];
    return g;
}

SeriesGeometry geometry(const Series& s)
{
    constexpr double ALL = std::numeric_limits<double>::infinity();
    return geometry_in(s, -ALL, ALL);
}

// The counts are those of the series; geometry() may have fewer points.
void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s     = series_module::as<ChunkedLineSeries>(view);
    const auto& style = s.plot_style();
    if (style.has_line() && s.point_count() >= 2)
        out.polyline("line", 0, s.point_count(), view.color, s.width(), style.line_style).samples =
            true;
    if (style.has_marker() && s.point_count() > 0)
    {
        auto& p = out.markers("line",
                              0,
                              s.point_count(),
                              view.color,
                              style.marker_size,
                              style.marker_style);
        if (style.has_line())
            p.marker_fill = view.background;
        p.samples = true;
    }
}

void halo(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<ChunkedLineSeries>(view);
    series_module::line_halo(out,
                             view.color,
                             s.point_count(),
                             s.width(),
                             s.plot_style().has_line());
}

}   // namespace

const SeriesModule CHUNKED_LINE_MODULE = {
    .name        = "chunked line",
    .matches     = series_module::matches<ChunkedLineSeries>,
    .geometry    = geometry,
    .build       = build,
    .geometry_in = geometry_in,
    .halo        = halo,
};

}   // namespace spectra
