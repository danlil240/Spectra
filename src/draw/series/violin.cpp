#include <spectra/series_stats.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<ViolinSeries>(view);
    series_module::stat_fill(out,
                             "violin",
                             view,
                             s.fill_style(),
                             s.fill_vertex_count(),
                             s.point_count());
}

}   // namespace

const SeriesModule VIOLIN_MODULE = {
    .name         = "violin",
    .matches      = series_module::matches<ViolinSeries>,
    .geometry     = series_module::outline_and_fill<ViolinSeries>,
    .build        = build,
    .rebuild      = series_module::rebuild<ViolinSeries>,
    .rebuilt_copy = series_module::rebuilt_copy<ViolinSeries>,
};

}   // namespace spectra
