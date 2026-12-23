#pragma once

#ifdef SPECTRA_USE_ROS2

    #include <chrono>
    #include <cstddef>
    #include <span>
    #include <string>

    #include <rclcpp/rclcpp.hpp>

    #include "publisher_qos.hpp"
    #include "topic_discovery.hpp"

namespace spectra::adapters::ros2
{

// QoS of a display's own subscription.  Asks for reliable delivery and for the last sample
// of a latched topic only when every current publisher offers it, because a request that a
// publisher cannot meet gets no messages at all.  Publishers come and go, and a new topic is
// known before its publishers are, so the choice is checked again later.
class DisplayQos
{
   public:
    static constexpr std::chrono::milliseconds kCheckPeriod{500};

    // `stream`: sensor data, where a lost message is better than a publisher that waits for
    // us.  Reliable delivery is then asked for only on a latched topic, which needs it.
    explicit DisplayQos(bool stream = false) : stream_(stream) {}

    // The QoS to subscribe with now.
    rclcpp::QoS choose(std::span<const TopicQos> offered, size_t depth)
    {
        requested_ = choose_subscription_qos(offered);
        if (stream_ && !requested_.transient_local)
            requested_.reliable = false;
        next_check_ = std::chrono::steady_clock::now() + kCheckPeriod;
        return make_qos(requested_, depth);
    }

    // True when the publishers changed so that the subscription made with choose() has to
    // be made again.  Cheap to call every frame: it looks once per kCheckPeriod.
    bool outdated(const TopicDiscovery* discovery, const std::string& topic)
    {
        const auto now = std::chrono::steady_clock::now();
        if (!discovery || now < next_check_)
            return false;
        next_check_ = now + kCheckPeriod;
        return subscription_qos_outdated(requested_, discovery->topic(topic).publisher_qos);
    }

    // Every publisher keeps its last message for late subscribers.
    bool latched() const { return requested_.transient_local; }

   private:
    bool                                  stream_;
    TopicQos                              requested_;
    std::chrono::steady_clock::time_point next_check_{};
};

}   // namespace spectra::adapters::ros2

#endif
