#pragma once

// GenericSubscriber — subscribe any ROS2 topic and extract numeric fields.
//
// Uses rclcpp::GenericSubscription to receive serialized CDR messages for any
// topic without compile-time type knowledge.  Multiple FieldExtractors can be
// attached to a single subscription (one subscriber, many outputs).
//
// Each FieldExtractor has its own SPSC lock-free ring buffer of
// (timestamp_ns, value) pairs.  The render thread reads from the ring buffer
// without blocking the ROS2 executor thread.
//
// Typical usage:
//   MessageIntrospector intr;
//   auto schema = intr.introspect("geometry_msgs/msg/Twist");
//   auto accessor_x = intr.make_accessor(*schema, "linear.x");
//   auto accessor_y = intr.make_accessor(*schema, "linear.y");
//
//   GenericSubscriber sub(node, "/cmd_vel", "geometry_msgs/msg/Twist",
//                         intr, /*buffer_depth=*/10000);
//   int id_x = sub.add_field("linear.x", accessor_x);
//   int id_y = sub.add_field("linear.y", accessor_y);
//   sub.start();
//
//   // Render thread:
//   FieldSample s;
//   while (sub.pop(id_x, s)) { /* use s.timestamp_ns, s.value */ }
//
// Thread-safety:
//   - add_field() / remove_field() / set_field_callback() may be called while
//     running, from one control thread.  The callback works on an immutable
//     snapshot of the extractor set.  remove_field() and set_field_callback()
//     return only after callbacks that may still use the old set have finished,
//     so whatever the old direct-write callback referenced may then be freed.
//   - start() / stop() are thread-safe with respect to each other.
//   - stop() returns only after any in-flight callback has finished.
//   - Called from inside this subscriber's own callback, stop(), remove_field()
//     and set_field_callback() do not wait.  Destroying the subscriber from its
//     own callback is not supported.
//   - pop() is safe to call from any thread concurrently with the ROS2
//     executor callback (SPSC ring buffer: one producer, one consumer per
//     extractor).
//   - stats() is atomic and safe to call from any thread.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rcpputils/shared_library.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

#include "generic_subscription_compat.hpp"
#include "message_introspector.hpp"
#include "ros_time_source.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// FieldSample — one extracted data point.
// ---------------------------------------------------------------------------

struct FieldSample
{
    // The time the sample is plotted at: picked from stamp_ns / receive_ns by the
    // extractor's TimeSource (receive time by default).
    int64_t timestamp_ns{0};
    double  value{0.0};
    int64_t stamp_ns{0};     // header.stamp, 0 when the message has none (or it is zero)
    int64_t receive_ns{0};   // node-clock time at which the message arrived

    FieldSample() = default;
    FieldSample(int64_t timestamp, double v) : timestamp_ns(timestamp), value(v) {}
    FieldSample(int64_t timestamp, double v, int64_t stamp, int64_t receive)
        : timestamp_ns(timestamp), value(v), stamp_ns(stamp), receive_ns(receive)
    {
    }
};

// ---------------------------------------------------------------------------
// RingBuffer — SPSC lock-free ring buffer of FieldSample.
//
// One producer (ROS2 executor thread) and one consumer (render/poll thread).
// Power-of-two capacity; oldest samples dropped when full.
// ---------------------------------------------------------------------------

class RingBuffer
{
   public:
    explicit RingBuffer(size_t capacity);

    // Push a sample (producer side).  If full, drops oldest entry (overwrites).
    void push(const FieldSample& s);

    // Pop the oldest sample (consumer side).
    // Returns false if the buffer is empty.
    bool pop(FieldSample& out);

    // Peek at all available samples without consuming them.
    // Fills `out` with up to max_count samples; returns actual count written.
    size_t peek(FieldSample* out, size_t max_count) const;

    // Number of samples currently in the buffer (approximate).
    size_t size() const;

    // Buffer capacity (constant after construction).
    size_t capacity() const { return capacity_; }

    // Drain all samples, discarding them.
    void clear();

   private:
    const size_t capacity_;   // must be power-of-two
    const size_t mask_;

    // Each slot: one sample.
    std::vector<FieldSample> data_;

    // Head = next write position; Tail = next read position.
    // Producer owns head_; consumer owns tail_.
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

// ---------------------------------------------------------------------------
// FieldExtractor — one named field + its ring buffer.
// ---------------------------------------------------------------------------

// Time-base state of one extractor.  Shared with any replacement of the
// extractor, so a time-source change or the newest stamp survives set_field_callback().
// The executor thread writes the last_* values; any thread may read them.
struct ExtractorTimeState
{
    std::atomic<uint8_t> source{static_cast<uint8_t>(TimeSource::Receive)};
    std::atomic<int64_t> last_stamp_ns{0};     // newest header stamp (0 = none seen)
    std::atomic<int64_t> last_receive_ns{0};   // node-clock time of that message
};

struct FieldExtractor
{
    int           id{-1};
    std::string   field_path;
    FieldAccessor accessor;
    // Shared with any replacement of this extractor, so buffered samples survive
    // and a callback still in flight writes into live memory.
    std::shared_ptr<RingBuffer> ring;
    // Shared with any replacement of this extractor (see ExtractorTimeState).
    std::shared_ptr<ExtractorTimeState> time{std::make_shared<ExtractorTimeState>()};

