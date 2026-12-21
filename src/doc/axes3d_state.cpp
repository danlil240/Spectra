// Mapping between spectra::Axes3D and fb::Axes3DStateT (see doc_state.hpp):
// the fields the schema marks manual; generated/doc_state_mapping.cpp does
// the rest.

#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>

#include "doc/generated/doc_state_mapping.hpp"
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
    capture_generated(axes, s);
    const vec3 light = axes.light_dir();
    if (light.x != DEFAULT_LIGHT_DIR.x || light.y != DEFAULT_LIGHT_DIR.y
        || light.z != DEFAULT_LIGHT_DIR.z)
        s.light_dir = std::make_unique<fb::Vec3>(vec3_state(light));
    s.default_line_width  = axes.default_line_width();
    s.default_marker_size = axes.default_marker_size();
    return s;
}

void apply(const fb::Axes3DStateT& s, Axes3D& axes)
{
    apply_generated(s, axes);
    axes.light_dir(s.light_dir ? vec3_of(*s.light_dir) : DEFAULT_LIGHT_DIR);
    // After the generated part has set the orbit (target, azimuth,
    // elevation, distance).
    axes.camera().update_position_from_orbit();
    axes.set_series_defaults(s.default_line_width, s.default_marker_size);
}

}   // namespace spectra::doc
