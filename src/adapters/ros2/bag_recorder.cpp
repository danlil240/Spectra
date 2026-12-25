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
    #include <utility>

    #include <rcutils/allocator.h>
    #include <rcutils/types/uint8_array.h>
    #include <rosbag2_cpp/writer.hpp>
    #include <rosbag2_storage/storage_options.hpp>

    #include "bag_message_compat.hpp"
    #include "publisher_qos.hpp"

namespace spectra::adapters::ros2
{

// Messages of one topic that DDS may hold until the executor takes them.
static constexpr size_t kQueueDepth = 1000;
// How often the publishers are looked at while recording.
static constexpr std::chrono::seconds kPublisherLook{2};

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
    reliable_qos_ = reliable;
}

bool BagRecorder::reliable_qos() const noexcept
{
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

    // Checked before the writer thread is touched, and without waiting for the disk: the
    // running recording needs the one, and holds mutex_ for the other.
    if (state_ == RecordingState::Recording)
    {
        set_error("BagRecorder::start() called while already recording");
        return false;
    }
    if (state_ == RecordingState::Stopping)
    {
        set_error("still writing the last recording");
        return false;
    }

    // A writer thread left over from a recording that ended on a write failure.
    shutdown_writer_thread();

    std::lock_guard<std::mutex> lk(mutex_);
    if (!node_)
    {
        set_error("BagRecorder::start() called with null node");
        return false;
    }
    if (bag_path.empty())
    {
        set_error("BagRecorder::start() called with empty path");
        return false;
    }

    // Reset counters
    message_count_     = 0;
    bytes_total_       = 0;
    bytes_since_split_ = 0;
    split_index_       = 0;
    clear_error();
    dropped_.store(0);
    {
        std::lock_guard<std::mutex> qlk(queue_mutex_);
        queue_.clear();
        queued_bytes_  = 0;
        writer_stop_   = false;
        writer_paused_ = false;
    }

    base_path_ = bag_path;

    // Determine actual storage ID
    const std::string sid =
        storage_id_override_.empty() ? detect_storage_id(bag_path) : storage_id_override_;

    // Open writer at base path (split 0)
    current_path_ = bag_path;
    if (!open_writer(current_path_, sid))
    {
        return false;
    }

    start_time_       = std::chrono::steady_clock::now();
    split_start_time_ = start_time_;

    // Accept before subscribing: a latched message comes at once, and only once.
    accepting_.store(true);
    bool ok = subscribe_topics(topics);
    if (ok)
    {
        state_ = RecordingState::Recording;
        try
        {
            writer_thread_ = std::thread([this] { writer_loop(); });
        }
        catch (const std::exception& e)
        {
            set_error(std::string("cannot start the writer thread: ") + e.what());
            ok = false;
        }
    }
    if (!ok)
    {
        accepting_.store(false);
        cancel_subscriptions();
        close_writer();
        state_ = RecordingState::Idle;
        std::lock_guard<std::mutex> qlk(queue_mutex_);
        queue_.clear();
        queued_bytes_ = 0;
    }
    return ok;
}

void BagRecorder::request_stop()
{
    accepting_.store(false);
    RecordingState expected = RecordingState::Recording;
    state_.compare_exchange_strong(expected, RecordingState::Stopping);
    cancel_subscriptions();
    {
        std::lock_guard<std::mutex> qlk(queue_mutex_);
        writer_stop_ = true;
    }
    queue_cv_.notify_all();
}

void BagRecorder::stop()
{
    std::lock_guard<std::mutex> life(lifecycle_mutex_);
    if (!writer_thread_.joinable())
        return;
    request_stop();
    shutdown_writer_thread();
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
    return state_;
}

bool BagRecorder::is_recording() const noexcept
{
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
    return message_count_;
}

uint64_t BagRecorder::recorded_bytes() const noexcept
{
    return bytes_total_;
}

double BagRecorder::elapsed_seconds() const noexcept
{
    if (state_ == RecordingState::Idle)
    {
        return 0.0;
    }
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(now - start_time_.load()).count();
}

uint32_t BagRecorder::split_index() const noexcept
{
    return split_index_;
}

std::vector<std::string> BagRecorder::recorded_topics() const
{
    if (state_ == RecordingState::Idle)
    {
        return {};
    }
    std::vector<std::string> names;
    for (const RecordedTopic& topic : topic_status())
    {
        if (topic.skipped.empty())
            names.push_back(topic.name);
    }
    return names;
}

std::vector<RecordedTopic> BagRecorder::topic_status() const
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    std::vector<RecordedTopic>  out;
    out.reserve(topics_.size());
    for (const Topic& topic : topics_)
        out.push_back(topic.status);
    return out;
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

std::string BagRecorder::last_error() const
{
    std::lock_guard<std::mutex> lk(error_mutex_);
    return last_error_;
}

