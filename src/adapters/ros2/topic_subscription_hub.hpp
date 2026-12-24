#pragma once

// TopicSubscriptionHub — one subscription per (topic, type), shared by everything that
// reads the topic: plots, expression variables, topic echo, rate statistics.
//
// Each message is received once and deserialized at most once, then handed to every
// consumer.  A consumer is a RAII handle: the subscription is created with the first
// handle of a topic and goes away with the last one.
//
//   TopicConsumer echo = hub.attach("/imu", "sensor_msgs/msg/Imu", {},
//                                   [](const HubMessage& m) { ... m.data ... });
//   echo.detach();   // or let it go out of scope
//
// Threads:
//   - The hub owns a callback group and an executor thread for its subscriptions, so a
//     burst of data does not delay services, parameters or graph events of the node, and
//     the other way round.
//   - Every consumer callback runs on the hub thread, one at a time.  Ring buffers filled
//     from a callback therefore have one producer.
//   - attach() and detach() may be called from any thread.  detach() returns once the
//     consumer's callback is not running and will not run again.  Called from inside that
//     callback it cannot wait, and returns false.
//   - Do not hold a lock that the callback takes while calling detach().
//
// Latched topics: the subscription asks for transient-local durability when every publisher
// offers it, and the hub keeps the last message.  A consumer that attaches to a topic that
// is already subscribed gets that message (HubMessage::replayed is set).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "callback_gate.hpp"
#include "generic_subscription_compat.hpp"
#include "ros_error.hpp"
#include "subscription_qos.hpp"

namespace spectra::adapters::ros2
{

// One message as a consumer sees it.  Valid only during the callback.
struct HubMessage
{
    // The deserialized message (a C++ message struct; read it with a FieldAccessor of the
    // type's schema).  Null when the consumer did not ask for it, or when the bytes could
    // not be deserialized.
    const void*                      data{nullptr};
    const rclcpp::SerializedMessage* serialized{nullptr};   // never null
    int64_t                          receive_ns{0};         // node-clock time of arrival
    // The last message of a latched topic, received before this consumer attached.
    bool replayed{false};

    size_t bytes() const { return serialized ? serialized->size() : 0; }
};

struct ConsumerOptions
{
    // False for a consumer that only needs the message size or its raw bytes.  A topic with
    // only such consumers is never deserialized.
    bool decode{true};
};

using HubMessageCallback = std::function<void(const HubMessage&)>;

class TopicSubscription;
struct TopicConsumerState;

// ---------------------------------------------------------------------------
// TopicConsumer — RAII handle of one consumer.  Move-only; may outlive the hub.
// ---------------------------------------------------------------------------

class TopicConsumer
{
   public:
    TopicConsumer() = default;
    ~TopicConsumer();

    TopicConsumer(TopicConsumer&& other) noexcept = default;
    TopicConsumer& operator=(TopicConsumer&& other) noexcept;
    TopicConsumer(const TopicConsumer&)            = delete;
    TopicConsumer& operator=(const TopicConsumer&) = delete;

    // False for a default-constructed, detached or failed handle.
    bool valid() const { return subscription_ != nullptr; }

    // Stop receiving and release the subscription.  See the header comment.
    bool detach();

    // The gate of the consumer's callback (null if !valid()).  It stays usable after
    // detach(), to wait for a callback that detached itself.
    std::shared_ptr<CallbackGate> gate() const;

   private:
    friend class TopicSubscription;
    friend class TopicSubscriptionHub;
    TopicConsumer(std::shared_ptr<TopicSubscription>  subscription,
                  std::shared_ptr<TopicConsumerState> state);

