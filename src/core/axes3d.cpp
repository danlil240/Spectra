#include "axes3d.hpp"

#include "axis_ticks.hpp"
#include "color_slot.hpp"
#include "series_content_key.hpp"

#include <cmath>

#include <algorithm>
#include <limits>
#include <mutex>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

namespace spectra
{

namespace
{

// 3D ticks use the shared linear tick generator (core/axis_ticks.hpp), so they
// are placed and formatted exactly like 2D ticks (shared precision per axis,
// offset / exponent moved into TickResult::offset_label).  The box edges keep a
// fixed on-screen size, so the axis length is a constant: about five steps.
TickResult compute_ticks_for_range(double dmin, double dmax)
{
    LinearTickOptions opt;
    opt.target_px = Y_TICK_TARGET_PX;
    opt.axis_px   = 5.0 * Y_TICK_TARGET_PX;
    return generate_linear_ticks(dmin, dmax, opt);
}

}   // anonymous namespace

Axes3D::Axes3D() : camera_(std::make_unique<Camera>())
{
    // Z-up (MATLAB convention): the Z data axis is vertical on screen.
    camera_->set_up_axis(Camera::UpAxis::Z);
    camera_->target    = {0.0f, 0.0f, 0.0f};
    camera_->azimuth   = 45.0f;
    camera_->elevation = 30.0f;
    camera_->distance  = box_half_size() * 2.0f * 2.2f;
    camera_->update_position_from_orbit();
}

Axes3D::~Axes3D() = default;

void Axes3D::xlim(double min, double max)
{
    if (!std::isfinite(min) || !std::isfinite(max))
        return;
    xlim_ = widened(min, max);
}

void Axes3D::ylim(double min, double max)
{
    if (!std::isfinite(min) || !std::isfinite(max))
        return;
    ylim_ = widened(min, max);
}

void Axes3D::zlim(double min, double max)
{
    if (!std::isfinite(min) || !std::isfinite(max))
        return;
    zlim_ = widened(min, max);
}

void Axes3D::light_angles(float azimuth_deg, float elevation_deg)
{
    constexpr double DEG = 3.14159265358979323846 / 180.0;
    const double     az  = static_cast<double>(azimuth_deg) * DEG;
    const double     el  = static_cast<double>(elevation_deg) * DEG;
    light_dir_           = {std::cos(el) * std::cos(az), std::cos(el) * std::sin(az), std::sin(el)};
}

float Axes3D::light_azimuth() const
{
    if (light_dir_.x == 0.0 && light_dir_.y == 0.0)
        return 0.0f;
    constexpr double RAD = 180.0 / 3.14159265358979323846;
    return static_cast<float>(std::atan2(light_dir_.y, light_dir_.x) * RAD);
}

float Axes3D::light_elevation() const
{
    const double len = vec3_length(light_dir_);
    if (!(len > 0.0))
        return 0.0f;
    constexpr double RAD = 180.0 / 3.14159265358979323846;
    return static_cast<float>(std::asin(std::clamp(light_dir_.z / len, -1.0, 1.0)) * RAD);
}

void Axes3D::xlabel(const std::string& lbl)
{
    xlabel_ = lbl;
}

void Axes3D::ylabel(const std::string& lbl)
{
    ylabel_ = lbl;
}

void Axes3D::zlabel(const std::string& lbl)
{
    zlabel_ = lbl;
}

bool Axes3D::auto_limits(vec3& lo, vec3& hi) const
{
    std::lock_guard  lock(auto_limits_mutex_);
    AutoLimitsCache& c = auto_limits_cache_;
    if (!c.valid || !detail::series_content_key_matches(c.key, series_))
    {
        // Key first: a change made during the scan leads to a rescan.
        c.key      = detail::make_series_content_key(series_);
        c.has_data = compute_auto_limits(c.lo, c.hi);
        c.valid    = true;
    }
    if (!c.has_data)
        return false;
    lo = c.lo;
    hi = c.hi;
    return true;
}

bool Axes3D::compute_auto_limits(vec3& lo, vec3& hi) const
{
    constexpr double INF = 1e300;
    vec3             global_min{INF, INF, INF};
    vec3             global_max{-INF, -INF, -INF};
    bool             has_bounds = false;

    for (const auto& s : series_)
    {
        if (!s || !s->visible() || s->excluded_from_autoscale())
            continue;
        vec3 s_min;
        vec3 s_max;
        if (auto* ls = dynamic_cast<const LineSeries3D*>(s.get()))
        {
            if (ls->point_count() == 0)
                continue;
            ls->get_bounds(s_min, s_max);
        }
        else if (auto* ss = dynamic_cast<const ScatterSeries3D*>(s.get()))
        {
            if (ss->point_count() == 0)
                continue;
            ss->get_bounds(s_min, s_max);
        }
        else if (auto* sf = dynamic_cast<const SurfaceSeries*>(s.get()))
        {
            if (sf->z_values().empty())
                continue;
            sf->get_bounds(s_min, s_max);
        }
        else if (auto* ms = dynamic_cast<const MeshSeries*>(s.get()))
        {
            if (ms->vertex_count() == 0)
                continue;
            ms->get_bounds(s_min, s_max);
        }
        else if (auto* sh3d = dynamic_cast<const ShapeSeries3D*>(s.get()))
        {
            // vertex_count() lazily generates geometry from the shape
            // definitions, so this is correct before the first render.
            if (sh3d->vertex_count() == 0)
                continue;
            sh3d->get_bounds(s_min, s_max);
        }
        else
        {
            continue;
        }
        global_min = vec3_min(global_min, s_min);
        global_max = vec3_max(global_max, s_max);
        has_bounds = true;
    }

    if (!has_bounds)
        return false;
    for (int i = 0; i < 3; ++i)
    {
        if (global_min[i] <= global_max[i])
            continue;
        // Nothing but gaps along this axis: the range of an axis without data.
        global_min[i] = 0.0;
        global_max[i] = 1.0;
    }

    // Add 5% padding.  Degenerate (flat) axes get a padding that is relative
    // to the magnitude of the data, so tiny-scale data (e.g. 1e-8 wide) is
    // still framed instead of collapsing to a dot inside a +-0.5 box.
    vec3 extent = global_max - global_min;
    vec3 pad    = extent * 0.05f;
    for (int i = 0; i < 3; ++i)
    {
        const double mag = std::max(std::abs(global_min[i]), std::abs(global_max[i]));
        if (!(extent[i] > 0.0) || extent[i] <= mag * 1e-12)
        {
            // Flat along this axis: pad by 5% of the magnitude, or 0.5 at zero.
            pad[i] = mag > 0.0 ? mag * 0.05 : 0.5;
        }
    }
    lo = global_min - pad;
    hi = global_max + pad;
    return true;
}

AxisLimits Axes3D::raw_x_limits() const
{
    if (xlim_)
        return *xlim_;
    vec3 lo, hi;
    if (auto_limits(lo, hi))
        return {lo.x, hi.x};
    return {0.0, 1.0};
}

AxisLimits Axes3D::raw_y_limits() const
{
    if (ylim_)
        return *ylim_;
    vec3 lo, hi;
    if (auto_limits(lo, hi))
        return {lo.y, hi.y};
    return {0.0, 1.0};
}

AxisLimits Axes3D::raw_z_limits() const
{
    if (zlim_)
        return *zlim_;
    vec3 lo, hi;
    if (auto_limits(lo, hi))
        return {lo.z, hi.z};
    return {0.0, 1.0};
}

AxisLimits Axes3D::effective_limits(int axis) const
{
    if (!equal_aspect_)
        return axis == 0 ? raw_x_limits() : axis == 1 ? raw_y_limits() : raw_z_limits();
    const AxisLimits raw[3] = {raw_x_limits(), raw_y_limits(), raw_z_limits()};

    // Widen every axis about its centre to the largest span.
    double span = 0.0;
    for (const AxisLimits& l : raw)
    {
        const double s = l.max - l.min;
        if (std::isfinite(s))
            span = std::max(span, std::abs(s));
    }
    const AxisLimits& l = raw[axis];
    const double      s = l.max - l.min;
    if (!(span > 0.0) || !std::isfinite(s) || std::abs(s) >= span)
        return l;
    const double center = (l.min + l.max) * 0.5;
    const double half   = (s < 0.0 ? -span : span) * 0.5;
    return {center - half, center + half};
}

AxisLimits Axes3D::x_limits() const
{
    return effective_limits(0);
}

AxisLimits Axes3D::y_limits() const
{
    return effective_limits(1);
}

AxisLimits Axes3D::z_limits() const
{
    return effective_limits(2);
}

TickResult Axes3D::compute_x_ticks() const
{
    auto lim = x_limits();
    return compute_ticks_for_range(lim.min, lim.max);
}

TickResult Axes3D::compute_y_ticks() const
{
    auto lim = y_limits();
    return compute_ticks_for_range(lim.min, lim.max);
}

TickResult Axes3D::compute_z_ticks() const
{
    auto lim = z_limits();
    return compute_ticks_for_range(lim.min, lim.max);
}

void Axes3D::auto_fit()
{
    // Shapes build their vertex data lazily; make sure it exists so the
    // bounds below include them.
    for (auto& s : series_)
    {
        if (auto* sh3d = dynamic_cast<ShapeSeries3D*>(s.get()))
            sh3d->rebuild_geometry();
    }

    vec3 lo, hi;
    if (!auto_limits(lo, hi))
    {
        xlim(-1.0f, 1.0f);
        ylim(-1.0f, 1.0f);
        zlim(-1.0f, 1.0f);
        return;
    }

    xlim(lo.x, hi.x);
    ylim(lo.y, hi.y);
    zlim(lo.z, hi.z);

    // Camera targets the center of the normalized cube (origin)
    camera_->target = {0.0f, 0.0f, 0.0f};

    // Distance based on fixed cube size, not data extent
    float cube_size     = box_half_size() * 2.0f;
    camera_->distance   = cube_size * 2.2f;
    camera_->ortho_size = camera_->perspective_matched_ortho_size();
    camera_->update_position_from_orbit();
}

void Axes3D::reset_camera()
{
    camera_->set_up_axis(Camera::UpAxis::Z);
    camera_->target          = {0.0f, 0.0f, 0.0f};
    camera_->azimuth         = 45.0f;
    camera_->elevation       = 30.0f;
    camera_->fov             = 45.0f;
    camera_->distance        = box_half_size() * 2.0f * 2.2f;
    camera_->projection_mode = Camera::ProjectionMode::Perspective;
    camera_->ortho_size      = camera_->perspective_matched_ortho_size();
    camera_->update_position_from_orbit();
}

LineSeries3D& Axes3D::line3d(std::span<const float> x,
                             std::span<const float> y,
                             std::span<const float> z)
{
    auto  series = std::make_unique<LineSeries3D>(x, y, z);
    auto* ptr    = series.get();
    series->set_auto_color_index(detail::next_color_slot(*this));
    series_.push_back(std::move(series));
    return *ptr;
}

ScatterSeries3D& Axes3D::scatter3d(std::span<const float> x,
                                   std::span<const float> y,
                                   std::span<const float> z)
{
    auto  series = std::make_unique<ScatterSeries3D>(x, y, z);
    auto* ptr    = series.get();
    series->set_auto_color_index(detail::next_color_slot(*this));
    series_.push_back(std::move(series));
    return *ptr;
}

SurfaceSeries& Axes3D::surface(std::span<const float> x_grid,
                               std::span<const float> y_grid,
                               std::span<const float> z_values)
{
    auto  series = std::make_unique<SurfaceSeries>(x_grid, y_grid, z_values);
    auto* ptr    = series.get();
    series->set_auto_color_index(detail::next_color_slot(*this));
    series_.push_back(std::move(series));
    return *ptr;
}

MeshSeries& Axes3D::mesh(std::span<const float> vertices, std::span<const uint32_t> indices)
{
    auto  series = std::make_unique<MeshSeries>(vertices, indices);
    auto* ptr    = series.get();
    series->set_auto_color_index(detail::next_color_slot(*this));
    series_.push_back(std::move(series));
    return *ptr;
}

ShapeSeries3D& Axes3D::shapes3d()
{
    auto  series = std::make_unique<ShapeSeries3D>();
    auto* ptr    = series.get();
    series->set_auto_color_index(detail::next_color_slot(*this));
    series_.push_back(std::move(series));
    return *ptr;
}

float Axes3D::projection_fit_scale(const Rect& vp) const
{
    // Bounding sphere of the normalized box: the box projects inside it for
    // every orientation, so fitting the sphere never jumps while orbiting.
    // Measured at the default camera distance and FOV so user zoom (distance,
    // ortho size, FOV) still works on top of the fit.
    constexpr float kRefDistance = box_half_size() * 2.0f * 2.2f;   // Axes3D() default
    constexpr float kRefTanHalf  = 0.41421356f;                     // tan(45 deg / 2)
    const float     radius       = box_half_size() * std::sqrt(3.0f);
    const float     tan_sphere = radius / std::sqrt(kRefDistance * kRefDistance - radius * radius);

    // The sphere may bleed a little past the viewport into the layout margin
    // around it (the subplot cell): tick labels, arrow tips and the title sit
    // in that margin, as they do for 2D axes.  The allowance is a fraction of
    // the viewport rather than a fixed pixel count, so the fit is the same at
    // any DPI scale and small panels are not squeezed by fixed margins.  With
    // it a landscape cell keeps scale 1: a single full-size 3D axes fills its
    // cell exactly as before the fit existed; only narrow cells zoom out.
    constexpr float kBleed = 0.035f;

    const float half_w = vp.w * 0.5f;
    const float half_h = vp.h * 0.5f;
    if (!(half_w > 0.0f) || !(half_h > 0.0f))
        return 1.0f;
    const float avail_w = half_w * (1.0f + kBleed);
    const float avail_h = half_h * (1.0f + kBleed);

    // At scale 1 a view-space tangent t maps to t / kRefTanHalf * half_h pixels
    // on both screen axes; widen until the sphere fits the tighter one.
    const float scale = tan_sphere / kRefTanHalf * half_h / std::min(avail_w, avail_h);
    return std::max(1.0f, scale);
}

mat4 Axes3D::projection_matrix(const Rect& vp) const
{
    const float aspect = vp.w / std::max(vp.h, 1.0f);
    mat4        proj   = camera_->projection_matrix(aspect);
    const float inv    = 1.0f / projection_fit_scale(vp);
    proj.m[0] *= inv;
    proj.m[5] *= inv;
    return proj;
}

vec3 Axes3D::draw_origin() const
{
    vec3             origin;
    const AxisLimits limits[3] = {x_limits(), y_limits(), z_limits()};
    for (int a = 0; a < 3; ++a)
    {
        const double range  = std::abs(limits[a].max - limits[a].min);
        const double centre = 0.5 * (limits[a].min + limits[a].max);
        // Within this many ranges of zero a float is off by less than a tenth of
        // a pixel.
        if (!(range > 0.0) || !std::isfinite(centre) || std::abs(centre) <= 1024.0 * range)
            continue;
        // On a grid of 1 to 256 ranges, so that it seldom changes.
        const double step = std::exp2(8.0 * std::ceil(std::log2(range) / 8.0));
        origin[a]         = std::round(centre / step) * step;
    }
    return origin;
}

mat4 Axes3D::data_to_normalized_matrix(const vec3& origin) const
{
    auto xl = x_limits();
    auto yl = y_limits();
    auto zl = z_limits();

    float hs = box_half_size();

    // Scale: map each axis range to [-hs, +hs]
    double xr = xl.max - xl.min;
    double yr = yl.max - yl.min;
    double zr = zl.max - zl.min;
    float  sx = xr > 1e-30 ? static_cast<float>((2.0 * hs) / xr) : 1.0f;
    float  sy = yr > 1e-30 ? static_cast<float>((2.0 * hs) / yr) : 1.0f;
    float  sz = zr > 1e-30 ? static_cast<float>((2.0 * hs) / zr) : 1.0f;

    // Center of data range
    auto cx = static_cast<float>((xl.min + xl.max) * 0.5 - origin.x);
    auto cy = static_cast<float>((yl.min + yl.max) * 0.5 - origin.y);
    auto cz = static_cast<float>((zl.min + zl.max) * 0.5 - origin.z);

    // Model = Scale * Translate(-center)
    // result = S * (p - c) = S*p - S*c
    // Column-major mat4:
    mat4 m  = mat4_identity();
    m.m[0]  = sx;
    m.m[5]  = sy;
    m.m[10] = sz;
    m.m[12] = -sx * cx;   // translation x
    m.m[13] = -sy * cy;   // translation y
    m.m[14] = -sz * cz;   // translation z
    m.m[15] = 1.0f;
    return m;
}

void Axes3D::zoom_limits(float factor)
{
    auto xl = raw_x_limits();
    auto yl = raw_y_limits();
    auto zl = raw_z_limits();

    auto zoom_range = [&](AxisLimits lim) -> AxisLimits
    {
        double center     = (lim.min + lim.max) * 0.5;
        double half_range = (lim.max - lim.min) * 0.5 * factor;
        double min_half   = std::max(std::abs(lim.min), std::abs(lim.max))
                          * std::numeric_limits<double>::epsilon() * 16.0;
        if (min_half < 1e-300)
            min_half = 1e-300;
        if (half_range < min_half)
            half_range = min_half;
        return {center - half_range, center + half_range};
    };

    auto new_xl = zoom_range(xl);
    auto new_yl = zoom_range(yl);
    auto new_zl = zoom_range(zl);

    xlim(new_xl.min, new_xl.max);
    ylim(new_yl.min, new_yl.max);
    zlim(new_zl.min, new_zl.max);
}

void Axes3D::zoom_limits_x(float factor)
{
    auto   xl         = raw_x_limits();
    double center     = (xl.min + xl.max) * 0.5;
    double half_range = (xl.max - xl.min) * 0.5 * factor;
    double min_half   = std::max(std::abs(xl.min), std::abs(xl.max))
                      * std::numeric_limits<double>::epsilon() * 16.0;
    if (min_half < 1e-300)
        min_half = 1e-300;
    if (half_range < min_half)
        half_range = min_half;
    xlim(center - half_range, center + half_range);
}

void Axes3D::zoom_limits_y(float factor)
{
    auto   yl         = raw_y_limits();
    double center     = (yl.min + yl.max) * 0.5;
    double half_range = (yl.max - yl.min) * 0.5 * factor;
    double min_half   = std::max(std::abs(yl.min), std::abs(yl.max))
                      * std::numeric_limits<double>::epsilon() * 16.0;
    if (min_half < 1e-300)
        min_half = 1e-300;
    if (half_range < min_half)
        half_range = min_half;
    ylim(center - half_range, center + half_range);
}

void Axes3D::zoom_limits_z(float factor)
{
    auto   zl         = raw_z_limits();
    double center     = (zl.min + zl.max) * 0.5;
    double half_range = (zl.max - zl.min) * 0.5 * factor;
    double min_half   = std::max(std::abs(zl.min), std::abs(zl.max))
                      * std::numeric_limits<double>::epsilon() * 16.0;
    if (min_half < 1e-300)
        min_half = 1e-300;
    if (half_range < min_half)
        half_range = min_half;
    zlim(center - half_range, center + half_range);
}

void Axes3D::pan_limits(float dx_screen, float dy_screen, float vp_w, float vp_h)
{
    const auto& cam = camera();

    // Camera right and up vectors in world (normalized) space
    vec3 forward = vec3_normalize(cam.target - cam.position);
    vec3 right   = vec3_normalize(vec3_cross(forward, cam.up));
    vec3 up      = vec3_cross(right, forward);

    // Exact world-units-per-pixel at the target plane, respecting viewport height
    // and narrow-cell projection_fit_scale.
    const float fit_scale =
        (vp_w > 1.0f && vp_h > 1.0f) ? projection_fit_scale(Rect{0.0f, 0.0f, vp_w, vp_h}) : 1.0f;
    float scale = cam.distance * 0.002f;
    if (cam.projection_mode == Camera::ProjectionMode::Orthographic)
    {
        scale =
            (vp_h > 1.0f) ? (2.0f * cam.ortho_size * fit_scale / vp_h) : (cam.ortho_size * 0.002f);
    }
    else if (vp_h > 1.0f)
    {
        const float half_h_world = cam.distance * std::tan(deg_to_rad(cam.fov) * 0.5f) * fit_scale;
        scale                    = (2.0f * half_h_world) / vp_h;
    }

    // World-space displacement (in normalized cube space)
    // Negate dx because dragging right should shift data left (show data to the right)
    vec3 world_delta = right * (-dx_screen * scale) + up * (dy_screen * scale);

    // Convert normalized-space displacement to data-space displacement per axis
    // using the effective visual span (so equal_aspect pans cleanly in screen space)
    // while shifting raw limits so equal_aspect widening is not baked into raw limits.
    const auto eff_xl = x_limits();
    const auto eff_yl = y_limits();
    const auto eff_zl = z_limits();
    const auto raw_xl = raw_x_limits();
    const auto raw_yl = raw_y_limits();
    const auto raw_zl = raw_z_limits();
    float      hs     = box_half_size();

    double x_range = eff_xl.max - eff_xl.min;
    double y_range = eff_yl.max - eff_yl.min;
    double z_range = eff_zl.max - eff_zl.min;

    double ddx = (x_range > 1e-30) ? world_delta.x * x_range / (2.0 * hs) : 0.0;
    double ddy = (y_range > 1e-30) ? world_delta.y * y_range / (2.0 * hs) : 0.0;
    double ddz = (z_range > 1e-30) ? world_delta.z * z_range / (2.0 * hs) : 0.0;

    xlim(raw_xl.min + ddx, raw_xl.max + ddx);
    ylim(raw_yl.min + ddy, raw_yl.max + ddy);
    zlim(raw_zl.min + ddz, raw_zl.max + ddz);
}

Rect axes3d_cell_rect(const Rect&        vp,
                      const FigureStyle& style,
                      float              fig_w,
                      float              fig_h,
                      float              margin_scale)
{
    auto grow = [margin_scale](float margin, float size)
    { return std::clamp(margin * margin_scale, 0.0f, size * 0.25f); };
    const float x0 = std::max(0.0f, vp.x - grow(style.margin_left, vp.w));
    const float y0 = std::max(0.0f, vp.y - grow(style.margin_top, vp.h));
    const float x1 = std::min(fig_w, vp.x + vp.w + grow(style.margin_right, vp.w));
    const float y1 = std::min(fig_h, vp.y + vp.h + grow(style.margin_bottom, vp.h));
    return Rect{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

}   // namespace spectra