    // Optional direct-write callback.  When set, the executor thread invokes
    // this instead of pushing to the ring buffer — enabling thread-safe
    // Series::append() directly from the ROS2 executor.
    using DirectWriteCallback = std::function<void(double timestamp_s, double value)>;
    DirectWriteCallback direct_write_cb;

    FieldExtractor(int id_, std::string path, FieldAccessor acc, std::shared_ptr<RingBuffer> ring_)
        : id(id_), field_path(std::move(path)), accessor(std::move(acc)), ring(std::move(ring_))
    {
    }

    // Non-copyable.  Immutable once published in an ExtractorSet.
    FieldExtractor(const FieldExtractor&)            = delete;
    FieldExtractor& operator=(const FieldExtractor&) = delete;
    FieldExtractor(FieldExtractor&&)                 = delete;
    FieldExtractor& operator=(FieldExtractor&&)      = delete;
};

// ---------------------------------------------------------------------------
// ExtractorSet — the extractors seen by one message callback.  Never modified
// after publication; changes build a new set.
// ---------------------------------------------------------------------------

struct ExtractorSet
{
    std::vector<std::shared_ptr<const FieldExtractor>> items;
};

// ---------------------------------------------------------------------------
// SubscriberStats — counters exposed for diagnostics / Hz computation.
// ---------------------------------------------------------------------------

struct SubscriberStats
{
    uint64_t messages_received{0};   // total messages received
    uint64_t messages_dropped{0};    // messages where deserialization failed
    uint64_t samples_written{0};     // total field samples pushed to ring buffers
    uint64_t samples_dropped{0};     // samples dropped due to full ring buffer
};

// ---------------------------------------------------------------------------
// GenericSubscriber — main class.
// ---------------------------------------------------------------------------

class GenericSubscriber
{
   public:
    // Construct but do not subscribe yet.
    // node       — ROS2 node to create the subscription on (must outlive this)
    // topic      — fully-qualified topic name, e.g. "/cmd_vel"
    // type_name  — ROS2 message type, e.g. "geometry_msgs/msg/Twist"
    // intr       — MessageIntrospector (shared; must outlive this)
    // buffer_depth — ring buffer capacity per field (default 10000; rounded up
    //               to next power-of-two)
    GenericSubscriber(rclcpp::Node::SharedPtr node,
                      std::string             topic,
                      std::string             type_name,
                      MessageIntrospector&    intr,
                      size_t                  buffer_depth = 10000);

    ~GenericSubscriber();

    // Non-copyable, non-movable (owns ring buffers + subscription).
    GenericSubscriber(const GenericSubscriber&)            = delete;
    GenericSubscriber& operator=(const GenericSubscriber&) = delete;
    GenericSubscriber(GenericSubscriber&&)                 = delete;
    GenericSubscriber& operator=(GenericSubscriber&&)      = delete;

    // ---------- field management ------------------------------------------

    // Add a field extractor.  The accessor must have been created from the
    // same message type.  Returns an extractor ID (>= 0) on success, or -1
    // if the accessor is invalid.
    int add_field(const std::string& field_path, const FieldAccessor& accessor);

    // Add a field by path only — introspects the schema automatically.
    // Returns -1 if the field path is not found or not numeric.
    int add_field(const std::string& field_path);

    // Remove an extractor by ID.  Silently ignored if not found.
    // Waits for in-flight callbacks that may still use it.
    void remove_field(int extractor_id);

    // Number of registered field extractors.
    size_t field_count() const { return extractor_set()->items.size(); }

    // Set a direct-write callback for a field extractor.  When set, the
    // executor thread invokes this callback (with timestamp_s, value) instead
    // of pushing to the ring buffer.  The callback must be thread-safe
    // (e.g. Series::append() in thread-safe mode).
    void set_field_callback(int extractor_id, FieldExtractor::DirectWriteCallback cb);

    // Choose which clock stamps the samples of a field (default Receive).  Applies
    // to samples extracted after the call; samples already buffered keep their
    // time.  Silently ignored if the id is unknown.  Safe at any time.
    void       set_field_time_source(int extractor_id, TimeSource source);
    TimeSource field_time_source(int extractor_id) const;

    // Node-clock time minus the newest header stamp, in seconds (positive when the
    // stamp is behind the clock).  0 when no stamped message has arrived or the id
    // is unknown.
    double stamp_skew_s(int extractor_id) const;

    // ---------- lifecycle -------------------------------------------------

    // Create the ROS2 subscription and start receiving messages.
    // Idempotent (does nothing if already started).
    // Returns false if the schema could not be introspected.
    bool start();

    // Destroy the ROS2 subscription and wait for any in-flight callback (unless
    // called from inside it).  Ring buffers are NOT cleared;
    // existing samples can still be popped after stop().
    // Idempotent (does nothing if not started).
    void stop();

