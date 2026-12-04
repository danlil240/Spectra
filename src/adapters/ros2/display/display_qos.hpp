#pragma once

#ifdef SPECTRA_USE_ROS2

    #include <chrono>
    #include <cstddef>
    #include <string>
    #include <vector>

    #include <rclcpp/rclcpp.hpp>

    #include "subscription_qos.hpp"

namespace spectra::adapters::ros2
{

// QoS of a display's own subscription to a topic that is often latched (maps, plans,
// markers).  Asks for reliable delivery and for the last sample of a latched topic only
// when every current publisher offers it, because a request that a publisher cannot meet
// gets no messages at all.  Publishers come and go, so the choice is checked again later.
class DisplayQos
{
   public:
    static constexpr std::chrono::milliseconds kCheckPeriod{1000};

    // The QoS to subscribe with now.
    rclcpp::QoS choose(rclcpp::Node& node, const std::string& topic, size_t depth)
    {
        requested_  = choose_subscription_qos(offered(node, topic));
        next_check_ = std::chrono::steady_clock::now() + kCheckPeriod;

        rclcpp::QoS qos{rclcpp::KeepLast(depth)};
        if (requested_.reliable)
            qos.reliable();
        else
            qos.best_effort();
        if (requested_.transient_local)
            qos.transient_local();
        return qos;
    }

    // True when the publishers changed so that the subscription made with choose() has to
    // be made again.  Cheap to call every frame: it looks once per kCheckPeriod.
    bool outdated(rclcpp::Node& node, const std::string& topic)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_check_)
            return false;
        next_check_ = now + kCheckPeriod;
        return subscription_qos_outdated(requested_, offered(node, topic));
    }

   private:
    static std::vector<TopicQos> offered(rclcpp::Node& node, const std::string& topic)
    {
        std::vector<TopicQos> out;
        for (const auto& info : node.get_publishers_info_by_topic(topic))
        {
            const rclcpp::QoS& qos = info.qos_profile();
            out.push_back({qos.reliability() == rclcpp::ReliabilityPolicy::Reliable,
                           qos.durability() == rclcpp::DurabilityPolicy::TransientLocal});
        }
        return out;
    }

    TopicQos                              requested_;
    std::chrono::steady_clock::time_point next_check_{};
};

}   // namespace spectra::adapters::ros2

#endif
