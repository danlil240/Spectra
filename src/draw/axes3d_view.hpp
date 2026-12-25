#pragma once

// How a 3D axes is seen: its camera, limits and matrices, and the faces of the
// box that are at the back.  Computed once per axes and drawing.

#include <optional>
#include <span>
#include <vector>

#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/math3d.hpp>

#include "core/axes3d_box.hpp"

namespace spectra
{

struct Axes3DView
{
    Camera camera;   // with orbit angles that were assigned directly applied
    Rect   viewport;
    double lo[3] = {};   // limits: x, y, z
    double hi[3] = {};

    // The matrices count from this point of data space (Axes3D::draw_origin()).
    vec3 origin;
    // Data space - origin -> box space (the box is centred on zero, half its size
    // is Axes3D::box_half_size()) -> camera -> clip space.
    mat4 model, view, projection;
    mat4 data_to_clip;

    axes3d_box::BoxFaces faces;

    struct ScreenPoint
    {
        float x = 0.0f, y = 0.0f;   // figure pixels
        float depth = 0.0f;         // 0 near ... 1 far
    };
    // Nothing for a point behind the camera.
    [[nodiscard]] std::optional<ScreenPoint> project(const vec3& data) const;
    // Its depth when it is drawn `px` pixels nearer (lifted_depth in line3d.vert and
    // scatter3d.vert).
    [[nodiscard]] float lifted_depth(const vec3& data, float px) const;
    // Length on the screen, modulo `period` pixels, of the line through the points
    // up to each of them.  It starts anew after a gap; behind the camera it is zero.
    // The points count from `origin`.
    [[nodiscard]] std::vector<float> dash_phases(std::span<const float> x,
                                                 std::span<const float> y,
                                                 std::span<const float> z,
                                                 double                 period) const;
    [[nodiscard]] vec3               to_box(const vec3& data) const
    {
        return mat4_mul_vec4(model, vec4{data - origin, 1.0}).xyz();
    }
};

Axes3DView axes3d_view(const Axes3D& axes);

}   // namespace spectra
