#pragma once

// DisplaySubscription — the one way a 3D display subscribes to its topic.
//
// The callback runs on an executor thread and may use the display that owns this object:
// close() and the destructor return only when no call is running and none will start.  Make
// it the last member of the display, so that it goes first, and call close(), which
// set_topic() and disable() do too, without holding a lock that the callback takes.
//
// It also looks for the topic again until it exists, subscribes with a QoS that fits the
// publishers and does so again when they change, and knows when messages are overdue.
//
// All calls on the UI thread.

#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "callback_gate.hpp"
#include "display/display_qos.hpp"
#include "display/display_state.hpp"
#include "display/message_age.hpp"
#include "display/subscribe_retry.hpp"

namespace spectra::adapters::ros2
{

class TopicDiscovery;

class DisplaySubscription
{
   public:
    // `stream`: see DisplayQos.
    explicit DisplaySubscription(bool stream = false) : qos_(stream) {}
    ~DisplaySubscription() { close(); }

    DisplaySubscription(const DisplaySubscription&)            = delete;
    DisplaySubscription& operator=(const DisplaySubscription&) = delete;

    // Subscribes on `node` from the next due() on; null while a bag is open.
    void enable(rclcpp::Node::SharedPtr node);
    void disable();
    // Drops the subscription now and makes a new one at the next due().
    void restart();
    void close();

    // Once per update.  The type of the topic when the caller should subscribe<>() now;
    // `types` are the ones it can take.
    std::optional<std::string> due(const TopicDiscovery*           discovery,
                                   const std::string&              topic,
                                   const std::vector<std::string>& types);

    // on_message(const MsgT::ConstSharedPtr&)
    template <typename MsgT, typename Fn>
    void subscribe(const std::string& topic, size_t depth, Fn on_message)
    {
        auto feed = std::make_shared<Feed>();
        try
        {
            subscription_ = node_->create_subscription<MsgT>(
                topic,
                qos_.choose(*node_, topic, depth),
                [feed, on_message = std::move(on_message)](typename MsgT::ConstSharedPtr msg)
                {
                    call_through_gate(feed->gate,
                                      [&]
                                      {
                                          feed->arrived();
                                          on_message(msg);
                                      });
                });
            feed_ = std::move(feed);
            problem_.clear();
            retry_.done();
        }
        catch (const std::exception& ex)
        {
            problem_ = ex.what();
        }
    }

    bool active() const { return subscription_ != nullptr; }
    // Fills in the part of the facts that is about the subscription.
    void describe(DisplayFacts& facts) const;
    // Seconds since the last message, when the next one is overdue.
    std::optional<double> silent_for() const;

   private:
    // Owned together with the callback.
    struct Feed
    {
        CallbackGate gate;

        void arrived();

        std::mutex age_mutex;
        MessageAge age;
    };

    rclcpp::Node::SharedPtr             node_;
    rclcpp::SubscriptionBase::SharedPtr subscription_;
    std::shared_ptr<Feed>               feed_;
    DisplayQos                          qos_;
    SubscribeRetry                      retry_;
    std::string                         problem_;
    bool                                wrong_type_{false};
};

}   // namespace spectra::adapters::ros2
