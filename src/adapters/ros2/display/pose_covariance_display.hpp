#pragma once

#include <string>

#include "display/message_display.hpp"
#include "display/pose_shape.hpp"

namespace spectra::adapters::ros2
{

// geometry_msgs/PoseWithCovarianceStamped: the pose and the ellipsoid of its
// position covariance.
class PoseCovarianceDisplay
    : public MessageDisplay<geometry_msgs::msg::PoseWithCovarianceStamped, adapt_pose_covariance>
{
   public:
    std::string type_id() const override { return "pose_covariance"; }
    std::string display_name() const override { return "Pose With Covariance"; }
    std::string icon() const override { return "PC"; }

   protected:
    void        submit(SceneManager&             scene,
                       const MessageFrame&       frame,
                       const spectra::Transform& frame_pose) override;
    std::string describe(const MessageFrame& frame) const override;
    void        draw_settings() override;
    void        write_config(ConfigWriter& out) const override;
    void        read_config(const ConfigReader& in) override;

   private:
    PoseShape       shape_;
    CovarianceShape covariance_;
};

}   // namespace spectra::adapters::ros2
