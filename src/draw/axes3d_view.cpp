#include "draw/axes3d_view.hpp"

#include <algorithm>
#include <cmath>

namespace spectra
{

std::optional<Axes3DView::ScreenPoint> Axes3DView::project(const vec3& data) const
{
    const vec4 c = mat4_mul_vec4(data_to_clip, vec4{data - origin, 1.0});
    if (!(c.w > 0.001) || !std::isfinite(c.x) || !std::isfinite(c.y))
        return std::nullopt;
    return ScreenPoint{static_cast<float>(viewport.x + (c.x / c.w + 1.0) * 0.5 * viewport.w),
                       static_cast<float>(viewport.y + (c.y / c.w + 1.0) * 0.5 * viewport.h),
                       static_cast<float>(c.z / c.w)};
}

float Axes3DView::lifted_depth(const vec3& data, float px) const
{
    const vec4   c    = mat4_mul_vec4(data_to_clip, vec4{data - origin, 1.0});
    const double span = viewport.h * std::abs(static_cast<double>(projection.m[5]));
    const double lift = std::min(2.0 * px / span, 0.5) * c.w;
    return static_cast<float>(
        std::max((c.z + projection.m[10] * lift) / (c.w + projection.m[11] * lift), 0.0));
}

Axes3DView axes3d_view(const Axes3D& axes)
{
    Axes3DView v;
    v.camera = axes.camera();
    v.camera.apply_orbit_changes();
    v.viewport = axes.viewport();
    if (!(v.viewport.w >= 1.0f) || !(v.viewport.h >= 1.0f))
        v.viewport = Rect{0.0f, 0.0f, 1.0f, 1.0f};   // not laid out yet: any aspect will do

    const AxisLimits limits[3] = {axes.x_limits(), axes.y_limits(), axes.z_limits()};
    for (int i = 0; i < 3; ++i)
    {
        v.lo[i] = limits[i].min;
        v.hi[i] = limits[i].max;
    }

    // As Axes3D::projection_matrix(), for this camera.
    v.projection    = v.camera.projection_matrix(v.viewport.w / v.viewport.h);
    const float fit = 1.0f / axes.projection_fit_scale(v.viewport);
    v.projection.m[0] *= fit;
    v.projection.m[5] *= fit;
    v.view         = v.camera.view_matrix();
    v.origin       = axes.draw_origin();
    v.model        = axes.data_to_normalized_matrix(v.origin);
    v.data_to_clip = mat4_mul(v.projection, mat4_mul(v.view, v.model));
    v.faces        = axes3d_box::compute_faces(v.camera, mat4_mul(v.projection, v.view));
    return v;
}

}   // namespace spectra
