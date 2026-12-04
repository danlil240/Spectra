// bag_recorder.cpp — BagRecorder implementation
//
// Gated behind SPECTRA_ROS2_BAG.  The header provides empty stubs when
// the define is absent, so this translation unit is only compiled when
// rosbag2 is available (see CMakeLists.txt).

#ifdef SPECTRA_ROS2_BAG

    #include "bag_recorder.hpp"

    #include <algorithm>
    #include <cassert>
    #include <cstring>
    #include <format>
    #include <filesystem>
    #include <sstream>
    #include <stdexcept>

    #include <rcutils/allocator.h>
    #include <rcutils/types/uint8_array.h>
    #include <rosbag2_cpp/writer.hpp>
    #include <rosbag2_storage/storage_options.hpp>

    #include "bag_message_compat.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

BagRecorder::BagRecorder(rclcpp::Node::SharedPtr node) : node_(std::move(node)) {}

BagRecorder::~BagRecorder()
{
    // Graceful stop on destruction — lock not held here.
    stop();
    shutdown_writer_thread();
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void BagRecorder::set_max_size_bytes(uint64_t bytes) noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    max_size_bytes_ = bytes;
}

uint64_t BagRecorder::max_size_bytes() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return max_size_bytes_;
}

void BagRecorder::set_max_duration_seconds(double seconds) noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    max_duration_seconds_ = seconds;
}

double BagRecorder::max_duration_seconds() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return max_duration_seconds_;
}

void BagRecorder::set_storage_id(const std::string& id)
{
    std::lock_guard<std::mutex> lk(mutex_);
    storage_id_override_ = id;
}

const std::string& BagRecorder::storage_id() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return storage_id_override_;
}

void BagRecorder::set_reliable_qos(bool reliable) noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    reliable_qos_ = reliable;
}

bool BagRecorder::reliable_qos() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return reliable_qos_;
}

void BagRecorder::set_max_queue_messages(std::size_t n) noexcept
{
    max_queue_messages_.store(n);
}

std::size_t BagRecorder::max_queue_messages() const noexcept
{
    return max_queue_messages_.load();
}

void BagRecorder::set_max_queue_bytes(uint64_t bytes) noexcept
{
    max_queue_bytes_.store(bytes);
}

uint64_t BagRecorder::max_queue_bytes() const noexcept
{
    return max_queue_bytes_.load();
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool BagRecorder::start(const std::string& bag_path, const std::vector<std::string>& topics)
{
    std::lock_guard<std::mutex> life(lifecycle_mutex_);

    // Checked before the writer thread is touched: the running recording needs it.
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (state_ == RecordingState::Recording)
        {
            last_error_ = "BagRecorder::start() called while already recording";
            return false;
        }
    }

    // A writer thread left over from a recording that ended on a write failure.
    shutdown_writer_thread();

    std::lock_guard<std::mutex> lk(mutex_);
    if (!node_)
    {
        last_error_ = "BagRecorder::start() called with null node";
        return false;
    }
    if (bag_path.empty())
    {
        last_error_ = "BagRecorder::start() called with empty path";
        return false;
    }

    // Reset counters
    message_count_     = 0;
    bytes_total_       = 0;
    bytes_since_split_ = 0;
    split_index_       = 0;
    last_error_.clear();
    topic_type_map_.clear();
    subscriptions_.clear();
    dropped_.store(0);
    {
        std::lock_guard<std::mutex> qlk(queue_mutex_);
        queue_.clear();
        queued_bytes_  = 0;
        writer_stop_   = false;
        writer_paused_ = false;
    }

    base_path_ = bag_path;
    topics_    = topics;

    // Determine actual storage ID
    const std::string sid =
        storage_id_override_.empty() ? detect_storage_id(bag_path) : storage_id_override_;

    // Open writer at base path (split 0)
    current_path_ = bag_path;
    if (!open_writer(current_path_, sid))
    {
        return false;
    }

    // Subscribe to requested topics
    if (!subscribe_topics())
    {
        close_writer();
        return false;
    }

    start_time_       = std::chrono::steady_clock::now();
    split_start_time_ = start_time_;
    state_            = RecordingState::Recording;

    accepting_.store(true);
    try
    {
        writer_thread_ = std::thread([this] { writer_loop(); });
    }
    catch (const std::exception& e)
    {
        accepting_.store(false);
        last_error_ = std::string("cannot start the writer thread: ") + e.what();
        subscriptions_.clear();
        close_writer();
        state_ = RecordingState::Idle;
        return false;
    }

    return true;
}

