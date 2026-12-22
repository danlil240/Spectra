#include <cmath>

#include "draw/series3d/modules.hpp"

namespace spectra
{

namespace
{

using Kind = Series3DPrimitive::Kind;

Series3DGeometry geometry(const Series& s)
{
    const auto&      scatter = static_cast<const ScatterSeries3D&>(s);
    const size_t     n       = scatter.point_count();
    Series3DGeometry g;
    g.x = scatter.x_data().first(n);
    g.y = scatter.y_data().first(n);
    g.z = scatter.z_data().first(n);
    if (scatter.has_sizes())
    {
        g.point_size.reserve(n);
        for (size_t i = 0; i < n; ++i)
            g.point_size.push_back(scatter.point_size(i));   // size() for NaN
    }
    if (scatter.has_colormap())
    {
        const auto  values   = scatter.color_values_data();
        const float series_a = scatter.color().a;
        g.point_color.reserve(n);
        for (size_t i = 0; i < n; ++i)
        {
            Color c{0.0f, 0.0f, 0.0f, -1.0f};
            if (std::isfinite(values[i]))
            {
                c   = scatter.point_color(i);   // alpha: the series' times the map's
                c.a = series_a > 1e-6f ? c.a / series_a : 1.0f;
            }
            g.point_color.push_back(c);
        }
    }
    return g;
}

void build(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s = series_module::as<ScatterSeries3D>(view);
    if (s.point_count() == 0)
        return;
    auto& p  = series_module::add(out, Kind::Markers, "scatter3d", s.point_count(), view.color);
    p.size   = s.size();
    p.marker = s.marker_style();
    if (s.has_colormap())
        p.colormap = &s.cmap();
    if (s.depth_shade())
        p.depth_shade = DEPTH_SHADE_STRENGTH;
}

void halo(const SeriesView& view, std::vector<Series3DPrimitive>& out)
{
    const auto& s = series_module::as<ScatterSeries3D>(view);
    if (s.point_count() == 0)
        return;
    auto& p  = series_module::add(out, Kind::Markers, "halo", s.point_count(), view.color);
    p.size   = s.size();
    p.grow   = 3.0f;
    p.marker = MarkerStyle::Circle;
    p.flat   = true;
}

}   // namespace

const Series3DModule SCATTER3D_MODULE = {
    .name     = "scatter3d",
    .matches  = series_module::matches<ScatterSeries3D>,
    .centroid = series_module::centroid<ScatterSeries3D>,
    .geometry = geometry,
    .build    = build,
    .halo     = halo,
};

}   // namespace spectra
