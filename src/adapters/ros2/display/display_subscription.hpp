#pragma once

// DisplaySubscription — the one way a 3D display subscribes to its topic.
//
// The callback runs on a thread of this subscription, so that a large message holds up
// neither the other displays nor TF.  It may use the display that owns this object: close()
// and the destructor return only when no call is running and none will start.  Make it the
// last member of the display, so that it goes first, and call close(), which restart() and
// disable() do too, without holding a lock that the callback takes.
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

#include "display/callback_thread.hpp"
#include "display/display_qos.hpp"
#include "display/display_state.hpp"
#include "display/message_age.hpp"
#include "display/subscribe_retry.hpp"
#include "ros_error.hpp"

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
        close();
        try
        {
            feed_ = std::make_unique<Feed>(*node_, topic);
            rclcpp::SubscriptionOptions options;
            options.callback_group = feed_->thread.group();
            subscription_          = node_->create_subscription<MsgT>(
                topic,
                qos_.choose(offered_, depth),
                [feed = feed_.get(), on_message = std::move(on_message)](
                    typename MsgT::ConstSharedPtr msg) { feed->take([&] { on_message(msg); }); },
                options);
            problem_.clear();
            retry_.done();
        }
        catch (const std::exception& ex)
        {
            close();
            problem_ = ex.what();
        }
    }

    bool active() const { return subscription_ != nullptr; }
    // Fills in the part of the facts that is about the subscription.
    void describe(DisplayFacts& facts) const;
    // Seconds since the last message, when the next one is overdue.
    std::optional<double> silent_for() const;

   private:
    // What the callback uses.
    struct Feed
    {
        Feed(rclcpp::Node& node, std::string topic_name)
            : topic(std::move(topic_name)), thread(node)
        {
        }

        // Runs `show`; an exception is logged and kept for the status.
        void take(const std::function<void()>& show);

        const std::string  topic;
        mutable std::mutex mutex;   // guards the three below
        MessageAge         age;
        uint64_t           messages{0};
        std::string        failure;   // of the last message
        RosErrorSink       errors;
        CallbackThread     thread;   // last: it stops first
    };

    rclcpp::Node::SharedPtr             node_;
    rclcpp::SubscriptionBase::SharedPtr subscription_;
    std::unique_ptr<Feed>               feed_;
    DisplayQos                          qos_;
    std::vector<TopicQos>               offered_;   // by the publishers, at the last due()
    SubscribeRetry                      retry_;
    std::string                         problem_;
    bool                                wrong_type_{false};
};

}   // namespace spectra::adapters::ros2