void BagRecorder::stop()
{
    std::lock_guard<std::mutex> life(lifecycle_mutex_);

    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (state_ == RecordingState::Idle && !writer_thread_.joinable())
        {
            return;
        }
        state_ = RecordingState::Stopping;

        // Cancel all subscriptions: no new messages enter the queue.
        subscriptions_.clear();
    }
    accepting_.store(false);

    // Let the writer thread drain what is queued, then finish.  mutex_ must not be
    // held here: the writer takes it for every message.
    shutdown_writer_thread();

    // Finalize the current bag file
    std::lock_guard<std::mutex> lk(mutex_);
    close_writer();
    state_ = RecordingState::Idle;
    topic_type_map_.clear();
}

void BagRecorder::shutdown_writer_thread()
{
    {
        std::lock_guard<std::mutex> qlk(queue_mutex_);
        writer_stop_ = true;
    }
    queue_cv_.notify_all();
    if (writer_thread_.joinable())
    {
        writer_thread_.join();
    }
}

// ---------------------------------------------------------------------------
// State / Statistics
// ---------------------------------------------------------------------------

RecordingState BagRecorder::state() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return state_;
}

bool BagRecorder::is_recording() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return state_ == RecordingState::Recording;
}

std::string BagRecorder::recording_path() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return base_path_;
}

std::string BagRecorder::current_path() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return current_path_;
}

uint64_t BagRecorder::recorded_message_count() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return message_count_;
}

uint64_t BagRecorder::recorded_bytes() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return bytes_total_;
}

double BagRecorder::elapsed_seconds() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (state_ == RecordingState::Idle)
    {
        return 0.0;
    }
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(now - start_time_).count();
}

uint32_t BagRecorder::split_index() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return split_index_;
}

std::vector<std::string> BagRecorder::recorded_topics() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (state_ == RecordingState::Idle)
    {
        return {};
    }
    return topics_;
}

uint64_t BagRecorder::dropped_message_count() const noexcept
{
    return dropped_.load();
}

std::size_t BagRecorder::queued_message_count() const noexcept
{
    std::lock_guard<std::mutex> lk(queue_mutex_);
    return queue_.size();
}

void BagRecorder::set_writer_paused_for_test(bool paused)
{
    {
        std::lock_guard<std::mutex> lk(queue_mutex_);
        writer_paused_ = paused;
    }
    queue_cv_.notify_all();
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

void BagRecorder::set_split_callback(SplitCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    split_cb_ = std::move(cb);
}

void BagRecorder::set_error_callback(ErrorCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    error_cb_ = std::move(cb);
}

// ---------------------------------------------------------------------------
// Error handling
// ---------------------------------------------------------------------------

const std::string& BagRecorder::last_error() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return last_error_;
}

void BagRecorder::clear_error() noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    last_error_.clear();
}

// ---------------------------------------------------------------------------
// Private — subscribe_topics
// ---------------------------------------------------------------------------

