#include "display/pose_covariance_display.hpp"

#include <format>
#include <utility>

namespace spectra::adapters::ros2
{

void PoseCovarianceDisplay::submit(SceneManager&             scene,
                                   const MessageFrame&       frame,
                                   const spectra::Transform& frame_pose)
{
    const auto& pose   = static_cast<const PoseCovarianceFrame&>(frame);
    SceneEntity entity = make_entity(frame, "pose");
    entity.transform   = frame_pose.compose(pose.pose);
    shape_.apply(entity);
    scene.add_entity(std::move(entity));

    SceneEntity ellipsoid = make_entity(frame, "pose_covariance", " covariance");
    if (covariance_.apply(ellipsoid, pose, frame_pose))
        scene.add_entity(std::move(ellipsoid));
}

std::string PoseCovarianceDisplay::describe(const MessageFrame& frame) const
{
    const auto& p = static_cast<const PoseCovarianceFrame&>(frame).pose.translation;
    return std::format("Pose at {:.2f}, {:.2f}, {:.2f}", p.x, p.y, p.z);
}

void PoseCovarianceDisplay::draw_settings()
{
    shape_.draw_settings();
    covariance_.draw_settings();
}

void PoseCovarianceDisplay::write_config(ConfigWriter& out) const
{
    shape_.write_config(out);
    covariance_.write_config(out);
}

void PoseCovarianceDisplay::read_config(const ConfigReader& in)
{
    shape_.read_config(in);
    covariance_.read_config(in);
}

}   // namespace spectra::adapters::ros2
