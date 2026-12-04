#pragma once

// What several displays draw poses with.

#include <memory>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/math3d.hpp>

#include "display/config_blob.hpp"
#include "messages/geometry_adapters.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

// A colour picker.  Without `alpha`, color.a stays as it is.
void edit_color(const char* label, spectra::Color& color, bool alpha = true);

// An arrow along +X, or three axes, with their settings.
struct PoseShape
{
    bool           axes{false};
    float          length{0.8f};   // metres
    spectra::Color color{1.0f, 0.55f, 0.31f, 1.0f};

    void draw_settings();
    void write_config(ConfigWriter& out) const;
    void read_config(const ConfigReader& in);
    // Into the entity, whose transform is the pose.
    void apply(SceneEntity& entity) const;
};

// The position covariance of a pose, as an ellipsoid.
struct CovarianceShape
{
    bool           visible{true};
    float          sigmas{2.0f};
    spectra::Color color{0.75f, 0.4f, 0.95f, 0.35f};

    void draw_settings();
    void write_config(ConfigWriter& out) const;
    void read_config(const ConfigReader& in);
    // Into the entity, which gets its transform.  False when there is nothing
    // to draw.
    bool apply(SceneEntity&               entity,
               const PoseCovarianceFrame& frame,
               const spectra::Transform&  frame_pose) const;
};

// Instances of a primitive that stands along Z (cylinder, cone) laid along +X
// of every pose: from `start` to `start + length`, `width` across.  Positions
// are taken relative to `origin`.
std::shared_ptr<const SceneInstanceData> make_pose_instances(
    const std::vector<spectra::Transform>& poses,
    const spectra::vec3&                   origin,
    double                                 start,
    double                                 length,
    double                                 width);

}   // namespace spectra::adapters::ros2
