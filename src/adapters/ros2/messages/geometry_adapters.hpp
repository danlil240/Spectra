#pragma once

// Messages of the simple geometry displays, in the form they are drawn from.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <geometry_msgs/msg/polygon_stamped.hpp>
#include <geometry_msgs/msg/pose_array.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/twist_stamped.hpp>
#include <geometry_msgs/msg/wrench_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/range.hpp>

#include <spectra/math3d.hpp>

namespace spectra::adapters::ros2
{

struct MessageFrame
{
    virtual ~MessageFrame() = default;

    std::string topic;
    std::string frame_id;
    uint64_t    stamp_ns{0};
    std::string problem;   // why the message cannot be drawn, or empty
};

using MessageFramePtr = std::shared_ptr<const MessageFrame>;

// Poses with an all-zero quaternion, which many publishers send, have no
// rotation.  Positions and quaternions that are not finite are a problem.
struct PoseCovarianceFrame : MessageFrame
{
    spectra::Transform     pose{};
    std::array<double, 36> covariance{};   // row-major x, y, z, roll, pitch, yaw
};

struct OdometryFrame : PoseCovarianceFrame
{
    std::string   child_frame_id;
    spectra::vec3 linear_velocity{};   // in the child frame
    spectra::vec3 angular_velocity{};
};

struct PoseArrayFrame : MessageFrame
{
    std::vector<spectra::Transform> poses;
    size_t                          dropped{0};   // not finite
};

struct PolygonFrame : MessageFrame
{
    std::vector<spectra::vec3> points;   // the last one is connected to the first
};

// Twist: linear and angular velocity.  Wrench: force and torque.
struct VectorPairFrame : MessageFrame
{
    spectra::vec3 linear{};
    spectra::vec3 angular{};
};

struct RangeFrame : MessageFrame
{
    double field_of_view{0.0};   // rad, the full angle
    double min_range{0.0};
    double max_range{0.0};
    double range{0.0};
    bool   detected{false};
    // How far the sensor sees: the range, or for a detector with a fixed
    // distance (min_range equal to max_range) that distance.
    double distance{0.0};
};

MessageFramePtr adapt_odometry(const nav_msgs::msg::Odometry& msg, const std::string& topic);
MessageFramePtr adapt_pose_covariance(const geometry_msgs::msg::PoseWithCovarianceStamped& msg,
                                      const std::string&                                   topic);
MessageFramePtr adapt_pose_array(const geometry_msgs::msg::PoseArray& msg,
                                 const std::string&                   topic);
MessageFramePtr adapt_polygon(const geometry_msgs::msg::PolygonStamped& msg,
                              const std::string&                        topic);
MessageFramePtr adapt_twist(const geometry_msgs::msg::TwistStamped& msg, const std::string& topic);
MessageFramePtr adapt_wrench(const geometry_msgs::msg::WrenchStamped& msg,
                             const std::string&                       topic);
MessageFramePtr adapt_range(const sensor_msgs::msg::Range& msg, const std::string& topic);

}   // namespace spectra::adapters::ros2
