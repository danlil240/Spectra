#pragma once

#ifdef SPECTRA_USE_ROS2

    #include <algorithm>
    #include <cstddef>
    #include <string>

    #include <rclcpp/rclcpp.hpp>

namespace spectra::adapters::ros2
{

// QoS for topics that are often latched (maps, plans, markers).  Asks for
// reliable delivery and for the last sample of a latched topic only when every
// current publisher offers it, because a request that a publisher cannot meet
// gets no messages at all.
inline rclcpp::QoS latched_display_qos(rclcpp::Node& node, const std::string& topic, size_t depth)
{
    const auto publishers = node.get_publishers_info_by_topic(topic);
    const bool reliable   = !publishers.empty()
                          && std::all_of(publishers.begin(),
                                         publishers.end(),
                                         [](const rclcpp::TopicEndpointInfo& info) {
                                             return info.qos_profile().reliability()
                                                    == rclcpp::ReliabilityPolicy::Reliable;
                                         });
    const bool latched = reliable
                         && std::all_of(publishers.begin(),
                                        publishers.end(),
                                        [](const rclcpp::TopicEndpointInfo& info) {
                                            return info.qos_profile().durability()
                                                   == rclcpp::DurabilityPolicy::TransientLocal;
                                        });

    rclcpp::QoS qos{rclcpp::KeepLast(depth)};
    if (reliable)
        qos.reliable();
    else
        qos.best_effort();
    if (latched)
        qos.transient_local();
    return qos;
}

}   // namespace spectra::adapters::ros2

#endif