    std::shared_ptr<TopicSubscription>  subscription_;
    std::shared_ptr<TopicConsumerState> state_;
};

// ---------------------------------------------------------------------------
// ArrivalObserver — called on the hub thread for every message received.
// ---------------------------------------------------------------------------

struct TopicArrival
{
    const std::string&               topic;
    const std::string&               type;
    const rclcpp::SerializedMessage& message;
};

using ArrivalObserver = std::function<void(const TopicArrival&)>;

struct HubObserverSlot;

// ---------------------------------------------------------------------------
// TopicSubscription — one rclcpp subscription and its consumers.
//
// Made by the hub.  attach_private() makes one that is not shared and whose callbacks run
// on the executor that spins the node (a GenericSubscriber without a hub).
// ---------------------------------------------------------------------------

class TopicSubscription : public std::enable_shared_from_this<TopicSubscription>
{
   public:
    // An invalid handle if the type is unknown or the subscription cannot be made.
    static TopicConsumer attach_private(const rclcpp::Node::SharedPtr& node,
                                        const std::string&             topic,
                                        const std::string&             type,
                                        size_t                         queue_depth,
                                        const ConsumerOptions&         options,
                                        HubMessageCallback             callback);

    ~TopicSubscription();

    TopicSubscription(const TopicSubscription&)            = delete;
    TopicSubscription& operator=(const TopicSubscription&) = delete;

    const std::string& topic() const { return topic_; }
    const std::string& type() const { return type_; }

    // What the subscription currently asks for.
    TopicQos qos() const;

    size_t consumer_count() const;

    // Messages received, and messages deserialized, since the subscription was made.
    uint64_t received_count() const { return received_.load(std::memory_order_relaxed); }
    uint64_t decoded_count() const { return decoded_.load(std::memory_order_relaxed); }

    // Queue length (keep-last depth) of a subscription.  Large types get a short queue: a
    // long one would hold gigabytes if the thread falls behind.
    static constexpr size_t QUEUE_DEPTH       = 10000;
    static constexpr size_t LARGE_QUEUE_DEPTH = 8;
    static size_t           queue_depth_for(const std::string& type);

   private:
    friend class TopicConsumer;
    friend class TopicSubscriptionHub;

    struct Decoder;
    using ConsumerList = std::vector<std::shared_ptr<TopicConsumerState>>;

    TopicSubscription(rclcpp::Node::SharedPtr          node,
                      rclcpp::CallbackGroup::SharedPtr group,
                      std::string                      topic,
                      std::string                      type,
                      size_t                           queue_depth,
                      std::shared_ptr<HubObserverSlot> observer);

    // Add a consumer.  Null if it needs the decoder and the type cannot be decoded.
    // `needs_replay` is set when deliver_replays() has to run on the delivering thread.
    std::shared_ptr<TopicConsumerState> add_consumer(const ConsumerOptions& options,
                                                     HubMessageCallback     callback,
                                                     bool&                  needs_replay);
    void                                remove_consumer(const TopicConsumerState* state);

    // Create the rclcpp subscription.  Consumers are added first, so none misses a message.
    bool open();

    // Make the subscription again if its QoS no longer suits the publishers.
    bool update_qos();

    // Give the kept message to the consumers that attached after it (delivering thread).
    void deliver_replays();

    rclcpp::GenericSubscription::SharedPtr make_subscription(const TopicQos& want);
    std::vector<TopicQos>                  offered_qos() const;

    // `middleware_ns`: when the middleware took the message in, 0 when it does not say.
    void        on_message(sub_compat::SerializedMessageCallbackArg message, int64_t middleware_ns);
    int64_t     arrival_ns(int64_t middleware_ns) const;   // on the node clock
    const void* decode(const rclcpp::SerializedMessage& message);
    void        dispatch(const ConsumerList&              consumers,
                         const rclcpp::SerializedMessage& message,
                         const void*                      data,
                         int64_t                          receive_ns,
                         bool                             replayed);
    static bool wants_decode(const ConsumerList& consumers);

    const rclcpp::Node::SharedPtr          node_;
    const rclcpp::CallbackGroup::SharedPtr group_;   // null = the node's default group
    const std::string                      topic_;
    const std::string                      type_;
    const size_t                           queue_depth_;
    const std::shared_ptr<HubObserverSlot> observer_;   // may be null

