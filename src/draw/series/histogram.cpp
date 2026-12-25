#include <spectra/series_stats.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto&  s     = series_module::as<HistogramSeries>(view);
    const auto&  edges = s.bin_edges();
    const double bin   = edges.size() > 1 ? edges[1] - edges[0] : 0.0;
    series_module::stat_fill(out,
                             "histogram",
                             view,
                             s.fill_style(),
                             s.fill_vertex_count(),
                             s.point_count(),
                             bin * view.px_per_x);
}

}   // namespace

const SeriesModule HISTOGRAM_MODULE = {
    .name         = "histogram",
    .matches      = series_module::matches<HistogramSeries>,
    .geometry     = series_module::outline_and_fill<HistogramSeries>,
    .build        = build,
    .rebuild      = series_module::rebuild<HistogramSeries>,
    .rebuilt_copy = series_module::rebuilt_copy<HistogramSeries>,
};

}   // namespace spectra