    bool is_running() const { return running_.load(std::memory_order_acquire); }

    // ---------- data access (consumer / render thread) -------------------

    // Pop the oldest sample from the named extractor's ring buffer.
    // Returns false if the buffer is empty or the id is invalid.
    bool pop(int extractor_id, FieldSample& out);

    // Pop up to max_count samples into `out` array.
    // Returns count actually written.
    size_t pop_bulk(int extractor_id, FieldSample* out, size_t max_count);

    // Peek at samples without consuming them.
    size_t peek(int extractor_id, FieldSample* out, size_t max_count) const;

    // Number of samples waiting in a ring buffer.
    size_t pending(int extractor_id) const;

    // ---------- accessors ------------------------------------------------

    const std::string& topic() const { return topic_; }
    const std::string& type_name() const { return type_name_; }
    size_t             buffer_depth() const { return buffer_depth_; }

    // Snapshot of stats (thread-safe approximate read).
    SubscriberStats stats() const;

    // ---------- callbacks -------------------------------------------------

    // Called (from executor thread) each time a message arrives.
    // Signature: void(const SubscriberStats&)
    using MessageCallback = std::function<void(const SubscriberStats&)>;
    void set_message_callback(MessageCallback cb) { msg_cb_ = std::move(cb); }

   private:
    // Called by rclcpp on each incoming message.
    void on_message(sub_compat::SerializedMessageCallbackArg msg);

    // Current time of the node clock in nanoseconds (ROS time: follows /clock
    // when the node runs with use_sim_time).  Wall clock if there is no node.
    int64_t node_now_ns() const;

    // Tracks callbacks of one subscription.  Held by shared_ptr in the rclcpp
    // lambda, so a callback dispatched after stop() returns never touches `this`.
    struct CallbackGate
    {
        std::mutex              mutex;
        std::condition_variable cv;
        bool                    open{true};
        uint64_t                started{0};
        uint64_t                finished{0};
        std::thread::id         thread;

        bool enter();
        void leave();
        // True when the calling thread is inside a callback of this gate.
        bool inside_callback();
        // Wait for the callbacks already started.  Returns false without waiting
        // when called from inside one of them.
        bool wait_for_current();
    };

    std::shared_ptr<CallbackGate> current_gate() const;

    // Current extractor set (never null).
    std::shared_ptr<const ExtractorSet> extractor_set() const;

    // Find extractor by id; returns nullptr if not found.
    std::shared_ptr<const FieldExtractor> find_extractor(int id) const;

    // Round up to next power-of-two (minimum 16).
    static size_t next_pow2(size_t n);

    // ---------- members ---------------------------------------------------

    rclcpp::Node::SharedPtr node_;
    std::string             topic_;
    std::string             type_name_;
    MessageIntrospector&    intr_;
    size_t                  buffer_depth_;

    std::shared_ptr<const MessageSchema> schema_;

    // Published extractor set.  set_mutex_ guards the pointer and next_id_.
    mutable std::mutex                  set_mutex_;
    std::shared_ptr<const ExtractorSet> extractors_{std::make_shared<ExtractorSet>()};
    int                                 next_id_{0};

    rclcpp::GenericSubscription::SharedPtr subscription_;
    std::atomic<bool>                      running_{false};

    // Guards subscription_, gate_ and the start/stop transitions.  Never held
    // while waiting for a callback.
    mutable std::mutex            lifecycle_mutex_;
    std::shared_ptr<CallbackGate> gate_;

    // Per-subscription state resolved once in start() and reused by every
    // on_message() call.  Released only when no callback can be using it.
    std::shared_ptr<rcpputils::SharedLibrary>                   intro_lib_;
    std::shared_ptr<rcpputils::SharedLibrary>                   cpp_lib_;
    const rosidl_message_type_support_t*                        intro_ts_{nullptr};
    const rosidl_message_type_support_t*                        cpp_ts_{nullptr};
    const rosidl_typesupport_introspection_cpp::MessageMembers* members_{nullptr};
    std::unique_ptr<rclcpp::SerializationBase>                  serializer_;
    FieldAccessor                                               stamp_sec_acc_;
    FieldAccessor                                               stamp_nsec_acc_;
    std::vector<uint8_t>                                        msg_buf_;
    bool                                                        msg_buf_inited_{false};

    // Resolve type supports, serializer, stamp accessors and the message buffer.
    // Returns false on failure (nothing is left allocated).
    bool resolve_message_resources();
    // Fini the buffer and drop everything resolve_message_resources() created.
    // No callback may be in flight.
    void release_message_resources();

    // Stats (updated atomically by executor thread, read by any thread).
    std::atomic<uint64_t> stat_received_{0};
    std::atomic<uint64_t> stat_dropped_{0};
    std::atomic<uint64_t> stat_written_{0};
    std::atomic<uint64_t> stat_ring_dropped_{0};

    MessageCallback msg_cb_;
};

}   // namespace spectra::adapters::ros2