    // Guards subscription_ and qos_.
    mutable std::mutex                     subscription_mutex_;
    rclcpp::GenericSubscription::SharedPtr subscription_;
    TopicQos                               qos_;

    // Guards the members below.  Never held while a callback runs.
    mutable std::mutex                    consumers_mutex_;
    std::shared_ptr<const ConsumerList>   consumers_;   // immutable snapshot
    bool                                  latched_{false};
    sub_compat::SerializedMessageConstPtr kept_;   // last message of a latched topic

    // Made with the first consumer that decodes, then never replaced.  The pointer is
    // guarded by consumers_mutex_; the decoder itself is used by the delivering thread only.
    std::unique_ptr<Decoder> decoder_;

    // Delivering thread only: the result of decoding kept_, while the buffer still holds it.
    const void* kept_data_{nullptr};

    std::atomic<uint64_t> received_{0};
    std::atomic<uint64_t> decoded_{0};
};

// ---------------------------------------------------------------------------
// TopicSubscriptionHub
// ---------------------------------------------------------------------------

class TopicSubscriptionHub
{
   public:
    explicit TopicSubscriptionHub(rclcpp::Node::SharedPtr node);
    ~TopicSubscriptionHub();

    TopicSubscriptionHub(const TopicSubscriptionHub&)            = delete;
    TopicSubscriptionHub& operator=(const TopicSubscriptionHub&) = delete;

    // Run the hub thread.  Consumers may attach before that; they get no message until it
    // runs.  Both are idempotent, and start() works again after stop().
    void start();
    void stop();

    // Receive every message of `topic`.  Shares the subscription if there is one.  Returns
    // an invalid handle if the type is unknown or the subscription cannot be made.
    TopicConsumer attach(const std::string&     topic,
                         const std::string&     type,
                         const ConsumerOptions& options,
                         HubMessageCallback     callback);

    // True while something consumes the topic.
    bool has_subscription(const std::string& topic) const;

    // Number of subscriptions the hub holds.
    size_t subscription_count() const;

    // The current subscription of a topic (null if none), for diagnostics and tests.  The
    // pointer keeps the subscription alive: do not store it.
    std::shared_ptr<const TopicSubscription> subscription(const std::string& topic) const;

    // One observer for all topics, called on the hub thread for every message received (not
    // for replayed ones), before the consumers.  Pass null to remove it: no call is running
    // after that returns.  Not to be called from the observer.
    void set_arrival_observer(ArrivalObserver observer);

    // Exceptions thrown by consumers, by the arrival observer or on the hub
    // thread are logged and passed here (on the hub thread).  A consumer that
    // throws keeps its subscription.
    void set_error_handler(RosErrorFn fn);

    // Compare each subscription with the QoS its publishers offer now, and make it again if
    // it does not match (a publisher appeared later, or restarted with another QoS).  It
    // queries the ROS graph: call it from the thread that does discovery.
    void update_qos();

   private:
    using Key = std::pair<std::string, std::string>;   // (topic, type)

    void thread_func();
    void deliver_replays();

    std::vector<std::shared_ptr<TopicSubscription>> live_subscriptions() const;

    rclcpp::Node::SharedPtr                                    node_;
    rclcpp::CallbackGroup::SharedPtr                           group_;
    std::unique_ptr<rclcpp::executors::SingleThreadedExecutor> executor_;
    std::shared_ptr<HubObserverSlot>                           observer_;

    std::thread       thread_;
    std::atomic<bool> stop_requested_{false};

    // The handles own the subscriptions; an expired entry is dropped by the next attach().
    mutable std::mutex                              mutex_;
    std::map<Key, std::weak_ptr<TopicSubscription>> subscriptions_;

    std::mutex                                    replay_mutex_;
    std::vector<std::weak_ptr<TopicSubscription>> replay_queue_;
};

}   // namespace spectra::adapters::ros2
