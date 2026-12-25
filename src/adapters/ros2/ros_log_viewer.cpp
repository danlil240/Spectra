#include "ros_log_viewer.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>

#include <rcl_interfaces/msg/log.hpp>

#include "local_time.hpp"
#include "publisher_qos.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Severity helpers
// ---------------------------------------------------------------------------

LogSeverity severity_from_rcl(uint8_t level)
{
    if (level >= 50)
        return LogSeverity::Fatal;
    if (level >= 40)
        return LogSeverity::Error;
    if (level >= 30)
        return LogSeverity::Warn;
    if (level >= 20)
        return LogSeverity::Info;
    if (level >= 10)
        return LogSeverity::Debug;
    return LogSeverity::Unset;
}

const char* severity_name(LogSeverity s)
{
    switch (s)
    {
        case LogSeverity::Debug:
            return "DEBUG";
        case LogSeverity::Info:
            return "INFO";
        case LogSeverity::Warn:
            return "WARN";
        case LogSeverity::Error:
            return "ERROR";
        case LogSeverity::Fatal:
            return "FATAL";
        default:
            return "UNSET";
    }
}

char severity_char(LogSeverity s)
{
    switch (s)
    {
        case LogSeverity::Debug:
            return 'D';
        case LogSeverity::Info:
            return 'I';
        case LogSeverity::Warn:
            return 'W';
        case LogSeverity::Error:
            return 'E';
        case LogSeverity::Fatal:
            return 'F';
        default:
            return '?';
    }
}

// ---------------------------------------------------------------------------
// LogFilter helpers
// ---------------------------------------------------------------------------

bool ci_contains(const std::string& haystack, const std::string& needle)
{
    if (needle.empty())
        return true;
    auto it = std::search(haystack.begin(),
                          haystack.end(),
                          needle.begin(),
                          needle.end(),
                          [](unsigned char a, unsigned char b)
                          { return std::tolower(a) == std::tolower(b); });
    return it != haystack.end();
}

bool LogFilter::compile_regex(std::regex& out_re) const
{
    if (message_regex_str.empty())
    {
        regex_error.clear();
        return true;
    }
    try
    {
        out_re = std::regex(message_regex_str, std::regex::ECMAScript | std::regex::icase);
        regex_error.clear();
        return true;
    }
    catch (const std::regex_error& ex)
    {
        regex_error = ex.what();
        return false;
    }
}

bool LogFilter::passes(const LogEntry& e) const
{
    if (static_cast<uint8_t>(e.severity) < static_cast<uint8_t>(min_severity))
        return false;
    if (!node_filter.empty() && !ci_contains(e.node, node_filter))
        return false;
    if (!message_regex_str.empty())
    {
        std::regex re;
        if (!compile_regex(re))
            return true;   // invalid regex → pass all
        if (!std::regex_search(e.message, re))
            return false;
    }
    return true;
}

