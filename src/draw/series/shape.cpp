#include <spectra/series_shapes.hpp>

#include "draw/series/modules.hpp"

namespace spectra
{

namespace
{

constexpr float FILL_ALPHA       = 0.50f;
constexpr float OUTLINE_WIDTH_PX = 1.5f;

SeriesGeometry geometry(const Series& s)
{
    const auto&    shapes = static_cast<const ShapeSeries&>(s);
    SeriesGeometry g      = series_module::outline_and_fill<ShapeSeries>(s);
    g.x_shift             = shapes.x_origin();
    g.y_shift             = shapes.y_origin();
    return g;
}

void build(const SeriesView& view, SeriesDraws& out)
{
    const auto&  s     = series_module::as<ShapeSeries>(view);
    const size_t total = s.fill_vertex_count();
    // Arrowheads, the tail of the fill, are opaque.
    const size_t heads = std::min(total, s.solid_fill_first_vertex());
    out.fill("shape", 0, heads, series_module::faded(view.color, FILL_ALPHA));
    out.fill("shape", heads, total - heads, view.color);
    if (s.point_count() > 1)
        out.polyline("shape", 0, s.point_count(), view.color, OUTLINE_WIDTH_PX);
}

// Always a copy: the geometry is generated lazily, whatever the dirty flag says,
// and a file has no display scale.
std::unique_ptr<Series> rebuilt_copy(const Series& s, const PixelScale&)
{
    auto copy = std::make_unique<ShapeSeries>(static_cast<const ShapeSeries&>(s));
    copy->set_arrow_head_scale(1.0f);
    copy->rebuild_geometry();
    return copy;
}

bool set_pixel_scale(Series& s, const PixelScale& px)
{
    auto&      shapes = static_cast<ShapeSeries&>(s);
    const bool scaled = shapes.set_arrow_head_scale(px.stroke_scale);
    return shapes.set_pixel_scale(static_cast<float>(px.data_per_px_x),
                                  static_cast<float>(px.data_per_px_y))
           || scaled;
}

}   // namespace

const SeriesModule SHAPE_MODULE = {
    .name            = "shape",
    .matches         = series_module::matches<ShapeSeries>,
    .geometry        = geometry,
    .build           = build,
    .rebuild         = series_module::rebuild<ShapeSeries>,
    .rebuilt_copy    = rebuilt_copy,
    .set_pixel_scale = set_pixel_scale,
};

}   // namespace spectra
