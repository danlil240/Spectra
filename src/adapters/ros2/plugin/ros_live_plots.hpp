#pragma once

// RosLivePlots — live ROS topic fields as line series in the main app's
// figures, for one window.
//
// A field of a topic ("/imu" → "linear_acceleration.x") becomes a line series
// on any axes.  Each topic has one GenericSubscriber per window over the
// process's subscription hub, so windows plotting the same topic share its
// ROS subscription.  Once per main-loop pass tick() appends what arrived to
// the series of the figures on screen, at the time the message was received
// (seconds since `origin_ns` on the node clock), breaks the line where the
// samples stopped (LiveGapDetector) and removes what is older than
// history_seconds() and not on screen.
// The first series of an axes makes it follow the newest view_seconds().
// A plot of a topic nobody publishes yet can wait for it: its line is there,
// empty, and tick() connects it when the topic appears.
//
// Series are recognised by address and Series::instance_id(); a feed whose
// series is no longer in any of the window's figures is dropped, and a topic
// with no feed left (and not started from the Data sidebar) is unsubscribed.
//
// Threading: app thread.  The arrival clock of a topic is written on the hub
// thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "data/live_gap.hpp"
#include "ros_plot_spec.hpp"

namespace rclcpp
{
class Clock;
}

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
class Series;
}   // namespace spectra

namespace spectra::adapters::ros2
{

class GenericSubscriber;
class RosCore;

// The numeric field to plot when only a topic of type `type` was named (Imu:
// linear acceleration, ...); empty when the type has none or is unknown.
std::string default_plot_field(RosCore& core, const std::string& type);

// How long live lines keep their samples unless told otherwise, in seconds.
inline constexpr double kDefaultHistorySeconds = 600.0;

class RosLivePlots
{
   public:
    // At most this many points per line, whatever the history (32 MB).
    static constexpr size_t kMaxPoints = 2'000'000;

    enum class State
    {
        Stopped,   // not subscribed
        Running,   // subscribed, a message arrived recently
        Faulted,   // subscribed, silent for longer than its usual interval allows
    };

    // `core` must be running and outlive this.  X = (receive time - origin_ns).
    RosLivePlots(RosCore& core, int64_t origin_ns);
    ~RosLivePlots();   // unsubscribes every topic first

    RosLivePlots(const RosLivePlots&)            = delete;
    RosLivePlots& operator=(const RosLivePlots&) = delete;

    // Adds field `field` of `topic` to `ax` as a live line.  Null with `error`
    // set when the topic, its type or the field is unknown.
    LineSeries* plot(const std::string& topic,
                     const std::string& field,
                     Axes&              ax,
                     std::string&       error);

    // As plot(), for a topic that may not exist yet: null only when it exists
    // and cannot be plotted.  An empty `field` is the topic's default field.
    LineSeries* plot_when_ready(const std::string& topic,
                                const std::string& field,
                                Axes&              ax,
                                std::string&       error);

    // The lines still waiting for their topic.
    struct Waiting
    {
        uint64_t    instance = 0;   // Series::instance_id()
        std::string topic;
        std::string field;
    };
    std::vector<Waiting> waiting() const;
    // Stops feeding a line (it keeps its data).
    void release(uint64_t instance);
    // What went wrong when a topic appeared, once; empty when nothing did.
    std::string take_error() { return std::exchange(error_, {}); }

    // The live lines on `figures`, in the order they were made.
    struct LivePlot
    {
        LineSeries* series = nullptr;
        RosPlotSpec spec;
        bool        waiting = false;
    };
    std::vector<LivePlot> plots(std::span<Figure* const> figures) const;
    // Shows the field of a live line as value * scale + offset, its samples so
    // far included.  False for a scale of 0 and a line that is not live.
    bool set_scale(LineSeries& line, double scale, double offset);

    // `ax` has a live line with data around time `t` of the plots.
    bool has_time(const Axes& ax, double t) const;

    // Appends what arrived to the live series of `figure`.  Returns the number
    // of samples appended.
    size_t update(Figure& figure);

    // Once per main-loop pass: drops the feeds whose series are no longer in
    // `all` (the window's figures; `shown` when empty), update() for every
    // figure (a hidden tab keeps recording), and unsubscribes topics nothing
    // uses.  True when a figure in `shown` grew (it needs a redraw).
    bool tick(std::span<Figure* const> shown, std::span<Figure* const> all = {});

    // Subscribe without plotting (the Data sidebar's start button), and stop:
    // the topic's feeds go, its series keep their data.
    bool start(const std::string& topic, std::string& error);
    void stop(const std::string& topic);

    // `now_s` on the plots' time base (see now_s()).
    State state(const std::string& topic, double now_s) const;
    // Seconds since origin_ns on the node clock.
    double now_s() const;

    size_t feed_count() const { return feeds_.size(); }
    // The time window new live axes follow (seconds).
    double view_seconds() const { return view_s_; }
    // Also for the axes of `figures` that show live lines.
    void set_view_seconds(double seconds, std::span<Figure* const> figures = {});
    // How long lines keep their samples; 0 = no limit but kMaxPoints.
    double history_seconds() const { return history_s_; }
    void   set_history_seconds(double seconds);

   private:
    // When messages of a topic arrive (hub thread writes, app thread reads).
    struct ArrivalClock
    {
        std::atomic<int64_t> last_ns{0};
        std::atomic<int64_t> interval_ns{0};
    };
    struct Topic
    {
        std::unique_ptr<GenericSubscriber> sub;
        std::shared_ptr<ArrivalClock>      clock;
        int64_t                            subscribed_ns{0};
        bool                               started{false};   // from the Data sidebar
    };
    struct Feed
    {
        uint64_t        instance = 0;   // Series::instance_id()
        RosPlotSpec     spec;
        int             extractor = -1;   // -1: waiting for the topic
        LiveGapDetector gap;
        double          last_t   = 0.0;
        bool            has_last = false;
    };

    Topic* subscribe(const std::string& topic, std::string& error);
    void   release_unused(const std::string& topic);
    void   drop_feed(std::unordered_map<const Series*, Feed>::iterator it);
    // Subscribes the feed's topic (its type is known) and starts the field.
    bool    connect(Feed& feed, std::string& error);
    void    connect_waiting(std::span<Figure* const> figures);
    void    follow_live(Axes& ax);
    size_t  pump(Series& s, Axes& ax, Feed& feed);
    int64_t node_now_ns() const;

    RosCore&                                core_;
    int64_t                                 origin_ns_;
    std::shared_ptr<rclcpp::Clock>          clock_;
    std::map<std::string, Topic>            topics_;
    std::unordered_map<const Series*, Feed> feeds_;
    double                                  view_s_;
    double                                  history_s_{kDefaultHistorySeconds};
    std::string                             error_;
};

}   // namespace spectra::adapters::ros2
