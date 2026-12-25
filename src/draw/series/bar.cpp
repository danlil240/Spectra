#include <spectra/series_stats.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto&  s = series_module::as<BarSeries>(view);
    const double scale =
        s.orientation() == BarOrientation::Vertical ? view.px_per_x : view.px_per_y;
    series_module::stat_fill(out,
                             "bar",
                             view,
                             s.fill_style(),
                             s.fill_vertex_count(),
                             s.point_count(),
                             s.drawn_width() * scale);
}

}   // namespace

const SeriesModule BAR_MODULE = {
    .name         = "bar",
    .matches      = series_module::matches<BarSeries>,
    .geometry     = series_module::outline_and_fill<BarSeries>,
    .build        = build,
    .rebuild      = series_module::rebuild<BarSeries>,
    .rebuilt_copy = series_module::rebuilt_copy<BarSeries>,
};

}   // namespace spectra
