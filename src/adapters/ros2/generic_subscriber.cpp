// generic_subscriber.cpp — subscribe any ROS2 topic; extract numeric fields
// into SPSC lock-free ring buffers.
//
// The ROS2 executor thread is the sole producer for all ring buffers.
// The render / polling thread is the sole consumer.  No mutex is held while a
// message is processed; atomic head/tail indices guarantee correct ordering.

#include "generic_subscriber.hpp"
#include "typesupport_compat.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>

#include <rclcpp/serialized_message.hpp>
#include <rclcpp/serialization.hpp>
#include <rmw/types.h>
#include <rosidl_runtime_cpp/message_type_support_decl.hpp>

// CDR deserialization into a raw byte buffer uses the generic type support.
#include <rclcpp/generic_subscription.hpp>

#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>
#include <rosidl_runtime_cpp/message_initialization.hpp>

namespace spectra::adapters::ros2
{

// ===========================================================================
// RingBuffer
// ===========================================================================

// Round up to next power-of-two; minimum 16.
static size_t ring_next_pow2(size_t n)
{
    if (n < 16)
        return 16;
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    n |= n >> 32;
    return n + 1;
}

RingBuffer::RingBuffer(size_t capacity)
    : capacity_(ring_next_pow2(capacity)), mask_(capacity_ - 1), data_(capacity_)
{
}

void RingBuffer::push(const FieldSample& s)
{
    const size_t h = head_.load(std::memory_order_relaxed);
    const size_t t = tail_.load(std::memory_order_acquire);

    if (h - t >= capacity_)
    {
        // Buffer full — advance tail to drop oldest sample.
        tail_.store(t + 1, std::memory_order_release);
    }

    data_[h & mask_] = s;
    head_.store(h + 1, std::memory_order_release);
}

bool RingBuffer::pop(FieldSample& out)
{
    const size_t t = tail_.load(std::memory_order_relaxed);
    const size_t h = head_.load(std::memory_order_acquire);

    if (t == h)
        return false;

    out = data_[t & mask_];
    tail_.store(t + 1, std::memory_order_release);
    return true;
}

size_t RingBuffer::peek(FieldSample* out, size_t max_count) const
{
    const size_t t     = tail_.load(std::memory_order_acquire);
    const size_t h     = head_.load(std::memory_order_acquire);
    const size_t avail = h - t;
    const size_t count = (avail < max_count) ? avail : max_count;
    for (size_t i = 0; i < count; ++i)
        out[i] = data_[(t + i) & mask_];
    return count;
}

size_t RingBuffer::size() const
{
    const size_t t = tail_.load(std::memory_order_acquire);
    const size_t h = head_.load(std::memory_order_acquire);
    return (h >= t) ? (h - t) : 0;
}

void RingBuffer::clear()
{
    const size_t h = head_.load(std::memory_order_acquire);
    tail_.store(h, std::memory_order_release);
}

// ===========================================================================
// GenericSubscriber
// ===========================================================================

GenericSubscriber::GenericSubscriber(rclcpp::Node::SharedPtr node,
                                     std::string             topic,
                                     std::string             type_name,
                                     MessageIntrospector&    intr,
                                     size_t                  buffer_depth)
    : node_(std::move(node)), topic_(std::move(topic)), type_name_(std::move(type_name)),
      intr_(intr), buffer_depth_(ring_next_pow2(buffer_depth))
{
}

GenericSubscriber::~GenericSubscriber()
{
    stop();
}

// ===========================================================================
// CallbackGate
// ===========================================================================

bool GenericSubscriber::CallbackGate::enter()
{
    std::lock_guard<std::mutex> lk(mutex);
    if (!open)
        return false;
    ++started;
    thread = std::this_thread::get_id();
    return true;
}

void GenericSubscriber::CallbackGate::leave()
{
    {
        std::lock_guard<std::mutex> lk(mutex);
        ++finished;
    }
    cv.notify_all();
}

bool GenericSubscriber::CallbackGate::inside_callback()
{
    std::lock_guard<std::mutex> lk(mutex);
    return started != finished && thread == std::this_thread::get_id();
}

bool GenericSubscriber::CallbackGate::wait_for_current()
{
    std::unique_lock<std::mutex> lk(mutex);
    if (started != finished && thread == std::this_thread::get_id())
        return false;
    // Wait on a snapshot so a steady message stream cannot starve the caller.
    const uint64_t target = started;
    cv.wait(lk, [this, target] { return finished >= target; });
    return true;
}

// ---------------------------------------------------------------------------
// Field management
// ---------------------------------------------------------------------------

int GenericSubscriber::add_field(const std::string& field_path, const FieldAccessor& accessor)
{
    if (!accessor.valid())
        return -1;

    std::lock_guard<std::mutex> lk(set_mutex_);
    const int                   id   = next_id_++;
    auto                        next = std::make_shared<ExtractorSet>(*extractors_);
    next->items.push_back(
        std::make_shared<FieldExtractor>(id,
                                         field_path,
                                         accessor,
                                         std::make_shared<RingBuffer>(buffer_depth_)));
    extractors_ = std::move(next);
    return id;
}

int GenericSubscriber::add_field(const std::string& field_path)
{
    // Lazily introspect schema if not yet done.
    if (!schema_)
        schema_ = intr_.introspect(type_name_);

    if (!schema_)
        return -1;

    FieldAccessor acc = intr_.make_accessor(*schema_, field_path);
    if (!acc.valid())
        return -1;

    return add_field(field_path, acc);
}

void GenericSubscriber::remove_field(int extractor_id)
{
    {
        std::lock_guard<std::mutex> lk(set_mutex_);
        auto                        next = std::make_shared<ExtractorSet>(*extractors_);
        const auto                  it =
            std::find_if(next->items.begin(),
                         next->items.end(),
                         [extractor_id](const auto& e) { return e->id == extractor_id; });
        if (it == next->items.end())
            return;
        next->items.erase(it);
        extractors_ = std::move(next);
    }

    if (const auto gate = current_gate())
        gate->wait_for_current();
}

void GenericSubscriber::set_field_callback(int extractor_id, FieldExtractor::DirectWriteCallback cb)
{
    {
        std::lock_guard<std::mutex> lk(set_mutex_);
        auto                        next = std::make_shared<ExtractorSet>(*extractors_);
        const auto                  it =
            std::find_if(next->items.begin(),
                         next->items.end(),
                         [extractor_id](const auto& e) { return e->id == extractor_id; });
        if (it == next->items.end())
            return;
        auto replacement             = std::make_shared<FieldExtractor>((*it)->id,
                                                            (*it)->field_path,
                                                            (*it)->accessor,
                                                            (*it)->ring);
        replacement->time            = (*it)->time;
        replacement->direct_write_cb = std::move(cb);
        *it                          = std::move(replacement);
        extractors_                  = std::move(next);
    }

    if (const auto gate = current_gate())
        gate->wait_for_current();
}

void GenericSubscriber::set_field_time_source(int extractor_id, TimeSource source)
{
    const auto ex = find_extractor(extractor_id);
    if (!ex)
        return;
    ex->time->source.store(static_cast<uint8_t>(source), std::memory_order_relaxed);
}

TimeSource GenericSubscriber::field_time_source(int extractor_id) const
{
    const auto ex = find_extractor(extractor_id);
    if (!ex)
        return TimeSource::Receive;
    return static_cast<TimeSource>(ex->time->source.load(std::memory_order_relaxed));
}

double GenericSubscriber::stamp_skew_s(int extractor_id) const
{
    const auto ex = find_extractor(extractor_id);
    if (!ex)
        return 0.0;
    const int64_t stamp = ex->time->last_stamp_ns.load(std::memory_order_relaxed);
    if (stamp == 0)
        return 0.0;
    const int64_t receive = ex->time->last_receive_ns.load(std::memory_order_relaxed);
    return static_cast<double>(receive - stamp) * 1e-9;
}

std::shared_ptr<GenericSubscriber::CallbackGate> GenericSubscriber::current_gate() const
{
    std::lock_guard<std::mutex> lk(lifecycle_mutex_);
    return gate_;
}

std::shared_ptr<const ExtractorSet> GenericSubscriber::extractor_set() const
{
    std::lock_guard<std::mutex> lk(set_mutex_);
    return extractors_;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool GenericSubscriber::start()
{
    if (running_.load(std::memory_order_acquire))
        return true;

    // A callback of a previous subscription may still be running if stop() was
    // called from inside it.  Restarting from that callback is not possible.
    if (const auto old_gate = current_gate())
    {
        if (!old_gate->wait_for_current())
            return false;
    }

    std::lock_guard<std::mutex> lk(lifecycle_mutex_);
    if (running_.load(std::memory_order_acquire))
        return true;

    // Introspect schema (needed for field extraction during message delivery).
    // Without one, zero-extractor subscriptions still work for statistics.
    if (!schema_)
        schema_ = intr_.introspect(type_name_);

    // Resolve type supports, serializer, stamp accessors and the message
    // buffer once; on_message() reuses them.
    release_message_resources();
    if (!resolve_message_resources())
        return false;

    running_.store(true, std::memory_order_release);
    auto gate = std::make_shared<CallbackGate>();
    gate_     = gate;

    // Create the generic subscription.
    // Use an explicit keep-last depth tied to the ring buffer so short
    // publisher bursts are queued for the executor instead of being dropped
    // by the middleware before we can deserialize them.
    auto qos      = rclcpp::QoS(rclcpp::KeepLast(buffer_depth_)).best_effort();
    subscription_ = node_->create_generic_subscription(
        topic_,
        type_name_,
        qos,
        [this, gate](sub_compat::SerializedMessageCallbackArg msg)
        {
            if (!gate->enter())
                return;
            struct Leave
            {
                CallbackGate& g;
                ~Leave() { g.leave(); }
            } leave{*gate};
            on_message(msg);
        });

    if (!subscription_)
    {
        running_.store(false, std::memory_order_release);
        release_message_resources();
        return false;
    }

    return true;
}

void GenericSubscriber::stop()
{
    rclcpp::GenericSubscription::SharedPtr subscription;
    std::shared_ptr<CallbackGate>          gate;
    {
        std::lock_guard<std::mutex> lk(lifecycle_mutex_);
        running_.store(false, std::memory_order_release);
        subscription = std::move(subscription_);
        gate         = gate_;
    }
    subscription.reset();

    if (!gate)
        return;

    {
        std::lock_guard<std::mutex> lk(gate->mutex);
        gate->open = false;
    }

    // Inside our own callback the message buffer is still in use; it is released
    // by the next stop(), start() or the destructor.
    if (!gate->wait_for_current())
        return;

    std::lock_guard<std::mutex> lk(lifecycle_mutex_);
    if (!running_.load(std::memory_order_acquire) && gate_ == gate)
        release_message_resources();
}

bool GenericSubscriber::resolve_message_resources()
{
    using namespace rosidl_typesupport_introspection_cpp;
    try
    {
        intro_lib_ =
            rclcpp::get_typesupport_library(type_name_, "rosidl_typesupport_introspection_cpp");
        intro_ts_ = detail::get_message_ts_handle(type_name_,
                                                  "rosidl_typesupport_introspection_cpp",
                                                  *intro_lib_);
        cpp_lib_  = rclcpp::get_typesupport_library(type_name_, "rosidl_typesupport_cpp");
        cpp_ts_   = detail::get_message_ts_handle(type_name_, "rosidl_typesupport_cpp", *cpp_lib_);
    }
    catch (const std::exception&)
    {
        release_message_resources();
        return false;
    }

    if (!intro_ts_ || !cpp_ts_)
    {
        release_message_resources();
        return false;
    }

    members_ = static_cast<const MessageMembers*>(intro_ts_->data);
    if (!members_ || members_->size_of_ == 0)
    {
        release_message_resources();
        return false;
    }

    try
    {
        serializer_ = std::make_unique<rclcpp::SerializationBase>(cpp_ts_);
    }
    catch (const std::exception&)
    {
        release_message_resources();
        return false;
    }

    if (schema_)
    {
        stamp_sec_acc_  = intr_.make_accessor(*schema_, "header.stamp.sec");
        stamp_nsec_acc_ = intr_.make_accessor(*schema_, "header.stamp.nanosec");
    }

    msg_buf_.assign(members_->size_of_, 0);
    if (members_->init_function)
        members_->init_function(msg_buf_.data(), rosidl_runtime_cpp::MessageInitialization::ZERO);
    msg_buf_inited_ = true;
    return true;
}

void GenericSubscriber::release_message_resources()
{
    if (msg_buf_inited_ && members_ && members_->fini_function)
        members_->fini_function(msg_buf_.data());
    msg_buf_inited_ = false;
    msg_buf_.clear();
    serializer_.reset();
    stamp_sec_acc_  = FieldAccessor{};
    stamp_nsec_acc_ = FieldAccessor{};
    members_        = nullptr;
    intro_ts_       = nullptr;
    cpp_ts_         = nullptr;
    cpp_lib_.reset();
    intro_lib_.reset();
}

// ---------------------------------------------------------------------------
// Message delivery (executor thread)
// ---------------------------------------------------------------------------

void GenericSubscriber::on_message(sub_compat::SerializedMessageCallbackArg serialized_msg)
{
    if (!running_.load(std::memory_order_acquire))
        return;

    stat_received_.fetch_add(1, std::memory_order_relaxed);

    // One snapshot for the whole message.
    const auto set = extractor_set();

    if (set->items.empty())
    {
        if (msg_cb_)
            msg_cb_(stats());
        return;
    }

    // Resources (type supports, serializer, accessors, buffer) were resolved
    // once in start().  The callback gate keeps stop() from tearing them down
    // while a callback is running.
    {
        if (!members_ || !serializer_)
        {
            stat_dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        // Reset the reused buffer to a default-constructed message, then
        // deserialize the CDR bytes into it.
        if (members_->fini_function)
            members_->fini_function(msg_buf_.data());
        if (members_->init_function)
            members_->init_function(msg_buf_.data(),
                                    rosidl_runtime_cpp::MessageInitialization::ZERO);

        try
        {
            serializer_->deserialize_message(serialized_msg.get(), msg_buf_.data());
        }
        catch (const std::exception&)
        {
            stat_dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        // Both times of this message: node-clock receive time, and header.stamp
        // when the type has one and it is non-zero (0 = none).  Each extractor
        // picks one by its TimeSource.
        const int64_t receive_ns = node_now_ns();
        int64_t       stamp_ns   = 0;
        if (stamp_sec_acc_.valid() && stamp_nsec_acc_.valid())
        {
            const int64_t sec  = stamp_sec_acc_.extract_int64(msg_buf_.data());
            const int64_t nsec = stamp_nsec_acc_.extract_int64(msg_buf_.data());
            if (sec != 0 || nsec != 0)
                stamp_ns = sec * int64_t(1000000000) + nsec;
        }

        // Push extracted values to each ring buffer (or invoke direct-write callback).
        for (const auto& ex : set->items)
        {
            if (!ex->accessor.valid())
                continue;

            ex->time->last_stamp_ns.store(stamp_ns, std::memory_order_relaxed);
            ex->time->last_receive_ns.store(receive_ns, std::memory_order_relaxed);

            // An element this message does not have ("position[3]" of a shorter
            // array) gives no sample.
            double val = 0.0;
            if (!ex->accessor.extract(msg_buf_.data(), val))
                continue;
            const auto source =
                static_cast<TimeSource>(ex->time->source.load(std::memory_order_relaxed));
            const int64_t ts_ns = choose_sample_time_ns(source, stamp_ns, receive_ns);

            if (ex->direct_write_cb)
            {
                const double t_sec = static_cast<double>(ts_ns) * 1e-9;
                ex->direct_write_cb(t_sec, val);
                stat_written_.fetch_add(1, std::memory_order_relaxed);
            }
            else
            {
                FieldSample sample;
                sample.timestamp_ns = ts_ns;
                sample.value        = val;
                sample.stamp_ns     = stamp_ns;
                sample.receive_ns   = receive_ns;

                const size_t before = ex->ring->size();
                ex->ring->push(sample);
                const size_t after = ex->ring->size();

                stat_written_.fetch_add(1, std::memory_order_relaxed);
                // If size did not grow the ring was full and a sample was silently
                // replaced (push() drops oldest).  Count as dropped.
                if (after <= before)
                    stat_ring_dropped_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    if (msg_cb_)
        msg_cb_(stats());
}

// ---------------------------------------------------------------------------
// Data access
// ---------------------------------------------------------------------------

bool GenericSubscriber::pop(int extractor_id, FieldSample& out)
{
    const auto ex = find_extractor(extractor_id);
    if (!ex)
        return false;
    return ex->ring->pop(out);
}

size_t GenericSubscriber::pop_bulk(int extractor_id, FieldSample* out, size_t max_count)
{
    const auto ex = find_extractor(extractor_id);
    if (!ex)
        return 0;

    size_t count = 0;
    while (count < max_count && ex->ring->pop(out[count]))
        ++count;
    return count;
}

size_t GenericSubscriber::peek(int extractor_id, FieldSample* out, size_t max_count) const
{
    const auto ex = find_extractor(extractor_id);
    if (!ex)
        return 0;
    return ex->ring->peek(out, max_count);
}

size_t GenericSubscriber::pending(int extractor_id) const
{
    const auto ex = find_extractor(extractor_id);
    return ex ? ex->ring->size() : 0;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

SubscriberStats GenericSubscriber::stats() const
{
    SubscriberStats s;
    s.messages_received = stat_received_.load(std::memory_order_relaxed);
    s.messages_dropped  = stat_dropped_.load(std::memory_order_relaxed);
    s.samples_written   = stat_written_.load(std::memory_order_relaxed);
    s.samples_dropped   = stat_ring_dropped_.load(std::memory_order_relaxed);
    return s;
}

std::shared_ptr<const FieldExtractor> GenericSubscriber::find_extractor(int id) const
{
    const auto set = extractor_set();
    for (const auto& e : set->items)
        if (e->id == id)
            return e;
    return nullptr;
}

int64_t GenericSubscriber::node_now_ns() const
{
    if (node_)
        return node_->get_clock()->now().nanoseconds();
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count());
}

size_t GenericSubscriber::next_pow2(size_t n)
{
    return ring_next_pow2(n);
}

}   // namespace spectra::adapters::ros2
