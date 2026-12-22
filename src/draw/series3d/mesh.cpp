#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

Series3DGeometry geometry(const Series& s)
{
    const auto&      mesh = static_cast<const MeshSeries&>(s);
    Series3DGeometry g;
    g.vertices = mesh.vertices();
    if (mesh.wireframe())
        g.edges = mesh.edge_indices();
    else
        g.triangles = mesh.indices();
    return g;
}

void build(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s = series_module::as<MeshSeries>(view);
    if (s.wireframe())
    {
        if (!s.edge_indices().empty())
            series_module::add(out, Kind::Edges, "mesh-wire", s.edge_indices().size(), view.color);
        return;
    }
    if (!s.indices().empty())
        series_module::light(
            series_module::add(out, Kind::Triangles, "mesh", s.indices().size(), view.color),
            s);
}

}   // namespace

const Series3DModule MESH_MODULE = {
    .name     = "mesh",
    .matches  = series_module::matches<MeshSeries>,
    .centroid = series_module::centroid<MeshSeries>,
    .geometry = geometry,
    .build    = build,
};

}   // namespace spectra
