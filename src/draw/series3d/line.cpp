#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

Series3DGeometry geometry(const Series& s, const vec3& origin)
{
    Series3DGeometry g;
    series_module::set_points(g, static_cast<const LineSeries3D&>(s), origin);
    return g;
}

void build(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s     = series_module::as<LineSeries3D>(view);
    const auto& style = s.plot_style();
    const float shade = s.depth_shade() ? DEPTH_SHADE_STRENGTH : 0.0f;
    if (style.has_line() && s.point_count() >= 2)
    {
        auto& p = series_module::add(out, Kind::Polyline, "line3d", s.point_count(), view.color);
        p.size  = s.width();
        p.line  = style.line_style;
        p.depth_shade = shade;
    }
    if (style.has_marker() && s.point_count() > 0)
    {
        auto& p  = series_module::add(out, Kind::Markers, "line3d", s.point_count(), view.color);
        p.size   = style.marker_size;
        p.marker = style.marker_style;
        p.lift   = s.width();   // over the line
        p.depth_shade = shade;
    }
}

void halo(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s     = series_module::as<LineSeries3D>(view);
    const auto& style = s.plot_style();
    if (s.point_count() == 0)
        return;
    // Over the line and its markers.
    const float over = s.width() + (style.has_marker() ? style.marker_size : 0.0f);
    if (style.has_line() && s.point_count() >= 2)
    {
        auto& line = series_module::add(out, Kind::Polyline, "halo", s.point_count(), view.color);
        line.size  = 1.5f;
        line.lift  = over;
    }
    auto& dots = series_module::add(out, Kind::Markers, "halo", s.point_count(), view.color);
    dots.size  = 5.0f;
    dots.lift  = over;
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
