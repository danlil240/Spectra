#include "topic_subscription_hub.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <thread>

#include <rclcpp/generic_subscription.hpp>
#include <rclcpp/serialization.hpp>
#include <rosidl_runtime_cpp/message_initialization.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

#include "large_message_types.hpp"

namespace spectra::adapters::ros2
{

// ===========================================================================
// Internal state
// ===========================================================================

struct TopicConsumerState
{
    HubMessageCallback callback;
    bool               decode{true};
    // Set at attach time when there is a kept message to give.  Cleared by whichever comes
    // first, the replay or a newer message.
    std::atomic<bool>             replay_pending{false};
    std::shared_ptr<CallbackGate> gate{std::make_shared<CallbackGate>()};
};

// The observer, and the gate that makes removing it safe.
struct HubObserverSlot
{
    struct Entry
    {
        ArrivalObserver callback;
        CallbackGate    gate;
    };
    std::mutex             mutex;
    std::shared_ptr<Entry> entry;
    RosErrorSink           errors;   // exceptions of consumers and of the hub thread

    std::shared_ptr<Entry> get()
    {
        std::lock_guard<std::mutex> lk(mutex);
        return entry;
    }
};

// Type support, serializer and the reused message buffer of one message type.
struct TopicSubscription::Decoder
{
    using MessageMembers = rosidl_typesupport_introspection_cpp::MessageMembers;

    std::shared_ptr<rcpputils::SharedLibrary>  intro_lib;
    std::shared_ptr<rcpputils::SharedLibrary>  cpp_lib;
    const MessageMembers*                      members{nullptr};
    std::unique_ptr<rclcpp::SerializationBase> serializer;
    std::vector<uint8_t>                       buffer;

    // Null if the libraries of the type are missing.
    static std::unique_ptr<Decoder> create(const std::string& type)
    {
        constexpr const char* kIntro = "rosidl_typesupport_introspection_cpp";
        constexpr const char* kCpp   = "rosidl_typesupport_cpp";
        try
        {
            auto d            = std::make_unique<Decoder>();
            d->intro_lib      = rclcpp::get_typesupport_library(type, kIntro);
            d->cpp_lib        = rclcpp::get_typesupport_library(type, kCpp);
            const auto* intro = sub_compat::message_typesupport_handle(type, kIntro, *d->intro_lib);
            const auto* cpp   = sub_compat::message_typesupport_handle(type, kCpp, *d->cpp_lib);
            if (!intro || !cpp)
                return nullptr;
            const auto* members = static_cast<const MessageMembers*>(intro->data);
            if (!members || members->size_of_ == 0 || !members->init_function
                || !members->fini_function)
                return nullptr;
            d->serializer = std::make_unique<rclcpp::SerializationBase>(cpp);
            d->buffer.assign(members->size_of_, 0);
            members->init_function(d->buffer.data(),
                                   rosidl_runtime_cpp::MessageInitialization::ZERO);
            d->members = members;   // from here on the buffer holds a message to destroy
            return d;
        }
        catch (const std::exception&)
        {
            return nullptr;
        }
    }

    Decoder()                          = default;
    Decoder(const Decoder&)            = delete;
    Decoder& operator=(const Decoder&) = delete;
    ~Decoder()
    {
        if (members)
            members->fini_function(buffer.data());
    }

