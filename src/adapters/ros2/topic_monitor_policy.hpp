#pragma once

// TopicMonitorPolicy — decides which topics are subscribed only to measure their rate.
//
// The Topic Monitor shows a rate for each row, and measuring one takes a subscription.  The
// policy keeps that to what somebody is looking at:
//   - a topic is measured while its row is on screen; a row that only flies by while the
//     list scrolls is not worth a subscription, and one that leaves the screen keeps its
//     subscription for a moment in case it comes back;
//   - at most `max_monitors` topics are measured at once;
//   - images, point clouds and the like (is_large_message_type()) are measured only on
//     request.
//
// Pure logic without ROS or ImGui.  The caller reports the rows it drew, then makes and
// drops the subscriptions that update() names.  Single thread.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace spectra::adapters::ros2
{

// What a rate cell can say about a topic.
enum class TopicRateState
{
    Measured,       // messages are counted; no message means 0 Hz
    NotMeasured,    // no subscription: not shown long enough, or the type is unknown
    LargeType,      // no subscription: a large type that nobody asked to measure
    LimitReached,   // no subscription: max_monitors topics are measured already
};

// What the metadata of a bag tells about one of its topics.
struct RecordedRate
{
    uint64_t messages{0};
    double   hz{0.0};   // 0: one message has no rate
};

// `seconds`: how long the bag is.  It does not tell the times of a single topic.
inline RecordedRate recorded_rate(uint64_t messages, double seconds)
{
    const bool rate = messages > 1 && seconds > 0.0;
    return {messages, rate ? static_cast<double>(messages - 1) / seconds : 0.0};
}

struct MonitoredTopic
{
    std::string topic;
    std::string type;

    friend bool operator==(const MonitoredTopic&, const MonitoredTopic&) = default;
};

class TopicMonitorPolicy
{
   public:
    // How many topics may be subscribed only to measure their rate.
    static constexpr size_t MAX_MONITORS = 64;

    struct Config
    {
        // A row not reported for this long is off screen.  Longer than the time between two
        // frames of a window at rest.
        double shown_timeout_s{0.6};
        double dwell_s{0.25};   // on screen this long before it is subscribed
        double grace_s{3.0};    // off screen this long before it is dropped
        size_t max_monitors{MAX_MONITORS};
        size_t max_starts_per_update{4};   // making a subscription takes milliseconds
    };

    struct Changes
    {
        std::vector<MonitoredTopic> start;
        std::vector<std::string>    stop;
    };

    TopicMonitorPolicy() = default;
    explicit TopicMonitorPolicy(const Config& config) : config_(config) {}

    // `shown` lists the rows on screen, in order of importance.  `now_s` is monotonic.  The
    // returned topics count as stopped and started, in that order (a topic whose type changed
    // can be in both); report a failed start with start_failed().
    Changes update(double now_s, std::span<const MonitoredTopic> shown);

    // The topic could not be subscribed (unknown type): do not try again until forget().
    void start_failed(const std::string& topic);

    // The topic left the graph.  Drops what is remembered about it, except a user request.
    // Returns true if it was monitored (the caller drops the subscription).
    bool forget(const std::string& topic);

    // Measure a large topic while its row is on screen, or stop doing so.
    void set_requested(const std::string& topic, bool requested);
    bool is_requested(const std::string& topic) const { return requested_.contains(topic); }

    bool   is_monitored(const std::string& topic) const;
    size_t monitored_count() const { return monitored_count_; }

    // `subscribed`: something subscribes to the topic already (a plot, the echo panel), so
    // its messages are counted whatever the policy says.
    TopicRateState state(const std::string& topic, const std::string& type, bool subscribed) const;

   private:
    struct Entry
    {
        std::string type;
        double      shown_since_s{0.0};
        double      last_shown_s{0.0};
        size_t      order{0};   // position in the last list that had it
        bool        on_screen{false};
        bool        monitored{false};
        bool        failed{false};
        bool        limited{false};   // wanted, but there is no room
    };

    bool wants_monitor(const std::string& topic, const Entry& entry) const;

    // Make room for `candidate`: an off-screen monitor first, then, for a requested topic,
    // the least important one that nobody requested.  Returns false if there is none.
    bool evict_for(const std::string& candidate, Changes& changes);

    Config                                 config_;
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_set<std::string>        requested_;
    size_t                                 monitored_count_{0};
};

}   // namespace spectra::adapters::ros2
