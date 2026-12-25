#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>
#include <spectra/axes3d.hpp>
#include <spectra/math3d.hpp>
#include <spectra/series3d.hpp>

#include "data/sample_view.hpp"
#include "draw/axes3d_view.hpp"
#include "ui/overlay/sample_blocks.hpp"

namespace spectra
{

struct Projected3DPoint
{
    float screen_x  = 0.0f;
    float screen_y  = 0.0f;
    float ndc_depth = 0.0f;
    float clip_w    = 1.0f;
    bool  visible   = false;
};

// Projects data-space points of an Axes3D into viewport screen coordinates.
// The MVP is taken once, at construction: use one projector for many points.
class Axes3DProjector
{
   public:
    explicit Axes3DProjector(const Axes3D& axes) : vp_(axes.viewport())
    {
        if (vp_.w <= 0.0f || vp_.h <= 0.0f)
            return;
        origin_ = axes.draw_origin();
        mvp_    = mat4_mul(
            axes.projection_matrix(vp_),
            mat4_mul(axes.camera().view_matrix(), axes.data_to_normalized_matrix(origin_)));
        valid_ = true;
    }

    Projected3DPoint operator()(const vec3& point) const
    {
        Projected3DPoint out;
        if (!valid_)
            return out;

        const vec3  data_pos = point - origin_;
        const float clip_x =
            mvp_.m[0] * data_pos.x + mvp_.m[4] * data_pos.y + mvp_.m[8] * data_pos.z + mvp_.m[12];
        const float clip_y =
            mvp_.m[1] * data_pos.x + mvp_.m[5] * data_pos.y + mvp_.m[9] * data_pos.z + mvp_.m[13];
        const float clip_z =
            mvp_.m[2] * data_pos.x + mvp_.m[6] * data_pos.y + mvp_.m[10] * data_pos.z + mvp_.m[14];
        const float clip_w =
            mvp_.m[3] * data_pos.x + mvp_.m[7] * data_pos.y + mvp_.m[11] * data_pos.z + mvp_.m[15];

        if (clip_w <= 0.001f)
            return out;

        const float ndc_x = clip_x / clip_w;
        const float ndc_y = clip_y / clip_w;
        out.ndc_depth     = clip_z / clip_w;
        out.clip_w        = clip_w;
        out.screen_x      = vp_.x + (ndc_x + 1.0f) * 0.5f * vp_.w;
        out.screen_y      = vp_.y + (ndc_y + 1.0f) * 0.5f * vp_.h;
        out.visible       = true;
        return out;
    }

   private:
    Rect vp_;
    vec3 origin_;
    mat4 mvp_   = mat4_identity();
    bool valid_ = false;
};

// Projects a single data-space point (see Axes3DProjector for many).
inline Projected3DPoint project_axes3d_data_point(const Axes3D& axes, vec3 data_pos)
{
    return Axes3DProjector(axes)(data_pos);
}

struct Nearest3DPickCandidate
{
    bool          found        = false;
    const Series* series       = nullptr;
    size_t        point_index  = 0;
    double        data_x       = 0.0;
    double        data_y       = 0.0;
    double        data_z       = 0.0;
    float         screen_x     = 0.0f;
    float         screen_y     = 0.0f;
    float         distance_px  = 0.0f;
    float         ndc_depth    = 1.0f;
    float         lift         = 0.0f;    // pixels that it is drawn nearer
    bool          interpolated = false;   // on a line between two samples
};

// Ray under a screen point of a 3D axes, in data space: points origin +
// t * dir for t in [0, 1] run from the near to the far clip plane.  False when
// the viewport is empty or the projection cannot be inverted.
inline bool axes3d_cursor_ray(const Axes3D& axes,
                              float         cursor_x,
                              float         cursor_y,
                              vec3&         origin,
                              vec3&         dir)
{
    const auto& vp = axes.viewport();
    if (vp.w <= 0.0f || vp.h <= 0.0f)
        return false;
    // Unproject in box space (well conditioned), then map to data space in
    // double through the axes limits (the model is a per-axis scale + shift).
    const mat4 vp_mat = mat4_mul(axes.projection_matrix(vp), axes.camera().view_matrix());
    if (std::fabs(mat4_determinant(vp_mat)) < 1e-30f)
        return false;
    const mat4   inv   = mat4_inverse(vp_mat);
    const double ndc_x = (static_cast<double>(cursor_x) - vp.x) / vp.w * 2.0 - 1.0;
    const double ndc_y = (static_cast<double>(cursor_y) - vp.y) / vp.h * 2.0 - 1.0;
    const vec4   n4    = mat4_mul_vec4(inv, {ndc_x, ndc_y, 0.0, 1.0});
    const vec4   f4    = mat4_mul_vec4(inv, {ndc_x, ndc_y, 1.0, 1.0});
    if (std::fabs(n4.w) < 1e-12 || std::fabs(f4.w) < 1e-12)
        return false;
    const AxisLimits lim[3]  = {axes.x_limits(), axes.y_limits(), axes.z_limits()};
    const double     hs      = Axes3D::box_half_size();
    auto             to_data = [&](const vec4& w4)
    {
        const double w[3] = {w4.x / w4.w, w4.y / w4.w, w4.z / w4.w};
        double       d[3];
        for (int a = 0; a < 3; ++a)
        {
            const double span = lim[a].max - lim[a].min;
            d[a]              = (lim[a].min + lim[a].max) * 0.5
                   + w[a] * (std::fabs(span) > 1e-30 ? span : 2.0 * hs) / (2.0 * hs);
        }
        return vec3{d[0], d[1], d[2]};
    };
    origin = to_data(n4);
    dir    = to_data(f4) - origin;
    return vec3_length_sq(dir) > 0.0;
}

// Ray / triangle intersection (Moller-Trumbore).  On a hit returns true with
// the ray parameter t and the barycentric weights (u, v) of b and c.
inline bool ray_triangle_hit(const vec3& o,
                             const vec3& d,
                             const vec3& a,
                             const vec3& b,
                             const vec3& c,
                             double&     t,
                             double&     u,
                             double&     v)
{
    const vec3   e1  = b - a;
    const vec3   e2  = c - a;
    const vec3   p   = vec3_cross(d, e2);
    const double det = vec3_dot(e1, p);
    if (!(std::fabs(det) > 1e-300))
        return false;
    const double inv = 1.0 / det;
    const vec3   s   = o - a;
    u                = vec3_dot(s, p) * inv;
    if (u < 0.0 || u > 1.0)
        return false;
    const vec3 q = vec3_cross(s, e1);
    v            = vec3_dot(d, q) * inv;
    if (v < 0.0 || u + v > 1.0)
        return false;
    t = vec3_dot(e2, q) * inv;
    return std::isfinite(t);
}

// Screen-space distance (px) within which a wireframe surface's grid line or a
// wireframe mesh's edge is picked.  Wireframe cells and faces are see-through,
// so their interiors never pick.
inline constexpr float WIREFRAME_PICK_PX = 5.0f;

/// What picking needs of a 3D axes and the pointer over it, so that a search can
/// run on another thread.
struct Pick3DView
{
    Pick3DView(const Axes3D& axes, float x, float y);

