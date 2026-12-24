#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

bool needs_lines(const SurfaceSeries& s)
{
    return s.wireframe() || s.show_edges();
}

bool prepared(const SurfaceSeries& s)
{
    return (s.wireframe() || s.is_mesh_generated())
           && (!needs_lines(s) || s.is_wireframe_mesh_generated());
}

void prepare(Series& series)
{
    auto& s = static_cast<SurfaceSeries&>(series);
    if (!s.wireframe() && !s.is_mesh_generated())
        s.generate_mesh();
    if (needs_lines(s) && !s.is_wireframe_mesh_generated())
        s.generate_wireframe_mesh();
}

std::unique_ptr<Series> prepared_copy(const Series& series)
{
    if (prepared(static_cast<const SurfaceSeries&>(series)))
        return nullptr;
    auto copy = std::make_unique<SurfaceSeries>(static_cast<const SurfaceSeries&>(series));
    prepare(*copy);
    return copy;
}

Series3DGeometry geometry(const Series& series, const vec3& origin)
{
    const auto&      s = static_cast<const SurfaceSeries&>(series);
    Series3DGeometry g;
    if (!prepared(s))   // too few samples for a surface
        return g;
    // Both meshes have the grid's vertices, in the same order.
    g.vertices = s.wireframe() ? s.wireframe_mesh().vertices : s.mesh().vertices;
    if (origin != vec3{})
    {
        const SampleChunk x    = s.x_grid_samples();
        const SampleChunk y    = s.y_grid_samples();
        const SampleChunk z    = s.z_samples();
        const auto        cols = static_cast<size_t>(s.cols());
        g.own[0].assign(g.vertices.begin(), g.vertices.end());
        for (size_t i = 0; i < g.own[0].size() / 6; ++i)
        {
            float* v = &g.own[0][i * 6];
            v[0]     = static_cast<float>(x[i % cols] - origin.x);
            v[1]     = static_cast<float>(y[i / cols] - origin.y);
            v[2]     = static_cast<float>(z[i] - origin.z);
        }
        g.vertices = g.own[0];
    }
    if (!s.wireframe())
        g.triangles = s.mesh().indices;
    if (needs_lines(s))
        g.edges = s.wireframe_mesh().indices;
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
    if (!prepared(s))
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
                                                 s.wireframe_mesh().indices.size(),
                                                 view.color)
                            : series_module::add(out,
                                                 Kind::Triangles,
                                                 "surface",
                                                 s.mesh().indices.size(),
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
        series_module::add(out,
                           Kind::Edges,
                           "surface-edges",
                           s.wireframe_mesh().indices.size(),
                           color)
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
    .name          = "surface",
    .matches       = series_module::matches<SurfaceSeries>,
    .centroid      = series_module::centroid<SurfaceSeries>,
    .geometry      = geometry,
    .build         = build,
    .floor_lines   = floor_lines,
    .prepare       = prepare,
    .prepared_copy = prepared_copy,
};

}   // namespace spectra
