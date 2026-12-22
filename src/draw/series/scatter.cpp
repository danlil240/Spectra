#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

constexpr float HALO_EXTRA_PX = 6.0f;

SeriesGeometry geometry(const Series& s)
{
    const auto&    scatter = static_cast<const ScatterSeries&>(s);
    SeriesGeometry g;
    g.x = scatter.x_data().first(scatter.point_count());
    g.y = scatter.y_data().first(scatter.point_count());
    if (scatter.has_colormap())
        g.values = scatter.color_values_data();
    return g;
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<ScatterSeries>(view);
    auto&       p = out.markers("scatter",
                          0,
                          s.point_count(),
                          view.color,
                          s.size(),
                          s.plot_style().marker_style);
    if (s.has_colormap())
    {
        p.colormap  = &s.cmap();
        p.value_min = s.colormap_min();
        p.value_max = s.colormap_max();
    }
}

void halo(const SeriesView& view, SeriesDraws& out)
{
    const auto& s = series_module::as<ScatterSeries>(view);
    auto&       p = out.markers("halo",
                          0,
                          s.point_count(),
                          view.color,
                          s.size() + HALO_EXTRA_PX,
                          MarkerStyle::FilledCircle);
    // The renderer keeps one lookup texture per series: naming another colormap
    // here would replace it between the halo and the points.
    if (s.has_colormap())
        p.colormap = &s.cmap();
    p.flat = true;
}

}   // namespace

const SeriesModule SCATTER_MODULE = {
    .name     = "scatter",
    .matches  = series_module::matches<ScatterSeries>,
    .geometry = geometry,
    .build    = build,
    .halo     = halo,
};

}   // namespace spectra