void BagRecorder::set_error(std::string text)
{
    std::lock_guard<std::mutex> lk(error_mutex_);
    last_error_ = std::move(text);
}

void BagRecorder::clear_error() noexcept
{
    std::lock_guard<std::mutex> lk(error_mutex_);
    last_error_.clear();
}

// ---------------------------------------------------------------------------
// Private — subscriptions
// ---------------------------------------------------------------------------

bool BagRecorder::subscribe_topics(const std::vector<std::string>& topics)
{
    // Called with mutex_ held.
    {
        std::lock_guard<std::mutex> lk(topics_mutex_);
        topics_.clear();
        topic_index_.clear();
    }
    if (topics.empty())
    {
        set_error("no topics to record");
        return false;
    }

    // NOTE: get_topic_names_and_types() is a DDS graph API call.  When called
    // from a non-executor thread it can deadlock with rmw_fastrtps's discovery
    // thread when namespaced participants are present.  Bag recording is
    // user-initiated and infrequent, so the risk is low.  A future improvement
    // would be to resolve types from a TopicDiscovery cache instead.
    const auto graph = node_->get_topic_names_and_types();

    std::vector<Topic>                      made;
    std::unordered_map<std::string, size_t> index;
    size_t                                  recorded = 0;
    for (const std::string& name : topics)
    {
        if (!index.emplace(name, made.size()).second)
            continue;   // asked for twice
        Topic& topic      = made.emplace_back();
        topic.status.name = name;
        const auto known  = graph.find(name);
        if (known == graph.end() || known->second.empty())
        {
            topic.status.skipped = "there is no such topic";
            continue;
        }
        topic.stored.name                 = name;
        topic.stored.type                 = known->second.front();
        topic.stored.serialization_format = "cdr";
        try
        {
            // The writer has to know the topic before the first message.  Without a publisher
            // it is told with that message (write_message()): there is no QoS to store yet.
            const auto publishers = node_->get_publishers_info_by_topic(name);
            if (!publishers.empty())
                add_to_bag(topic, publishers);
            const auto offered      = offered_by(publishers);
            topic.status.publishers = offered.size();
            topic.qos               = choose_qos(offered);
            topic.feed              = subscribe(name, topic.stored.type, topic.qos);
            ++recorded;
        }
        catch (const std::exception& e)
        {
            topic.status.skipped = e.what();
            try
            {
                if (std::exchange(topic.in_bag, false))
                    writer_->remove_topic(topic.stored);
            }
            catch (const std::exception&)
            {
                // It stays in the bag without messages.
            }
        }
    }

    if (recorded == 0)
        set_error(made.front().status.name + ": " + made.front().status.skipped);

    std::lock_guard<std::mutex> lk(topics_mutex_);
    topics_      = std::move(made);
    topic_index_ = std::move(index);
    return recorded > 0;
}

void BagRecorder::add_to_bag(Topic& topic, const std::vector<rclcpp::TopicEndpointInfo>& publishers)
{
    bag_compat::set_publishers(topic.stored, publishers);
    writer_->create_topic(topic.stored);
    topic.in_bag = true;
}

TopicQos BagRecorder::choose_qos(const std::vector<TopicQos>& offered) const
{
    TopicQos want = choose_subscription_qos(offered);
    want.reliable = want.reliable && reliable_qos_;
    return want;
}

BagRecorder::Feed BagRecorder::subscribe(const std::string& topic,
                                         const std::string& type,
                                         const TopicQos&    qos)
{
    Feed feed;
    feed.gate         = std::make_shared<CallbackGate>();
    feed.subscription = node_->create_generic_subscription(
        topic,
        type,
        make_qos(qos, kQueueDepth),
        [this, topic, gate = feed.gate](sub_compat::SerializedMessageCallbackArg msg)
        { call_through_gate(*gate, [&] { on_message(topic, msg); }); });
    return feed;
}

void BagRecorder::Feed::close()
{
    if (gate)
    {
        gate->close();
        gate->wait_for_current();
    }
    subscription.reset();
    gate.reset();
}

void BagRecorder::cancel_subscriptions()
{
    std::vector<Feed> feeds;
    {
        std::lock_guard<std::mutex> lk(topics_mutex_);
        for (Topic& topic : topics_)
            feeds.push_back(std::exchange(topic.feed, {}));
    }
    for (Feed& feed : feeds)
        feed.close();
}

