// Hand mapping between spectra::Axes3D and fb::Axes3DStateT (see doc_state.hpp).

#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>

#include "doc/state_util.hpp"

namespace spectra::doc
{

using namespace detail;

namespace
{

constexpr vec3 DEFAULT_LIGHT_DIR = {1.0, 1.0, 1.0};

}   // namespace

fb::Axes3DStateT capture(const Axes3D& axes)
{
    fb::Axes3DStateT s;
    s.title            = axes.title();
    s.xlabel           = axes.xlabel();
    s.ylabel           = axes.ylabel();
    s.zlabel           = axes.zlabel();
    s.x_limits         = limits_state(axes.explicit_xlim());
    s.y_limits         = limits_state(axes.explicit_ylim());
    s.z_limits         = limits_state(axes.explicit_zlim());
    s.equal_aspect     = axes.equal_aspect();
    s.grid             = axes.grid_enabled();
    s.grid_planes      = static_cast<uint8_t>(axes.grid_planes());
    s.box_style        = static_cast<fb::BoxStyle>(axes.box_style());
    s.colorbar_visible = axes.colorbar_visible();
    s.colorbar_label   = axes.colorbar_label();
    s.lighting         = axes.lighting_enabled();
    s.light_mode       = static_cast<fb::LightMode>(axes.light_mode());
    const vec3 light   = axes.light_dir();
    if (light.x != DEFAULT_LIGHT_DIR.x || light.y != DEFAULT_LIGHT_DIR.y
        || light.z != DEFAULT_LIGHT_DIR.z)
        s.light_dir = std::make_unique<fb::Vec3>(vec3_state(light));
    s.fog = axes.fog();

    const Camera& cam   = axes.camera();
    s.camera_projection = static_cast<fb::Projection>(cam.projection_mode);
    s.camera_up_axis    = static_cast<fb::UpAxis>(cam.up_axis);
    s.camera_target     = vec3_state(cam.target);
    s.camera_azimuth    = cam.azimuth;
    s.camera_elevation  = cam.elevation;
    s.camera_distance   = cam.distance;
    s.camera_fov        = cam.fov;
    s.camera_near_clip  = cam.near_clip;
    s.camera_far_clip   = cam.far_clip;
    s.camera_ortho_size = cam.ortho_size;

    const AxisStyle& style = axes.axis_style();
    s.tick_color           = color_state(style.tick_color);
    s.label_color          = color_state(style.label_color);
    s.grid_color           = color_state(style.grid_color);
    s.label_size           = style.label_size;
    s.title_size           = style.title_size;
    s.tick_size            = style.tick_size;

    s.default_line_width  = axes.default_line_width();
    s.default_marker_size = axes.default_marker_size();
    return s;
}

void apply(const fb::Axes3DStateT& s, Axes3D& axes)
{
    axes.title(s.title);
    axes.xlabel(s.xlabel);
    axes.ylabel(s.ylabel);
    axes.zlabel(s.zlabel);
    if (s.x_limits)
        axes.xlim(s.x_limits->lower(), s.x_limits->upper());
    else
        axes.clear_xlim();
    if (s.y_limits)
        axes.ylim(s.y_limits->lower(), s.y_limits->upper());
    else
        axes.clear_ylim();
    if (s.z_limits)
        axes.zlim(s.z_limits->lower(), s.z_limits->upper());
    else
        axes.clear_zlim();
    axes.equal_aspect(s.equal_aspect);
    axes.grid(s.grid);
    axes.set_grid_planes(s.grid_planes);
    axes.box_style(static_cast<BoxStyle>(s.box_style));
    axes.show_colorbar(s.colorbar_visible);
    axes.set_colorbar_label(s.colorbar_label);
    axes.lighting_enabled(s.lighting);
    axes.light_mode(static_cast<LightMode>(s.light_mode));
    axes.light_dir(s.light_dir ? vec3_of(*s.light_dir) : DEFAULT_LIGHT_DIR);
    axes.fog(s.fog);

    Camera& cam = axes.camera();
    cam.set_projection(static_cast<Camera::ProjectionMode>(s.camera_projection));
    cam.set_up_axis(static_cast<Camera::UpAxis>(s.camera_up_axis));
    cam.fov        = s.camera_fov;
    cam.near_clip  = s.camera_near_clip;
    cam.far_clip   = s.camera_far_clip;
    cam.ortho_size = s.camera_ortho_size;
    cam.target     = vec3_of(s.camera_target);
    cam.azimuth    = s.camera_azimuth;
    cam.elevation  = s.camera_elevation;
    cam.distance   = s.camera_distance;
    cam.update_position_from_orbit();

    AxisStyle& style  = axes.axis_style();
    style.tick_color  = color_of(s.tick_color);
    style.label_color = color_of(s.label_color);
    style.grid_color  = color_of(s.grid_color);
    style.label_size  = s.label_size;
    style.title_size  = s.title_size;
    style.tick_size   = s.tick_size;

    axes.set_series_defaults(s.default_line_width, s.default_marker_size);
}

}   // namespace spectra::doc