    // The deserialized message, or null if the bytes are not valid.
    const void* decode(const rclcpp::SerializedMessage& message)
    {
        // Start from a default-constructed message each time.
        members->fini_function(buffer.data());
        members->init_function(buffer.data(), rosidl_runtime_cpp::MessageInitialization::ZERO);
        try
        {
            serializer->deserialize_message(&message, buffer.data());
        }
        catch (const std::exception&)
        {
            return nullptr;
        }
        return buffer.data();
    }
};

// ===========================================================================
// TopicConsumer
// ===========================================================================

TopicConsumer::TopicConsumer(std::shared_ptr<TopicSubscription>  subscription,
                             std::shared_ptr<TopicConsumerState> state)
    : subscription_(std::move(subscription)), state_(std::move(state))
{
}

TopicConsumer::~TopicConsumer()
{
    detach();
}

TopicConsumer& TopicConsumer::operator=(TopicConsumer&& other) noexcept
{
    if (this != &other)
    {
        detach();
        subscription_ = std::move(other.subscription_);
        state_        = std::move(other.state_);
    }
    return *this;
}

bool TopicConsumer::detach()
{
    // Emptied first: the callback being waited for may look at this handle.
    const std::shared_ptr<TopicSubscription>  subscription = std::move(subscription_);
    const std::shared_ptr<TopicConsumerState> state        = std::move(state_);
    if (!subscription)
        return true;

    subscription->remove_consumer(state.get());
    state->gate->close();
    return state->gate->wait_for_current();
    // If this was the last consumer, the subscription goes away here.
}

std::shared_ptr<CallbackGate> TopicConsumer::gate() const
{
    return state_ ? state_->gate : nullptr;
}

// ===========================================================================
// TopicSubscription
// ===========================================================================

TopicSubscription::TopicSubscription(rclcpp::Node::SharedPtr          node,
                                     rclcpp::CallbackGroup::SharedPtr group,
                                     std::string                      topic,
                                     std::string                      type,
                                     size_t                           queue_depth,
                                     std::shared_ptr<HubObserverSlot> observer)
    : node_(std::move(node)), group_(std::move(group)), topic_(std::move(topic)),
      type_(std::move(type)), queue_depth_(std::max<size_t>(queue_depth, 1)),
      observer_(std::move(observer)), consumers_(std::make_shared<const ConsumerList>())
{
}

TopicSubscription::~TopicSubscription() = default;

size_t TopicSubscription::queue_depth_for(const std::string& type)
{
    return is_large_message_type(type) ? LARGE_QUEUE_DEPTH : QUEUE_DEPTH;
}

TopicConsumer TopicSubscription::attach_private(const rclcpp::Node::SharedPtr& node,
                                                const std::string&             topic,
                                                const std::string&             type,
                                                size_t                         queue_depth,
                                                const ConsumerOptions&         options,
                                                HubMessageCallback             callback)
{
    if (!node)
        return {};
    std::shared_ptr<TopicSubscription> subscription(
        new TopicSubscription(node, nullptr, topic, type, queue_depth, nullptr));
    bool needs_replay = false;
    auto state        = subscription->add_consumer(options, std::move(callback), needs_replay);
    if (!state || !subscription->open())
        return {};
    return TopicConsumer(std::move(subscription), std::move(state));
}

TopicQos TopicSubscription::qos() const
{
    std::lock_guard<std::mutex> lk(subscription_mutex_);
    return qos_;
}

size_t TopicSubscription::consumer_count() const
{
    std::lock_guard<std::mutex> lk(consumers_mutex_);
    return consumers_->size();
}

std::shared_ptr<TopicConsumerState> TopicSubscription::add_consumer(const ConsumerOptions& options,
                                                                    HubMessageCallback     callback,
                                                                    bool& needs_replay)
{
    auto state      = std::make_shared<TopicConsumerState>();
    state->callback = std::move(callback);
    state->decode   = options.decode;

    std::lock_guard<std::mutex> lk(consumers_mutex_);
    if (options.decode && !decoder_)
    {
        decoder_ = Decoder::create(type_);
        if (!decoder_)
            return nullptr;
    }
    // on_message() keeps the message and takes its snapshot of the consumers under this same
    // lock: a message is either kept already, and replayed, or it is delivered live.
    needs_replay = kept_ != nullptr;
    state->replay_pending.store(needs_replay, std::memory_order_relaxed);

    auto next = std::make_shared<ConsumerList>(*consumers_);
    next->push_back(state);
    consumers_ = std::move(next);
    return state;
}

void TopicSubscription::remove_consumer(const TopicConsumerState* state)
{
    std::lock_guard<std::mutex> lk(consumers_mutex_);
    auto                        next = std::make_shared<ConsumerList>(*consumers_);
    std::erase_if(*next, [state](const auto& c) { return c.get() == state; });
    consumers_ = std::move(next);
}

std::vector<TopicQos> TopicSubscription::offered_qos() const
{
    std::vector<TopicQos> offered;
    try
    {
        for (const auto& info : node_->get_publishers_info_by_topic(topic_))
        {
            if (info.topic_type() != type_)
                continue;
            const rclcpp::QoS& qos = info.qos_profile();
            offered.push_back({qos.reliability() == rclcpp::ReliabilityPolicy::Reliable,
                               qos.durability() == rclcpp::DurabilityPolicy::TransientLocal});
        }
    }
    catch (const std::exception&)
    {
        offered.clear();
    }
    return offered;
}

rclcpp::GenericSubscription::SharedPtr TopicSubscription::make_subscription(const TopicQos& want)
{
    rclcpp::QoS qos{rclcpp::KeepLast(queue_depth_)};
    if (want.reliable)
        qos.reliable();
    else
        qos.best_effort();
    if (want.transient_local)
        qos.transient_local();
    else
        qos.durability_volatile();

    rclcpp::SubscriptionOptions options;
    options.callback_group = group_;

    // A callback dispatched after the last consumer left finds the subscription gone.
    const std::weak_ptr<TopicSubscription> weak = weak_from_this();
    try
    {
        return node_->create_generic_subscription(
            topic_,
            type_,
            qos,
#if RCLCPP_VERSION_MAJOR >= 28
            [weak](sub_compat::SerializedMessageCallbackArg message,
                   const rclcpp::MessageInfo&               info)
            {
                if (const auto self = weak.lock())
                    self->on_message(message, info.get_rmw_message_info().received_timestamp);
            },
#else
            // Humble passes no message info.
            [weak](sub_compat::SerializedMessageCallbackArg message)
            {
                if (const auto self = weak.lock())
                    self->on_message(message, 0);
            },
#endif
            options);
    }
    catch (const std::exception&)
    {
        return nullptr;
    }
}

bool TopicSubscription::open()
{
    const TopicQos want = choose_subscription_qos(offered_qos());
    {
        std::lock_guard<std::mutex> lk(consumers_mutex_);
        latched_ = want.transient_local;
    }
    std::lock_guard<std::mutex> lk(subscription_mutex_);
    qos_          = want;
    subscription_ = make_subscription(want);
    return subscription_ != nullptr;
}

bool TopicSubscription::update_qos()
{
    const std::vector<TopicQos>            offered = offered_qos();
    rclcpp::GenericSubscription::SharedPtr old;   // destroyed after the lock is released
    std::lock_guard<std::mutex>            lk(subscription_mutex_);
    if (!subscription_qos_outdated(qos_, offered))
        return false;

    const TopicQos want  = choose_subscription_qos(offered);
    auto           fresh = make_subscription(want);
    if (!fresh)
        return false;
    old           = std::move(subscription_);
    subscription_ = std::move(fresh);
    qos_          = want;

    std::lock_guard<std::mutex> lk_c(consumers_mutex_);
    latched_ = want.transient_local;
    if (!latched_)
        kept_.reset();
    return true;
}

const void* TopicSubscription::decode(const rclcpp::SerializedMessage& message)
{
    Decoder* decoder = nullptr;
    {
        std::lock_guard<std::mutex> lk(consumers_mutex_);
        decoder = decoder_.get();
    }
    if (!decoder)
        return nullptr;
    decoded_.fetch_add(1, std::memory_order_relaxed);
    return decoder->decode(message);
}

bool TopicSubscription::wants_decode(const ConsumerList& consumers)
{
    return std::any_of(consumers.begin(), consumers.end(), [](const auto& c) { return c->decode; });
}

int64_t TopicSubscription::arrival_ns(int64_t middleware_ns) const
{
    const rclcpp::Clock::SharedPtr clock = node_->get_clock();
    const int64_t                  now   = clock->now().nanoseconds();
    // The middleware reads the system clock, which is the node clock unless time is simulated.
    // One thread serves every topic: a message may have waited for others to be decoded.
    constexpr int64_t kLongestWaitNs = 60'000'000'000;
    const bool        usable         = middleware_ns > 0 && middleware_ns <= now
                        && now - middleware_ns < kLongestWaitNs && !clock->ros_time_is_active();
    return usable ? middleware_ns : now;
}

void TopicSubscription::on_message(sub_compat::SerializedMessageCallbackArg message,
                                   int64_t                                  middleware_ns)
{
    if (!message)
        return;
    const int64_t receive_ns = arrival_ns(middleware_ns);
    received_.fetch_add(1, std::memory_order_relaxed);

    if (observer_)
    {
        if (const auto entry = observer_->get())
            call_through_gate(entry->gate,
                              [&]
                              {
                                  observer_->errors.guard(
                                      topic_,
                                      [&]
                                      { entry->callback(TopicArrival{topic_, type_, *message}); });
                              });
    }

    std::shared_ptr<const ConsumerList> consumers;
    bool                                kept = false;
    {
        std::lock_guard<std::mutex> lk(consumers_mutex_);
        consumers = consumers_;
        if (latched_)
        {
            kept_ = message;
            kept  = true;
        }
    }

    kept_data_       = nullptr;   // the buffer is about to change, or kept_ just did
    const void* data = wants_decode(*consumers) ? decode(*message) : nullptr;
    if (kept)
        kept_data_ = data;
    dispatch(*consumers, *message, data, receive_ns, /*replayed=*/false);
}

void TopicSubscription::deliver_replays()
{
    ConsumerList                          late;
    sub_compat::SerializedMessageConstPtr message;
    {
        std::lock_guard<std::mutex> lk(consumers_mutex_);
        message = kept_;
        for (const auto& c : *consumers_)
        {
            if (c->replay_pending.load(std::memory_order_relaxed))
                late.push_back(c);
        }
    }
    if (!message || late.empty())
        return;

    if (!kept_data_ && wants_decode(late))
        kept_data_ = decode(*message);
    dispatch(late,
             *message,
             kept_data_,
             node_->get_clock()->now().nanoseconds(),
             /*replayed=*/true);
}

void TopicSubscription::dispatch(const ConsumerList&              consumers,
                                 const rclcpp::SerializedMessage& message,
                                 const void*                      data,
                                 int64_t                          receive_ns,
                                 bool                             replayed)
{
    HubMessage m;
    m.serialized = &message;
    m.receive_ns = receive_ns;
    m.replayed   = replayed;
    for (const auto& c : consumers)
    {
        // A newer message makes a pending replay pointless.
        c->replay_pending.store(false, std::memory_order_relaxed);
        if (!c->callback)
            continue;
        m.data = c->decode ? data : nullptr;
        // A consumer that throws keeps its subscription; the others still get
        // the message.
        call_through_gate(*c->gate,
                          [&]
                          {
                              if (observer_)
                                  observer_->errors.guard(topic_, [&] { c->callback(m); });
                              else
                                  RosErrorSink{}.guard(topic_, [&] { c->callback(m); });
                          });
    }
}

// ===========================================================================
// TopicSubscriptionHub
// ===========================================================================

TopicSubscriptionHub::TopicSubscriptionHub(rclcpp::Node::SharedPtr node)
    : node_(std::move(node)), observer_(std::make_shared<HubObserverSlot>())
{
    // false: not added to the executor that spins the node.  The hub thread runs this group.
    group_    = node_->create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive, false);
    executor_ = std::make_unique<rclcpp::executors::SingleThreadedExecutor>();
    executor_->add_callback_group(group_, node_->get_node_base_interface());
}

