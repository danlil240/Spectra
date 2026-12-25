#pragma once

// What the pointer is on in the 3D scene: the ray through it against the shapes that are
// drawn, not against the boxes around them.

#include <optional>

#include <spectra/math3d.hpp>

#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

struct ScenePickHit
{
    enum class Kind
    {
        On,       // on something drawn
        Beside,   // a few pixels away from a line, a point or something tiny
        Map,      // on a picture: what lies on it goes first
        Grid,
    };

    Kind   kind{Kind::On};
    double distance{0.0};   // along the ray
};

// Where the ray meets the entity; nothing when it passes by.
std::optional<ScenePickHit> pick_scene_entity(const SceneEntity&  entity,
                                              const spectra::Ray& ray,
                                              const ScenePixel&   pixel);

}   // namespace spectra::adapters::ros2
