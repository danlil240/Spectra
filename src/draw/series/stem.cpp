#include <spectra/series_stats.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

// The geometry has three points per stem: (x, baseline), (x, y), (NaN, NaN).
constexpr uint32_t POINTS_PER_STEM = 3;
constexpr uint32_t TIP             = 1;

constexpr float DEFAULT_HEAD_SIZE_PX = 6.0f;

SeriesGeometry geometry(const Series& s)
{
    const auto&    stem = static_cast<const StemSeries&>(s);
    SeriesGeometry g;
    g.x = stem.x_data();
    g.y = stem.y_data();
    return g;
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto&  s      = series_module::as<StemSeries>(view);
    const size_t points = s.point_count();
    if (points < 2)
        return;
    out.polyline("stem", 0, points, view.color, s.stem_width());
    if (!s.show_heads())
        return;
    const float size = s.plot_style().marker_size;
    out.markers("stem-head",
                TIP,
                points / POINTS_PER_STEM,
                view.color,
                size > 0.0f ? size : DEFAULT_HEAD_SIZE_PX,
                MarkerStyle::FilledCircle)
        .stride = POINTS_PER_STEM;
}

}   // namespace

const SeriesModule STEM_MODULE = {
    .name         = "stem",
    .matches      = series_module::matches<StemSeries>,
    .geometry     = geometry,
    .build        = build,
    .rebuild      = series_module::rebuild<StemSeries>,
    .rebuilt_copy = series_module::rebuilt_copy<StemSeries>,
};

}   // namespace spectra