TopicSubscriptionHub::~TopicSubscriptionHub()
{
    stop();
}

void TopicSubscriptionHub::set_error_handler(RosErrorFn fn)
{
    observer_->errors.set(std::move(fn));
}

void TopicSubscriptionHub::start()
{
    if (thread_.joinable())
        return;
    stop_requested_.store(false, std::memory_order_release);
    thread_ = std::thread(&TopicSubscriptionHub::thread_func, this);
}

void TopicSubscriptionHub::stop()
{
    if (!thread_.joinable())
        return;
    // The flag is what stops the thread.  cancel() ends the wait in progress, or the next one.
    stop_requested_.store(true, std::memory_order_release);
    executor_->cancel();
    thread_.join();
}

void TopicSubscriptionHub::thread_func()
{
    while (rclcpp::ok() && !stop_requested_.load(std::memory_order_acquire))
    {
        const bool ok =
            observer_->errors.guard("ROS topic thread",
                                    [&]
                                    {
                                        // attach() and stop() end the wait.
                                        executor_->spin_once(std::chrono::milliseconds(500));
                                        deliver_replays();
                                    });
        if (!ok)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void TopicSubscriptionHub::deliver_replays()
{
    std::vector<std::weak_ptr<TopicSubscription>> queue;
    {
        std::lock_guard<std::mutex> lk(replay_mutex_);
        queue.swap(replay_queue_);
    }
    for (const auto& weak : queue)
    {
        if (const auto subscription = weak.lock())
            subscription->deliver_replays();
    }
}

TopicConsumer TopicSubscriptionHub::attach(const std::string&     topic,
                                           const std::string&     type,
                                           const ConsumerOptions& options,
                                           HubMessageCallback     callback)
{
    if (topic.empty() || type.empty())
        return {};

    std::shared_ptr<TopicSubscription>  subscription;
    std::shared_ptr<TopicConsumerState> state;
    bool                                needs_replay = false;
    {
        // Held while the subscription is made, so two threads never make two of them.
        std::lock_guard<std::mutex> lk(mutex_);
        std::erase_if(subscriptions_, [](const auto& item) { return item.second.expired(); });

        const Key  key{topic, type};
        const auto it = subscriptions_.find(key);
        if (it != subscriptions_.end())
            subscription = it->second.lock();

        const bool is_new = subscription == nullptr;
        if (is_new)
        {
            subscription.reset(new TopicSubscription(node_,
                                                     group_,
                                                     topic,
                                                     type,
                                                     TopicSubscription::queue_depth_for(type),
                                                     observer_));
        }
        state = subscription->add_consumer(options, std::move(callback), needs_replay);
        if (!state || (is_new && !subscription->open()))
            return {};
        if (is_new)
            subscriptions_[key] = subscription;
    }

    if (needs_replay)
    {
        std::lock_guard<std::mutex> lk(replay_mutex_);
        replay_queue_.push_back(subscription);
        executor_->cancel();   // wakes the hub thread
    }
    return TopicConsumer(std::move(subscription), std::move(state));
}

std::vector<std::shared_ptr<TopicSubscription>> TopicSubscriptionHub::live_subscriptions() const
{
    std::vector<std::shared_ptr<TopicSubscription>> out;
    std::lock_guard<std::mutex>                     lk(mutex_);
    out.reserve(subscriptions_.size());
    for (const auto& [key, weak] : subscriptions_)
    {
        if (auto subscription = weak.lock())
            out.push_back(std::move(subscription));
    }
    return out;
}

bool TopicSubscriptionHub::has_subscription(const std::string& topic) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto it = subscriptions_.lower_bound(Key{topic, {}});
         it != subscriptions_.end() && it->first.first == topic;
         ++it)
    {
        if (!it->second.expired())
            return true;
    }
    return false;
}

size_t TopicSubscriptionHub::subscription_count() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return static_cast<size_t>(std::count_if(subscriptions_.begin(),
                                             subscriptions_.end(),
                                             [](const auto& s) { return !s.second.expired(); }));
}

std::shared_ptr<const TopicSubscription> TopicSubscriptionHub::subscription(
    const std::string& topic) const
{
    for (auto& subscription : live_subscriptions())
    {
        if (subscription->topic() == topic)
            return subscription;
    }
    return nullptr;
}

void TopicSubscriptionHub::set_arrival_observer(ArrivalObserver observer)
{
    std::shared_ptr<HubObserverSlot::Entry> entry;
    if (observer)
    {
        entry           = std::make_shared<HubObserverSlot::Entry>();
        entry->callback = std::move(observer);
    }
    {
        std::lock_guard<std::mutex> lk(observer_->mutex);
        std::swap(observer_->entry, entry);
    }
    if (entry)   // the previous observer
    {
        entry->gate.close();
        entry->gate.wait_for_current();
    }
}

void TopicSubscriptionHub::update_qos()
{
    for (const auto& subscription : live_subscriptions())
        subscription->update_qos();
}

}   // namespace spectra::adapters::ros2
