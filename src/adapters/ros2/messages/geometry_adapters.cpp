#include "messages/geometry_adapters.hpp"

#include <cmath>
#include <optional>

namespace spectra::adapters::ros2
{

namespace
{
template <typename FrameT, typename HeaderT>
std::shared_ptr<FrameT> make_frame(const HeaderT& header, const std::string& topic)
{
    auto frame      = std::make_shared<FrameT>();
    frame->topic    = topic;
    frame->frame_id = header.frame_id;
    frame->stamp_ns = static_cast<uint64_t>(header.stamp.sec) * 1'000'000'000ULL
                      + static_cast<uint64_t>(header.stamp.nanosec);
    return frame;
}

template <typename VectorT>
spectra::vec3 to_vec3(const VectorT& v)
{
    return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
}

bool finite(const spectra::vec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

std::optional<spectra::Transform> to_transform(const geometry_msgs::msg::Pose& pose)
{
    const spectra::quat q{pose.orientation.x,
                          pose.orientation.y,
                          pose.orientation.z,
                          pose.orientation.w};
    spectra::Transform  transform;
    transform.translation = to_vec3(pose.position);
    const double length   = spectra::quat_length(q);
    if (!finite(transform.translation) || !std::isfinite(length))
        return std::nullopt;
    transform.rotation = length < 1e-3 ? spectra::quat_identity() : spectra::quat_normalize(q);
    return transform;
}

void set_pose(PoseCovarianceFrame& frame, const geometry_msgs::msg::PoseWithCovariance& pose)
{
    if (const auto transform = to_transform(pose.pose))
        frame.pose = *transform;
    else
        frame.problem = "The pose is not finite";
    frame.covariance = pose.covariance;
}

void set_vectors(VectorPairFrame& frame, const spectra::vec3& linear, const spectra::vec3& angular)
{
    frame.linear  = linear;
    frame.angular = angular;
    if (!finite(linear) || !finite(angular))
        frame.problem = "The message has values that are not finite";
}
}   // namespace

MessageFramePtr adapt_odometry(const nav_msgs::msg::Odometry& msg, const std::string& topic)
{
    auto frame = make_frame<OdometryFrame>(msg.header, topic);
    set_pose(*frame, msg.pose);
    frame->child_frame_id   = msg.child_frame_id;
    frame->linear_velocity  = to_vec3(msg.twist.twist.linear);
    frame->angular_velocity = to_vec3(msg.twist.twist.angular);
    return frame;
}

MessageFramePtr adapt_pose_covariance(const geometry_msgs::msg::PoseWithCovarianceStamped& msg,
                                      const std::string&                                   topic)
{
    auto frame = make_frame<PoseCovarianceFrame>(msg.header, topic);
    set_pose(*frame, msg.pose);
    return frame;
}

MessageFramePtr adapt_pose_array(const geometry_msgs::msg::PoseArray& msg, const std::string& topic)
{
    auto frame = make_frame<PoseArrayFrame>(msg.header, topic);
    frame->poses.reserve(msg.poses.size());
    for (const auto& pose : msg.poses)
    {
        if (const auto transform = to_transform(pose))
            frame->poses.push_back(*transform);
        else
            ++frame->dropped;
    }
    return frame;
}

MessageFramePtr adapt_polygon(const geometry_msgs::msg::PolygonStamped& msg,
                              const std::string&                        topic)
{
    auto frame = make_frame<PolygonFrame>(msg.header, topic);
    frame->points.reserve(msg.polygon.points.size());
    for (const auto& point : msg.polygon.points)
    {
        const spectra::vec3 p = to_vec3(point);
        if (finite(p))
            frame->points.push_back(p);
        else
            frame->problem = "The polygon has points that are not finite";
    }
    return frame;
}

MessageFramePtr adapt_twist(const geometry_msgs::msg::TwistStamped& msg, const std::string& topic)
{
    auto frame = make_frame<VectorPairFrame>(msg.header, topic);
    set_vectors(*frame, to_vec3(msg.twist.linear), to_vec3(msg.twist.angular));
    return frame;
}

MessageFramePtr adapt_wrench(const geometry_msgs::msg::WrenchStamped& msg, const std::string& topic)
{
    auto frame = make_frame<VectorPairFrame>(msg.header, topic);
    set_vectors(*frame, to_vec3(msg.wrench.force), to_vec3(msg.wrench.torque));
    return frame;
}

MessageFramePtr adapt_range(const sensor_msgs::msg::Range& msg, const std::string& topic)
{
    auto frame           = make_frame<RangeFrame>(msg.header, topic);
    frame->field_of_view = static_cast<double>(msg.field_of_view);
    frame->min_range     = static_cast<double>(msg.min_range);
    frame->max_range     = static_cast<double>(msg.max_range);
    frame->range         = static_cast<double>(msg.range);

    if (!std::isfinite(frame->field_of_view) || std::isnan(frame->range))
    {
        frame->problem = "The range is not a number";
    }
    else if (msg.min_range == msg.max_range)
    {
        // A detector: -Inf says that something is closer than its distance.
        frame->detected = frame->range < 0.0 || frame->range <= frame->max_range;
        frame->distance = frame->max_range;
    }
    else
    {
        frame->detected = frame->range >= frame->min_range && frame->range <= frame->max_range;
        frame->distance = frame->range;
    }
    if (!std::isfinite(frame->distance) || frame->distance <= 0.0)
    {
        frame->detected = false;
        frame->distance = 0.0;
    }
    return frame;
}

}   // namespace spectra::adapters::ros2