bool BagRecorder::subscribe_topics()
{
    // Called with mutex_ held.
    if (!node_)
    {
        last_error_ = "null node";
        return false;
    }
    if (topics_.empty())
    {
        last_error_ = "no topics to record";
        return false;
    }

    // Discover topic type info for the requested topics.
    // NOTE: get_topic_names_and_types() is a DDS graph API call.  When called
    // from a non-executor thread it can deadlock with rmw_fastrtps's discovery
    // thread when namespaced participants are present.  Bag recording is
    // user-initiated and infrequent, so the risk is low.  A future improvement
    // would be to resolve types from a TopicDiscovery cache instead.
    const auto graph_topics = node_->get_topic_names_and_types();
    for (const auto& [tname, ttypes] : graph_topics)
    {
        if (!ttypes.empty())
        {
            topic_type_map_[tname] = ttypes.front();
        }
    }

    // Build QoS
    auto qos = reliable_qos_ ? rclcpp::QoS(rclcpp::KeepLast(1000)).reliable()
                             : rclcpp::QoS(rclcpp::KeepLast(1000)).best_effort();

    // Subscribe to each requested topic
    for (const auto& topic : topics_)
    {
        // Resolve type
        auto it = topic_type_map_.find(topic);
        if (it == topic_type_map_.end())
        {
            last_error_ = "topic not found in ROS2 graph: " + topic;
            subscriptions_.clear();
            return false;
        }
        const std::string& msg_type = it->second;

        // Register topic with the writer (must happen before first write)
        rosbag2_storage::TopicMetadata tm;
        tm.name                 = topic;
        tm.type                 = msg_type;
        tm.serialization_format = "cdr";
        try
        {
            writer_->create_topic(tm);
        }
        catch (const std::exception& e)
        {
            last_error_ = std::string("create_topic failed for ") + topic + ": " + e.what();
            subscriptions_.clear();
            return false;
        }

        // Create generic subscription
        try
        {
            auto sub = node_->create_generic_subscription(
                topic,
                msg_type,
                qos,
                [this, topic, msg_type](sub_compat::SerializedMessageCallbackArg msg)
                { on_message(topic, msg_type, msg); });
            subscriptions_.push_back(std::move(sub));
        }
        catch (const std::exception& e)
        {
            last_error_ = std::string("subscription failed for ") + topic + ": " + e.what();
            subscriptions_.clear();
            return false;
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// Private — on_message (executor thread)
// ---------------------------------------------------------------------------

void BagRecorder::on_message(const std::string& topic_name,
                             const std::string& /*message_type*/,
                             sub_compat::SerializedMessageCallbackArg msg)
{
    if (!msg)
    {
        return;
    }

    // Copy and hand over; the disk write happens on the writer thread.
    const auto& rcl_buf = msg->get_rcl_serialized_message();
    enqueue_message(topic_name, node_->now().nanoseconds(), rcl_buf.buffer, rcl_buf.buffer_length);
}

bool BagRecorder::enqueue_message(const std::string& topic,
                                  int64_t            stamp_ns,
                                  const uint8_t*     data,
                                  std::size_t        size)
{
    if (!accepting_.load())
    {
        return false;
    }

    {
        // Cheap early-out so a flood does not allocate for messages it will drop.
        std::lock_guard<std::mutex> lk(queue_mutex_);
        if (queue_.size() >= max_queue_messages_.load()
            || queued_bytes_ + size > max_queue_bytes_.load())
        {
            ++dropped_;
            return false;
        }
    }

    QueuedMessage m;
    m.topic    = topic;
    m.stamp_ns = stamp_ns;
    if (data && size > 0)
    {
        m.bytes.assign(data, data + size);
    }

    {
        std::lock_guard<std::mutex> lk(queue_mutex_);
        if (queue_.size() >= max_queue_messages_.load()
            || queued_bytes_ + size > max_queue_bytes_.load())
        {
            ++dropped_;
            return false;
        }
        queued_bytes_ += size;
        queue_.push_back(std::move(m));
    }
    queue_cv_.notify_one();
    return true;
}

void BagRecorder::writer_loop()
{
    for (;;)
    {
        QueuedMessage m;
        {
            std::unique_lock<std::mutex> lk(queue_mutex_);
            queue_cv_.wait(lk,
                           [this] { return writer_stop_ || (!queue_.empty() && !writer_paused_); });
            if (queue_.empty())
            {
                return;   // stopped and drained
            }
            m = std::move(queue_.front());
            queue_.pop_front();
            queued_bytes_ -= m.bytes.size();
        }
        write_message(m);
    }
}

void BagRecorder::write_message(const QueuedMessage& m)
{
    std::lock_guard<std::mutex> lk(mutex_);

    // Messages queued before a stop() are still written (state_ is Stopping then).
    if (!writer_ || state_ == RecordingState::Idle)
    {
        ++dropped_;
        return;
    }

    auto bag_msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
    bag_msg->topic_name = m.topic;
    bag_compat::set_bag_message_timestamp(*bag_msg, m.stamp_ns);

    // The bag message owns its own buffer (rcutils array freed with the message).
    auto* arr = new rcutils_uint8_array_t(rcutils_get_zero_initialized_uint8_array());
    bag_msg->serialized_data =
        std::shared_ptr<rcutils_uint8_array_t>(arr,
                                               [](rcutils_uint8_array_t* a)
                                               {
                                                   if (a)
                                                   {
                                                       rcutils_uint8_array_fini(a);
                                                       delete a;
                                                   }
                                               });
    auto allocator = rcutils_get_default_allocator();
    if (rcutils_uint8_array_init(arr, m.bytes.size(), &allocator) != RCUTILS_RET_OK)
    {
        last_error_ = "write error: out of memory";
        ++dropped_;
        if (error_cb_)
        {
            error_cb_(last_error_);
        }
        return;
    }
    if (!m.bytes.empty())
    {
        std::memcpy(arr->buffer, m.bytes.data(), m.bytes.size());
    }
    arr->buffer_length = m.bytes.size();

    const uint64_t msg_bytes = m.bytes.size();

    try
    {
        writer_->write(bag_msg);
    }
    catch (const std::exception& e)
    {
        last_error_ = std::string("write error: ") + e.what();
        ++dropped_;
        if (error_cb_)
        {
            error_cb_(last_error_);
        }
        return;
    }

    ++message_count_;
    bytes_total_ += msg_bytes;
    bytes_since_split_ += msg_bytes;

    // Check auto-split after updating counters
    check_and_split();
}

// ---------------------------------------------------------------------------
// Private — check_and_split (called with mutex_ held)
// ---------------------------------------------------------------------------

void BagRecorder::check_and_split()
{
    bool need_split = false;

    // Size-based split
    if (max_size_bytes_ > 0 && bytes_since_split_ >= max_size_bytes_)
    {
        need_split = true;
    }

    // Duration-based split
    if (!need_split && max_duration_seconds_ > 0.0)
    {
        const auto   now     = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - split_start_time_).count();
        if (elapsed >= max_duration_seconds_)
        {
            need_split = true;
        }
    }

    if (need_split)
    {
        do_split();
    }
}

// ---------------------------------------------------------------------------
// Private — do_split (called with mutex_ held)
// ---------------------------------------------------------------------------

void BagRecorder::do_split()
{
    // Snapshot info for the callback
    const std::string closed_path  = current_path_;
    const uint64_t    msgs_closed  = message_count_;
    const uint64_t    bytes_closed = bytes_since_split_;

    // Determine new split path
    const uint32_t    new_split_idx = split_index_ + 1;
    const std::string new_path      = make_split_path(base_path_, new_split_idx);

    // Determine storage ID from the existing or override setting
    const std::string sid =
        storage_id_override_.empty() ? detect_storage_id(base_path_) : storage_id_override_;

    // Close current writer
    close_writer();

    // Open new writer
    current_path_ = new_path;
    if (!open_writer(current_path_, sid))
    {
        // Error already set by open_writer; stop recording.  The writer thread
        // stays up (dropping what is queued) until stop() or start() joins it.
        state_ = RecordingState::Idle;
        accepting_.store(false);
        subscriptions_.clear();
        return;
    }

    // Re-register all topics with the new writer
    for (const auto& [tname, ttype] : topic_type_map_)
    {
        rosbag2_storage::TopicMetadata tm;
        tm.name                 = tname;
        tm.type                 = ttype;
        tm.serialization_format = "cdr";
        try
        {
            writer_->create_topic(tm);
        }
        catch (const std::exception& e)
        {
            last_error_ = std::string("re-register topic on split: ") + e.what();
            if (error_cb_)
            {
                error_cb_(last_error_);
            }
        }
    }

    // Update state
    split_index_       = new_split_idx;
    bytes_since_split_ = 0;
    split_start_time_  = std::chrono::steady_clock::now();

    // Fire split callback
    if (split_cb_)
    {
        RecordingSplitInfo info;
        info.closed_path        = closed_path;
        info.new_path           = new_path;
        info.split_index        = split_index_;
        info.messages_in_closed = msgs_closed;
        info.bytes_in_closed    = bytes_closed;
        split_cb_(info);
    }
}

// ---------------------------------------------------------------------------
// Private — open_writer (called with mutex_ held)
// ---------------------------------------------------------------------------

bool BagRecorder::open_writer(const std::string& path, const std::string& sid)
{
    try
    {
        writer_ = std::make_unique<rosbag2_cpp::Writer>();

        rosbag2_storage::StorageOptions opts;
        opts.uri        = path;
        opts.storage_id = sid;

        writer_->open(opts);
        return true;
    }
    catch (const std::exception& e)
    {
        last_error_ = std::string("failed to open bag '") + path + "': " + e.what();
        writer_.reset();
        return false;
    }
}

// ---------------------------------------------------------------------------
// Private — close_writer (called with mutex_ held)
// ---------------------------------------------------------------------------

void BagRecorder::close_writer()
{
    if (writer_)
    {
        try
        {
            writer_.reset();   // rosbag2_cpp::Writer finalizes on destruction
        }
        catch (...)
        {
            // Suppress exceptions on close
        }
    }
}

// ---------------------------------------------------------------------------
// Private — make_split_path
// ---------------------------------------------------------------------------

std::string BagRecorder::make_split_path(const std::string& base_path, uint32_t idx) const
{
    // Split the base path into stem + extension.
    // /path/to/output.db3 → /path/to/output_split001.db3
    // /path/to/output.mcap → /path/to/output_split001.mcap
    namespace fs = std::filesystem;

    const fs::path    p(base_path);
    const std::string stem   = p.stem().string();
    const std::string ext    = p.extension().string();
    const fs::path    parent = p.parent_path();

    const std::string suffix = std::format("_split{:03}", idx);

    const fs::path new_name = fs::path(stem + suffix + ext);
    return (parent / new_name).string();
}

// ---------------------------------------------------------------------------
// Private — detect_storage_id
// ---------------------------------------------------------------------------

/*static*/ std::string BagRecorder::detect_storage_id(const std::string& path)
{
    const auto dot = path.rfind('.');
    if (dot != std::string::npos)
    {
        const std::string ext = path.substr(dot);
        if (ext == ".mcap")
        {
            return "mcap";
        }
        if (ext == ".db3")
        {
            return "sqlite3";
        }
    }
    return "sqlite3";   // default
}

}   // namespace spectra::adapters::ros2

#endif   // SPECTRA_ROS2_BAG
