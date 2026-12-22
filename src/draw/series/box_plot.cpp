#include <spectra/series_stats.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

constexpr float OUTLIER_SIZE_PX = 5.0f;

SeriesGeometry geometry(const Series& s)
{
    const auto&    box = static_cast<const BoxPlotSeries&>(s);
    SeriesGeometry g   = series_module::outline_and_fill<BoxPlotSeries>(s);
    g.outlier_x        = box.outlier_x();
    g.outlier_y        = box.outlier_y();
    return g;
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto&  s         = series_module::as<BoxPlotSeries>(view);
    const size_t points    = s.point_count();
    const size_t median_at = std::min(s.median_first_point(), points);
    series_module::stat_fill(out, "box", view, s.fill_style(), s.fill_vertex_count(), median_at);

    // Median on top, in an ink colour that contrasts with the fill.
    if (points > median_at + 1)
    {
        const Color& c  = view.color;
        const Color& bg = view.background;
        Color        ink =
            stat_median_color(Color{c.r, c.g, c.b}, s.fill_alpha(), Color{bg.r, bg.g, bg.b});
        ink.a = c.a;
        out.polyline("box-median",
                     median_at,
                     points - median_at,
                     ink,
                     stat_median_width(s.edge_width()));
    }
    if (s.outlier_count() > 0)
        out.markers("box-outlier",
                    0,
                    s.outlier_count(),
                    view.color,
                    OUTLIER_SIZE_PX,
                    MarkerStyle::Circle)
            .points = SeriesPrimitive::Points::Outliers;
}

}   // namespace

const SeriesModule BOX_PLOT_MODULE = {
    .name         = "box",
    .matches      = series_module::matches<BoxPlotSeries>,
    .geometry     = geometry,
    .build        = build,
    .rebuild      = series_module::rebuild<BoxPlotSeries>,
    .rebuilt_copy = series_module::rebuilt_copy<BoxPlotSeries>,
};

}   // namespace spectra