bool LogFilter::passes_compiled(const LogEntry& e, const std::regex* compiled_re) const
{
    if (static_cast<uint8_t>(e.severity) < static_cast<uint8_t>(min_severity))
        return false;
    if (!node_filter.empty() && !ci_contains(e.node, node_filter))
        return false;
    if (compiled_re && !message_regex_str.empty())
    {
        if (!std::regex_search(e.message, *compiled_re))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Static helpers
// ---------------------------------------------------------------------------

std::string RosLogViewer::format_stamp(int64_t stamp_ns)
{
    const int64_t sec  = stamp_ns / 1'000'000'000LL;
    const int64_t nsec = std::abs(stamp_ns % 1'000'000'000LL);
    return std::format("{}.{:09}", sec, nsec);
}

std::string RosLogViewer::format_wall_time(double wall_time_s)
{
    return local_clock_text(std::llround(wall_time_s * 1e6) * 1000);
}

std::string RosLogViewer::entry_time_text(const LogEntry& e)
{
    // The time it was logged: messages from before the start are received later.
    return e.stamp_ns > 0 ? local_clock_text(e.stamp_ns) : format_wall_time(e.wall_time_s);
}

// ---------------------------------------------------------------------------
// RosLogViewer — construction / destruction
// ---------------------------------------------------------------------------

RosLogViewer::RosLogViewer(rclcpp::Node::SharedPtr node) : node_(std::move(node))
{
    ring_.resize(capacity_);
}

RosLogViewer::~RosLogViewer()
{
    unsubscribe();
}

// ---------------------------------------------------------------------------
// Subscription lifecycle
// ---------------------------------------------------------------------------

void RosLogViewer::subscribe(const std::string& topic)
{
    std::lock_guard<std::mutex> lock(sub_mutex_);
    topic_ = topic;
    if (!node_)
        return;

    make_subscription(choose_subscription_qos(offered_by_publishers(*node_, topic_)));
}

void RosLogViewer::make_subscription(const TopicQos& want)
{
    qos_          = want;
    subscription_ = node_->create_subscription<rcl_interfaces::msg::Log>(
        topic_,
        make_qos(want, 1000),
        [this](const rcl_interfaces::msg::Log& msg) { on_message(msg); });
}

void RosLogViewer::update_qos()
{
    std::lock_guard<std::mutex> lock(sub_mutex_);
    if (!subscription_)
        return;
    const std::vector<TopicQos> offered = offered_by_publishers(*node_, topic_);
    if (subscription_qos_outdated(qos_, offered))
        make_subscription(choose_subscription_qos(offered));
}

void RosLogViewer::unsubscribe()
{
    std::lock_guard<std::mutex> lock(sub_mutex_);
    subscription_.reset();
}

bool RosLogViewer::is_subscribed() const
{
    std::lock_guard<std::mutex> lock(sub_mutex_);
    return static_cast<bool>(subscription_);
}

// ---------------------------------------------------------------------------
// The log of a bag
// ---------------------------------------------------------------------------

void RosLogViewer::change_source(Source source, size_t capacity)
{
    set_capacity(capacity);
    std::lock_guard<std::mutex> lock(ring_mutex_);
    ring_head_ = 0;
    ring_size_ = 0;
    source_.store(source, std::memory_order_relaxed);
    source_start_.store(total_received(), std::memory_order_relaxed);
}

void RosLogViewer::show_bag()
{
    unsubscribe();
    if (source() == Source::Live)
        live_capacity_ = capacity_;
    change_source(Source::BagLoading, MAX_CAPACITY);
}

void RosLogViewer::add_recorded(const rcl_interfaces::msg::Log& msg, int64_t bag_ns)
{
    std::lock_guard<std::mutex> lock(ring_mutex_);
    LogEntry                    e = make_entry(next_seq_++,
                            msg.level,
                            msg.stamp.sec,
                            msg.stamp.nanosec,
                            static_cast<double>(bag_ns) * 1e-9,
                            msg.name,
                            msg.msg,
                            msg.file,
                            msg.function,
                            msg.line);
    e.bag_ns                      = bag_ns;
    append(std::move(e));
}

void RosLogViewer::recorded_complete()
{
    std::lock_guard<std::mutex> lock(ring_mutex_);
    if (source() == Source::BagLoading)
        source_.store(Source::Bag, std::memory_order_relaxed);
}

void RosLogViewer::show_live()
{
    if (source() == Source::Live)
        return;
    change_source(Source::Live, live_capacity_);
    subscribe(topic_);
}

// ---------------------------------------------------------------------------
// Buffer control
// ---------------------------------------------------------------------------

void RosLogViewer::set_capacity(size_t n)
{
    n = std::clamp(n, MIN_CAPACITY, MAX_CAPACITY);
    std::lock_guard<std::mutex> lock(ring_mutex_);
    if (n == capacity_)
        return;

    // Collect existing entries in order, then resize.
    std::vector<LogEntry> tmp;
    tmp.reserve(ring_size_);
    for (size_t i = 0; i < ring_size_; ++i)
        tmp.push_back(ring_[(ring_head_ - ring_size_ + i + capacity_) % capacity_]);

    capacity_ = n;
    ring_.resize(capacity_);
    ring_head_ = 0;
    ring_size_ = 0;

    // Re-insert keeping only the most recent n entries.
    const size_t keep_from = (tmp.size() > n) ? (tmp.size() - n) : 0;
    for (size_t i = keep_from; i < tmp.size(); ++i)
    {
        ring_[ring_head_] = std::move(tmp[i]);
        ring_head_        = (ring_head_ + 1) % capacity_;
        if (ring_size_ < capacity_)
            ++ring_size_;
    }
}

void RosLogViewer::clear()
{
    std::lock_guard<std::mutex> lock(ring_mutex_);
    ring_head_ = 0;
    ring_size_ = 0;
}

// ---------------------------------------------------------------------------
// Filter API
// ---------------------------------------------------------------------------

void RosLogViewer::set_filter(const LogFilter& f)
{
    filter_      = f;
    regex_dirty_ = true;
}

void RosLogViewer::maybe_recompile_regex()
{
    if (!regex_dirty_)
        return;
    regex_dirty_ = false;
    if (filter_.message_regex_str.empty())
    {
        regex_valid_ = false;
        return;
    }
    regex_valid_ = filter_.compile_regex(compiled_re_);
}

// ---------------------------------------------------------------------------
// Read API
// ---------------------------------------------------------------------------

std::vector<LogEntry> RosLogViewer::snapshot() const
{
    std::lock_guard<std::mutex> lock(ring_mutex_);
    std::vector<LogEntry>       out;
    out.reserve(ring_size_);
    for (size_t i = 0; i < ring_size_; ++i)
        out.push_back(ring_[(ring_head_ - ring_size_ + i + capacity_) % capacity_]);
    return out;
}

LogRange RosLogViewer::entries_after(uint64_t seen) const
{
    LogRange                    out;
    std::lock_guard<std::mutex> lock(ring_mutex_);
    out.end           = total_received_.load(std::memory_order_relaxed);
    out.oldest        = out.end - ring_size_;
    const size_t from = static_cast<size_t>(std::clamp(seen, out.oldest, out.end) - out.oldest);
    out.entries.reserve(ring_size_ - from);
    for (size_t i = from; i < ring_size_; ++i)
        out.entries.push_back(ring_[(ring_head_ - ring_size_ + i + capacity_) % capacity_]);
    return out;
}

std::vector<LogEntry> RosLogViewer::filtered_snapshot()
{
    maybe_recompile_regex();
    const std::regex* re =
        (regex_valid_ && !filter_.message_regex_str.empty()) ? &compiled_re_ : nullptr;

    std::lock_guard<std::mutex> lock(ring_mutex_);
    std::vector<LogEntry>       out;
    out.reserve(ring_size_);
    for (size_t i = 0; i < ring_size_; ++i)
    {
        const LogEntry& e = ring_[(ring_head_ - ring_size_ + i + capacity_) % capacity_];
        if (filter_.passes_compiled(e, re))
            out.push_back(e);
    }
    return out;
}

void RosLogViewer::for_each_filtered(const std::function<void(const LogEntry&)>& cb)
{
    maybe_recompile_regex();
    const std::regex* re =
        (regex_valid_ && !filter_.message_regex_str.empty()) ? &compiled_re_ : nullptr;

    std::lock_guard<std::mutex> lock(ring_mutex_);
    for (size_t i = 0; i < ring_size_; ++i)
    {
        const LogEntry& e = ring_[(ring_head_ - ring_size_ + i + capacity_) % capacity_];
        if (filter_.passes_compiled(e, re))
            cb(e);
    }
}

// ---------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------

size_t RosLogViewer::entry_count() const
{
    std::lock_guard<std::mutex> lock(ring_mutex_);
    return ring_size_;
}

std::array<uint32_t, 6> RosLogViewer::severity_counts() const
{
    std::array<uint32_t, 6>     counts{};
    std::lock_guard<std::mutex> lock(ring_mutex_);
    for (size_t i = 0; i < ring_size_; ++i)
    {
        const LogEntry& e   = ring_[(ring_head_ - ring_size_ + i + capacity_) % capacity_];
        const size_t    idx = static_cast<uint8_t>(e.severity) / 10;
        if (idx < counts.size())
            ++counts[idx];
    }
    return counts;
}

// ---------------------------------------------------------------------------
// Inject
// ---------------------------------------------------------------------------

void RosLogViewer::inject(LogEntry e)
{
    if (paused_.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(ring_mutex_);
    if (e.seq == 0)
        e.seq = next_seq_;
    ++next_seq_;
    append(std::move(e));
}

void RosLogViewer::append(LogEntry&& e)
{
    ring_[ring_head_] = std::move(e);
    ring_head_        = (ring_head_ + 1) % capacity_;
    if (ring_size_ < capacity_)
        ++ring_size_;
    total_received_.fetch_add(1, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// make_entry
// ---------------------------------------------------------------------------

LogEntry RosLogViewer::make_entry(uint64_t    seq,
                                  uint8_t     level,
                                  int32_t     stamp_sec,
                                  uint32_t    stamp_nanosec,
                                  double      wall_time_s,
                                  std::string node,
                                  std::string message,
                                  std::string file,
                                  std::string function,
                                  uint32_t    line)
{
    LogEntry e;
    e.seq = seq;
    e.stamp_ns =
        static_cast<int64_t>(stamp_sec) * 1'000'000'000LL + static_cast<int64_t>(stamp_nanosec);
    e.wall_time_s = wall_time_s;
    e.severity    = severity_from_rcl(level);
    e.node        = std::move(node);
    e.message     = std::move(message);
    e.file        = std::move(file);
    e.function    = std::move(function);
    e.line        = line;
    return e;
}

static double wall_time_now()
{
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void RosLogViewer::on_message(const rcl_interfaces::msg::Log& msg)
{
    if (paused_.load(std::memory_order_relaxed))
        return;

    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        seq = next_seq_++;
    }

    LogEntry                    e = make_entry(seq,
                            msg.level,
                            msg.stamp.sec,
                            msg.stamp.nanosec,
                            wall_time_now(),
                            msg.name,
                            msg.msg,
                            msg.file,
                            msg.function,
                            msg.line);
    std::lock_guard<std::mutex> lock(ring_mutex_);
    // It may have been under way when a bag was opened.
    if (source() == Source::Live)
        append(std::move(e));
}

}   // namespace spectra::adapters::ros2