void BagRecorder::update_subscriptions()
{
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lk(topics_mutex_);
        count = topics_.size();
    }
    for (size_t i = 0; i < count && accepting_; ++i)
    {
        std::string name;
        std::string type;
        TopicQos    current;
        bool        has_messages = false;
        {
            std::lock_guard<std::mutex> lk(topics_mutex_);
            const Topic&                topic = topics_[i];
            if (!topic.status.skipped.empty())
                continue;
            name         = topic.status.name;
            type         = topic.stored.type;
            current      = topic.qos;
            has_messages = topic.status.messages > 0;
        }
        const std::vector<TopicQos> offered = offered_by_publishers(*node_, name);
        const TopicQos              want    = choose_qos(offered);
        // Asking for what the publishers kept would bring messages the bag has already.
        const bool only_latched = !current.transient_local && want.transient_local
                                  && !(current.reliable && !want.reliable);
        const bool again =
            subscription_qos_outdated(current, offered) && !(only_latched && has_messages);

        Feed feed;
        if (again)
        {
            Feed old;
            {
                std::lock_guard<std::mutex> lk(topics_mutex_);
                old = std::exchange(topics_[i].feed, {});
            }
            old.close();   // first, or a message could come through both
            try
            {
                feed = subscribe(name, type, want);
            }
            catch (const std::exception&)
            {
                // The type was loaded before; tried again at the next look.
            }
        }
        {
            std::lock_guard<std::mutex> lk(topics_mutex_);
            Topic&                      topic = topics_[i];
            topic.status.publishers           = offered.size();
            if (again && accepting_ && feed.subscription)
            {
                topic.qos  = want;
                topic.feed = std::exchange(feed, {});
            }
        }
        feed.close();   // stopped meanwhile
    }
}

// ---------------------------------------------------------------------------
// Private — on_message (executor thread)
// ---------------------------------------------------------------------------

void BagRecorder::on_message(const std::string&                       topic_name,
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
    auto next_look = std::chrono::steady_clock::now() + kPublisherLook;
    for (;;)
    {
        QueuedMessage m;
        bool          have = false;
        {
            std::unique_lock<std::mutex> lk(queue_mutex_);
            queue_cv_.wait_until(lk,
                                 next_look,
                                 [this]
                                 { return writer_stop_ || (!queue_.empty() && !writer_paused_); });
            if (queue_.empty() && writer_stop_)
                break;   // stopped and drained
            if (!queue_.empty() && (writer_stop_ || !writer_paused_))
            {
                m = std::move(queue_.front());
                queue_.pop_front();
                queued_bytes_ -= m.bytes.size();
                have = true;
            }
        }
        if (have)
            write_message(m);
        if (accepting_ && std::chrono::steady_clock::now() >= next_look)
            update_subscriptions();
        if (std::chrono::steady_clock::now() >= next_look)
            next_look = std::chrono::steady_clock::now() + kPublisherLook;
    }

    // The bag is complete.
    std::lock_guard<std::mutex> lk(mutex_);
    close_writer();
    state_ = RecordingState::Idle;
}

void BagRecorder::fail(const std::string& why)
{
    // A bag with a hole that nobody notices is worse than one that ends.  The writer
    // thread stays up (dropping what is queued) until stop() or start() joins it.
    set_error(why);
    accepting_.store(false);
    close_writer();
    state_ = RecordingState::Idle;
    cancel_subscriptions();
    if (error_cb_)
        error_cb_("Recording ended: " + why);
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
    bag_msg->serialized_data = std::shared_ptr<rcutils_uint8_array_t>(
        arr,
        [](rcutils_uint8_array_t* a)
        {
            if (a)
            {
                [[maybe_unused]] const rcutils_ret_t ret = rcutils_uint8_array_fini(a);
                delete a;
            }
        });
    auto allocator = rcutils_get_default_allocator();
    if (rcutils_uint8_array_init(arr, m.bytes.size(), &allocator) != RCUTILS_RET_OK)
    {
        ++dropped_;
        fail("out of memory");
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
        // The first message of a topic that had no publisher when the recording started.
        const auto known = topic_index_.find(m.topic);
        if (known != topic_index_.end() && !topics_[known->second].in_bag)
            add_to_bag(topics_[known->second], node_->get_publishers_info_by_topic(m.topic));
        writer_->write(bag_msg);
    }
    catch (const std::exception& e)
    {
        ++dropped_;
        fail(std::string("write error: ") + e.what());
        return;
    }

    ++message_count_;
    bytes_total_ += msg_bytes;
    {
        std::lock_guard<std::mutex> tlk(topics_mutex_);
        if (const auto it = topic_index_.find(m.topic); it != topic_index_.end())
            ++topics_[it->second].status.messages;
    }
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
        fail(last_error());
        return;
    }

    // Register the topics with the new writer
    for (const Topic& topic : topics_)
    {
        if (!topic.in_bag)
            continue;
        try
        {
            writer_->create_topic(topic.stored);
        }
        catch (const std::exception& e)
        {
            set_error(std::string("re-register topic on split: ") + e.what());
            if (error_cb_)
            {
                error_cb_(last_error());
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
        set_error(std::string("failed to open bag '") + path + "': " + e.what());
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
