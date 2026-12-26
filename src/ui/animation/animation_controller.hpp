#pragma once

#include <cstdint>
#include <optional>
#include <spectra/animator.hpp>
#include <spectra/axes.hpp>
#include <spectra/camera.hpp>
#include <vector>

#include "core/live_objects.hpp"

namespace spectra
{

class Camera;

// Manages active UI animations (zoom transitions, pan inertia, auto-fit).
// Called once per frame from the main loop. All animations are cancelable
// by new user input — no animation queue buildup.
class AnimationController
{
   public:
    using AnimId = uint32_t;

    AnimationController() = default;

    // Animate axis limits from current values to target over duration_sec.
    // Returns an ID that can be used to cancel the animation.
    AnimId animate_axis_limits(Axes&      axes,
                               AxisLimits target_x,
                               AxisLimits target_y,
                               float      duration_sec,
                               EasingFn   easing);

    // Animate inertial pan: applies a velocity that decelerates to zero.
    // Velocities are in axis-space units/sec: data units on a linear axis,
    // decades (Log10) or octaves (Log2) on a log axis.
    AnimId animate_inertial_pan(Axes& axes, float vx_data, float vy_data, float duration_sec);

    // Animate camera from current state to target over duration_sec.
    AnimId animate_camera(Camera&       camera,
                          const Camera& target,
                          float         duration_sec,
                          EasingFn      easing);

    // Cancel a specific animation by ID.
    void cancel(AnimId id);

    // Cancel all animations targeting a specific Axes.
    void cancel_for_axes(Axes* axes);

    // Cancel all camera animations targeting a specific Camera.
    void cancel_for_camera(const Camera* camera);

    // Cancel every active animation.
    void cancel_all();

    // Advance all active animations by dt seconds. Call once per frame.
    void update(float dt);

    // True if any animation is still running.
    bool has_active_animations() const;

    // Number of currently active animations.
    size_t active_count() const;

    // If a limit animation is active for this axes, return its target.
    // Returns false if no active limit animation exists for the axes.
    bool get_pending_target(const Axes* axes, AxisLimits& out_x, AxisLimits& out_y) const;

    // Where a running limit animation or pan inertia takes x of the axes.
    std::optional<AxisLimits> x_target(const Axes& axes) const;

   private:
    struct LimitAnim
    {
        AnimId        id;
        AxesRef<Axes> axes;
        AxisLimits    start_x, start_y;
        AxisLimits    target_x, target_y;
        float         elapsed  = 0.0f;
        float         duration = 0.15f;
        EasingFn      easing   = ease::ease_out;
        bool          finished = false;
    };

    struct InertialPanAnim
    {
        AnimId        id;
        AxesRef<Axes> axes;
        float         vx_data;   // initial velocity in axis-space units/sec
        float         vy_data;
        float         elapsed  = 0.0f;
        float         duration = 0.3f;
        bool          finished = false;
    };

    struct CameraAnim
    {
        AnimId                 id;
        Camera*                camera;
        float                  start_azimuth, start_elevation, start_distance;
        float                  start_fov, start_ortho_size;
        float                  target_azimuth, target_elevation, target_distance;
        float                  target_fov, target_ortho_size;
        Camera::ProjectionMode target_projection = Camera::ProjectionMode::Perspective;
        float                  elapsed           = 0.0f;
        float                  duration          = 0.5f;
        EasingFn               easing            = ease::ease_out;
        bool                   finished          = false;
    };

    AnimId next_id_ = 1;

    std::vector<LimitAnim>       limit_anims_;
    std::vector<InertialPanAnim> inertial_anims_;
    std::vector<CameraAnim>      camera_anims_;

    void gc();   // Remove finished animations
};

}   // namespace spectra
