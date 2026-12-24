#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <spectra/math3d.hpp>

#include "display/message_display.hpp"
#include "display/pose_shape.hpp"

namespace spectra::adapters::ros2
{

// nav_msgs/Odometry: the pose, the way it came and the position covariance.
class OdometryDisplay : public MessageDisplay<nav_msgs::msg::Odometry, adapt_odometry>
{
   public:
    OdometryDisplay() : MessageDisplay(kMaxPending) {}

    std::string type_id() const override { return "odometry"; }
    std::string display_name() const override { return "Odometry"; }
    std::string icon() const override { return "OD"; }

    const std::vector<spectra::vec3>& trail() const { return trail_; }

    // Two minutes of trail.
    int64_t playback_history_ns() const override { return show_trail_ ? 120'000'000'000 : 0; }

   protected:
    void        on_frame(const MessageFrame& frame) override;
    void        on_clear() override;
    void        submit(SceneManager&             scene,
                       const MessageFrame&       frame,
                       const spectra::Transform& frame_pose) override;
    std::string describe(const MessageFrame& frame) const override;
    void        draw_settings() override;
    void        write_config(ConfigWriter& out) const override;
    void        read_config(const ConfigReader& in) override;

   private:
    static constexpr size_t kMaxPending     = 5000;   // messages between two frames
    static constexpr int    kMaxTrailPoints = 100'000;

    void limit_trail();

    PoseShape       shape_;
    CovarianceShape covariance_;
    bool            show_trail_{true};
    int             trail_points_{2000};
    float           trail_spacing_{0.05f};   // metres
    float           trail_width_{2.0f};      // pixels
    spectra::Color  trail_color_{0.31f, 0.78f, 1.0f, 1.0f};

    // In the message's frame, so it moves with it when the fixed frame changes.
    std::vector<spectra::vec3>   trail_;
    std::string                  trail_frame_;
    uint64_t                     trail_stamp_ns_{0};
    bool                         trail_changed_{false};
    SceneResourceId              trail_id_{next_scene_key(), 0};
    std::shared_ptr<SceneEntity> trail_entity_;
    spectra::vec3                trail_origin_{};
};

}   // namespace spectra::adapters::ros2
