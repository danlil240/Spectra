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

bool set_pixel_scale(Series& s, const PixelScale& px)
{
    return static_cast<BarSeries&>(s).set_pixel_scale(px.xscale,
                                                      px.yscale,
                                                      px.x_per_px,
                                                      px.y_per_px,
                                                      px.stroke_scale);
}

std::unique_ptr<Series> rebuilt_copy(const Series& s, const PixelScale& px)
{
    const auto& bars = static_cast<const BarSeries&>(s);
    if (!bars.is_dirty() && !(bars.corner_radius() > 0.0f))
        return nullptr;
    auto copy = std::make_unique<BarSeries>(bars);
    set_pixel_scale(*copy, px);
    copy->rebuild_geometry();
    return copy;
}

}   // namespace

const SeriesModule BAR_MODULE = {
    .name            = "bar",
    .matches         = series_module::matches<BarSeries>,
    .geometry        = series_module::outline_and_fill<BarSeries>,
    .build           = build,
    .rebuild         = series_module::rebuild<BarSeries>,
    .rebuilt_copy    = rebuilt_copy,
    .set_pixel_scale = set_pixel_scale,
};

}   // namespace spectra
