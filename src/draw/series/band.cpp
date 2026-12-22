#include <spectra/series_stats.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<BandSeries>(view);
    out.fill("band", 0, s.fill_vertex_count(), series_module::faded(view.color, s.fill_opacity()));
    if (s.show_edges() && s.edge_width() > 0.0f && s.point_count() > 1)
        out.polyline("band", 0, s.point_count(), view.color, s.edge_width());
}

}   // namespace

const SeriesModule BAND_MODULE = {
    .name         = "band",
    .matches      = series_module::matches<BandSeries>,
    .geometry     = series_module::outline_and_fill<BandSeries>,
    .build        = build,
    .rebuild      = series_module::rebuild<BandSeries>,
    .rebuilt_copy = series_module::rebuilt_copy<BandSeries>,
};

}   // namespace spectra
