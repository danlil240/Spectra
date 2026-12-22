#pragma once

// How a 3D axes is seen: its camera, limits and matrices, and the faces of the
// box that are at the back.  Computed once per axes and drawing.

#include <optional>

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

    // Data space -> box space (the box is centred on the origin, half its size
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
};

Axes3DView axes3d_view(const Axes3D& axes);

}   // namespace spectra
