#pragma once

// The QoS that the publishers of a topic offer, and a subscription QoS that fits them.
// The choice itself is in subscription_qos.hpp.

#include <cstddef>
#include <string>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "subscription_qos.hpp"

namespace spectra::adapters::ros2
{

inline std::vector<TopicQos> offered_by(const std::vector<rclcpp::TopicEndpointInfo>& publishers)
{
    std::vector<TopicQos> offered;
    for (const auto& info : publishers)
    {
        const rclcpp::QoS& qos = info.qos_profile();
        offered.push_back({qos.reliability() == rclcpp::ReliabilityPolicy::Reliable,
                           qos.durability() == rclcpp::DurabilityPolicy::TransientLocal});
    }
    return offered;
}

// One entry per publisher that is known now.  Asks the ROS graph, which can take long while
// many nodes join; TopicInfo::publisher_qos has the same from the last discovery pass.
inline std::vector<TopicQos> offered_by_publishers(const rclcpp::Node& node,
                                                   const std::string&  topic)
{
    return offered_by(node.get_publishers_info_by_topic(topic));
}

inline rclcpp::QoS make_qos(const TopicQos& want, size_t depth)
{
    rclcpp::QoS qos{rclcpp::KeepLast(depth)};
    if (want.reliable)
        qos.reliable();
    else
        qos.best_effort();
    if (want.transient_local)
        qos.transient_local();
    else
        qos.durability_volatile();
    return qos;
}

// The strongest QoS that all current publishers of `topic` can serve.
inline rclcpp::QoS qos_for_publishers(const rclcpp::Node& node,
                                      const std::string&  topic,
                                      size_t              depth)
{
    return make_qos(choose_subscription_qos(offered_by_publishers(node, topic)), depth);
}

}   // namespace spectra::adapters::ros2
