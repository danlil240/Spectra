#pragma once

#ifdef SPECTRA_USE_ROS2

    #include <chrono>
    #include <cstddef>
    #include <span>
    #include <string>
    #include <utility>
    #include <vector>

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
        guessed_    = offered.empty();
        requested_  = wanted(offered);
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
        next_check_                         = now + kCheckPeriod;
        const std::vector<TopicQos> offered = discovery->topic(topic).publisher_qos;
        if (offered.empty())
            return false;
        if (std::exchange(guessed_, false))
            return wanted(offered) != requested_;
        return subscription_qos_outdated(requested_, offered);
    }

    // Every publisher keeps its last message for late subscribers.
    bool latched() const { return requested_.transient_local; }

   private:
    TopicQos wanted(std::span<const TopicQos> offered) const
    {
        TopicQos qos = choose_subscription_qos(offered);
        if (stream_ && !qos.transient_local)
            qos.reliable = false;
        return qos;
    }

    bool                                  stream_;
    bool                                  guessed_{false};   // requested_, without a publisher
    TopicQos                              requested_;
    std::chrono::steady_clock::time_point next_check_{};
};

}   // namespace spectra::adapters::ros2

#endif
