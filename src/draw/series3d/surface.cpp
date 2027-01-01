#include "core/surface_mesh.hpp"
#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

Series3DGeometry geometry(const Series& series, const vec3& origin)
{
    const auto&      s = static_cast<const SurfaceSeries&>(series);
    Series3DGeometry g;
    g.own[0]   = surface_vertices(s, origin, /*slopes=*/!s.wireframe());
    g.vertices = g.own[0];
    if (!s.wireframe())
        g.own_triangles = surface_triangles(s);
    if (s.wireframe() || s.show_edges())
        g.own_edges = surface_edges(s);
    g.triangles = g.own_triangles;
    g.edges     = g.own_edges;
    return g;
}

std::vector<float> floor_lines(const Series& series, const vec3& origin)
{
    const auto& s = static_cast<const SurfaceSeries&>(series);
    return s.contour_projection() ? s.contour_segments(origin) : std::vector<float>{};
}

void build(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s = series_module::as<SurfaceSeries>(view);
    if (!has_surface(s))   // too few samples
        return;
    auto by_value = [&](Series3DPrimitive& p)
    {
        p.colormap  = &s.cmap();
        p.value_min = s.color_value_min();
        p.value_max = s.color_value_max();
    };

    auto& p = s.wireframe() ? series_module::add(out,
                                                 Kind::Edges,
                                                 "surface-wire",
                                                 surface_edge_indices(s),
                                                 view.color)
                            : series_module::add(out,
                                                 Kind::Triangles,
                                                 "surface",
                                                 surface_triangle_indices(s),
                                                 view.color);
    by_value(p);
    series_module::light(p, s);
    p.value_alpha = s.colormap_alpha();
    p.alpha_min   = s.colormap_alpha_min();
    p.alpha_max   = s.colormap_alpha_max();

    if (s.show_edges() && !s.wireframe())
    {
        Color color = view.shown(s.edge_color());
        color.a *= view.color.a;
        series_module::add(out, Kind::Edges, "surface-edges", surface_edge_indices(s), color)
            .over_faces = true;
    }
    if (s.contour_projection())
    {
        Color color = view.color;
        color.a     = 1.0f;
        by_value(series_module::add(out, Kind::FloorLines, "surface-contours", 0, color));
    }
}

}   // namespace

const Series3DModule SURFACE_MODULE = {
    .name        = "surface",
    .matches     = series_module::matches<SurfaceSeries>,
    .centroid    = series_module::centroid<SurfaceSeries>,
    .geometry    = geometry,
    .build       = build,
    .floor_lines = floor_lines,
};

}   // namespace spectra
