#include <limits>
#include <spectra/chunked_series.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

// Points taken from the level-of-detail cache for the whole series.
constexpr size_t MAX_POINTS = 65536;

SeriesGeometry geometry(const Series& s)
{
    constexpr float ALL = std::numeric_limits<float>::max();
    auto points = static_cast<const ChunkedLineSeries&>(s).visible_data(-ALL, ALL, MAX_POINTS);
    SeriesGeometry g;
    g.owned[0] = std::move(points.x);
    g.owned[1] = std::move(points.y);
    g.x        = g.owned[0];
    g.y        = g.owned[1];
    return g;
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
        out.markers("line", 0, s.point_count(), view.color, style.marker_size, style.marker_style)
            .samples = true;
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
    .name     = "chunked line",
    .matches  = series_module::matches<ChunkedLineSeries>,
    .geometry = geometry,
    .build    = build,
    .halo     = halo,
};

}   // namespace spectra