    float           cursor_x = 0.0f;
    float           cursor_y = 0.0f;
    bool            inside   = false;   // the pointer is in the viewport
    Rect            viewport;
    vec3            origin;   // the matrix takes positions relative to it
    mat4            mvp;
    AxisLimits      limits[3];
    bool            has_ray = false;   // see axes3d_cursor_ray()
    vec3            ray_origin;
    vec3            ray_dir;
    Axes3DProjector project;
    Axes3DView      drawn;
};

/// The samples of a 3D series.  The views are borrowed from the series, unless
/// `keep` holds them (keep_samples()).
struct Pick3DSource
{
    enum class Kind
    {
        Points,
        Line,
        Grid,        // a surface: x per column, y per row, z per vertex
        Triangles,   // x: 6 values per vertex, the first three are its position
    };
    Kind                        kind    = Kind::Points;
    const Series*               series  = nullptr;   // may be gone while a search runs
    std::uint64_t               id      = 0;         // Series::instance_id()
    std::uint64_t               edition = 0;         // of the samples (StreamPosition)
    std::uint64_t               first   = 0;
    data::SampleView            x, y, z;
    std::size_t                 count     = 0;   // points or vertices
    std::size_t                 cols      = 0;
    std::size_t                 rows      = 0;
    bool                        wireframe = false;
    std::span<const uint32_t>   indices;       // of triangles, or of edges in a wireframe
    vec3                        offset;        // of the vertices
    float                       lift = 0.0f;   // points and lines are drawn nearer (pixels)
    std::shared_ptr<const void> keep;
};

/// The vertices of 3D shapes relative to an origin far from zero, kept between
/// searches.
struct ShapeVertices
{
    std::uint64_t                             series     = 0;
    std::uint64_t                             generation = 0;
    vec3                                      origin;
    std::shared_ptr<const std::vector<float>> vertices;
};

/// The visible series of @p axes that can be picked.
std::vector<Pick3DSource> pick_3d_sources(const Axes3D&               axes,
                                          std::vector<ShapeVertices>* shapes = nullptr);

/// Makes @p source independent of its series, which must be alive.  Destroy the
/// source on the thread of the series, as a data::Column.
void keep_samples(Pick3DSource& source);

/// The nearest pickable 3D point in screen space: scatter / line vertices (and
/// sparse line segments) near the pointer inside the axes box, or the surface /
/// mesh / shape under it unless an unoccluded point near the pointer lies in
/// front of it.  False when @p effort ran out before the end.
bool pick_3d(const Pick3DView&             view,
             std::span<const Pick3DSource> sources,
             SampleBoxCache&               boxes,
             SearchEffort&                 effort,
             Nearest3DPickCandidate&       out);

/// The nearest surface or mesh under the pointer (ray cast against its triangles,
/// clipped to the axes box).  The candidate snaps to the triangle vertex
/// nearest the hit, so the data tip shows a real data value; distance_px is 0
/// since the cursor is on the surface.  Wireframe surfaces and meshes pick only
/// their grid lines / triangle edges within WIREFRAME_PICK_PX of the cursor
/// (frontmost line wins), so points seen through an open cell stay hoverable.
Nearest3DPickCandidate pick_surface_3d_in_axes(const Axes3D& axes, float cursor_x, float cursor_y);

/// pick_3d() of the visible series of @p axes.
Nearest3DPickCandidate find_nearest_3d_in_axes(const Axes3D& axes, float cursor_x, float cursor_y);

}   // namespace spectra
