#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

Series3DGeometry geometry(const Series& s)
{
    const auto&      line = static_cast<const LineSeries3D&>(s);
    const size_t     n    = line.point_count();
    Series3DGeometry g;
    g.x = line.x_data().first(n);
    g.y = line.y_data().first(n);
    g.z = line.z_data().first(n);
    return g;
}

void build(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s = series_module::as<LineSeries3D>(view);
    if (s.point_count() < 2)
        return;
    auto& p = series_module::add(out, Kind::Polyline, "line3d", s.point_count(), view.color);
    p.size  = s.width();
    if (s.depth_shade())
        p.depth_shade = DEPTH_SHADE_STRENGTH;
}

void halo(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s = series_module::as<LineSeries3D>(view);
    if (s.point_count() < 2)
        return;
    series_module::add(out, Kind::Polyline, "halo", s.point_count(), view.color).size = 1.5f;
    auto& dots = series_module::add(out, Kind::Markers, "halo", s.point_count(), view.color);
    dots.size  = 5.0f;
    dots.flat  = true;
}

}   // namespace

const Series3DModule LINE3D_MODULE = {
    .name     = "line3d",
    .matches  = series_module::matches<LineSeries3D>,
    .centroid = series_module::centroid<LineSeries3D>,
    .geometry = geometry,
    .build    = build,
    .halo     = halo,
};

}   // namespace spectra
