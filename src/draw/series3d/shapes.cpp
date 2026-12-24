#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

Series3DGeometry geometry(const Series& s, const vec3& origin)
{
    const auto&      shapes = static_cast<const ShapeSeries3D&>(s);
    Series3DGeometry g;
    g.vertices  = shapes.vertices();
    g.triangles = shapes.indices();
    if (origin != vec3{})
    {
        g.own[0]   = shapes.vertices_relative_to(origin);
        g.vertices = g.own[0];
    }
    return g;
}

// One part per colour range, ShapeSeries3D::draw_ranges(), in their order.
void build(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s      = series_module::as<ShapeSeries3D>(view);
    auto        ranges = s.draw_ranges();
    if (view.part >= 0)
        ranges = ranges.subspan(std::min<size_t>(view.part, ranges.size()));
    if (view.part >= 0 && !ranges.empty())
        ranges = ranges.first(1);
    for (const auto& r : ranges)
    {
        Color color = view.color;
        if (!r.inherits_series_color())
        {
            color = view.shown(r.color);
            color.a *= view.opacity;
        }
        auto& p = series_module::add(out, Kind::Triangles, "shape3d", r.index_count, color);
        p.first = r.first_index;
        series_module::light(p, s);
    }
}

}   // namespace

const Series3DModule SHAPES3D_MODULE = {
    .name     = "shapes3d",
    .matches  = series_module::matches<ShapeSeries3D>,
    .centroid = series_module::centroid<ShapeSeries3D>,
    .geometry = geometry,
    .build    = build,
    .prepare  = series_module::rebuild<ShapeSeries3D>,
};

}   // namespace spectra
