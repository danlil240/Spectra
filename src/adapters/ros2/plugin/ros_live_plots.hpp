#pragma once

// RosLivePlots — live ROS topic fields as line series in the main app's
// figures, for one window.
//
// A field of a topic ("/imu" → "linear_acceleration.x") becomes a line series
// on any axes.  Each topic has one GenericSubscriber per window over the
// process's subscription hub, so windows plotting the same topic share its
// ROS subscription.  Once per main-loop pass tick() appends what arrived to
// the series of the figures on screen, at the time the message was received or
// stamped (seconds since `origin_ns` on the node clock), breaks the line where the
// samples stopped (LiveGapDetector) and removes what is older than
// history_seconds() and not on screen.
// The first series of an axes makes it follow the newest view_seconds().
// A plot of a topic nobody publishes yet can wait for it: its line is there,
// empty, and tick() connects it when the topic appears.
// A line can also show one field over another (XY), or an expression over
// fields of any topics (see RosPlotSpec).
//
// Series are recognised by address and Series::instance_id(); a feed whose
// series is no longer in any of the window's figures is dropped, and a topic
// with no feed left (and not started from the Data sidebar) is unsubscribed.
//
// Threading: app thread.  The arrival clock of a topic is written on the hub
// thread.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "data/live_gap.hpp"
#include "generic_subscriber.hpp"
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

    // Adds `spec` to `ax` as a live line.  Null with `error` set when a topic,
    // its type or a field is unknown.
    LineSeries* plot(const RosPlotSpec& spec, Axes& ax, std::string& error);
    LineSeries* plot(const std::string& topic,
                     const std::string& field,
                     Axes&              ax,
                     std::string&       error);

    // As plot(), for topics that may not exist yet: null only when they exist
    // and cannot be plotted.  An empty `field` is the topic's default field.
    LineSeries* plot_when_ready(const RosPlotSpec& spec, Axes& ax, std::string& error);
    LineSeries* plot_when_ready(const std::string& topic,
                                const std::string& field,
                                Axes&              ax,
                                std::string&       error);

    // Feeds the empty `line` of `ax` instead of adding one (the line of a
    // layout), waiting for its topics.  False when it cannot be plotted.
    bool bind(LineSeries& line, Axes& ax, const RosPlotSpec& spec, std::string& error);
    // As bind(), for a line that was live and whose samples stay: they go on.
    bool resume(LineSeries& line, Axes& ax, const RosPlotSpec& spec, std::string& error);
    // Told of a live line that is no longer in the window's figures (its tab
    // went to another window, say), and of every one when this goes.
    void set_lost_handler(std::function<void(uint64_t instance, const RosPlotSpec& spec)> lost)
    {
        lost_ = std::move(lost);
    }
    // Every topic it reads has a known type.
    bool topics_known(const RosPlotSpec& spec) const;
    // What a live line shows; null for any other line.
    const RosPlotSpec* spec_of(const LineSeries& line) const;

    // The lines still waiting for their topic.
    struct Waiting
    {
        uint64_t    instance = 0;   // Series::instance_id()
        RosPlotSpec spec;
    };
    std::vector<Waiting> waiting() const;
    // Stops feeding a line (it keeps its data).
    void release(uint64_t instance);
    // What went wrong when a topic appeared, once; empty when nothing did.
    // Called on the hub thread for the first message after a tick() that is for a shown
    // figure: the window may be asleep until its next tick.  Set it before plotting.
    void        set_wake(std::function<void()> wake) { wake_ = std::move(wake); }
    std::string take_error() { return std::exchange(error_, {}); }

    // The node runs on simulated time and /clock does not move it: every message would get
    // the same time.  Samples placed by receive time are left out meanwhile.
    bool clock_stands() const { return clock_stands_; }

    // Why `ax` shows nothing yet ("Waiting for /imu"), to write over it; empty when it has
    // data or no live line.
    std::string note(const Axes& ax) const;

    // Samples of the live lines that are not shown: they came while the window was too busy
    // to take them, or after a later one.
    struct Losses
    {
        uint64_t dropped = 0;
        uint64_t late    = 0;
    };
    Losses losses() const;

    // Where X starts, on the node clock.  It may be 0 until simulated time has begun;
    // set_origin_ns() then gives it, before anything is plotted.
    int64_t origin_ns() const { return origin_ns_; }
    void    set_origin_ns(int64_t ns) { origin_ns_ = ns; }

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
    // How long a Faulted topic has been silent, in seconds; 0 for others.
    double silence(const std::string& topic, double now_s) const;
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

    // The clock that places the samples of new lines, and of the live lines on
    // `figures`; those start again, as their X moves.
    TimeSource time_source() const { return time_; }
    void       set_time_source(TimeSource source, std::span<Figure* const> figures = {});

   private:
    // When messages of a topic arrive (hub thread writes, app thread reads).
    struct ArrivalClock
    {
        std::atomic<int64_t> last_ns{0};
        std::atomic<int64_t> interval_ns{0};
        std::atomic<bool>    wake_wanted{false};   // on screen, and nothing new since tick()
    };
    struct Topic
    {
        std::unique_ptr<GenericSubscriber> sub;
        std::shared_ptr<ArrivalClock>      clock;
        int64_t                            subscribed_ns{0};
        bool                               started{false};   // from the Data sidebar
    };
    struct Input
    {
        std::string topic;
        int         extractor = -1;
    };
    struct Feed
    {
        uint64_t           instance = 0;   // Series::instance_id()
        RosPlotSpec        spec;
        std::vector<Input> inputs;   // spec.fields(); empty: waiting for a topic
        LiveGapDetector    gap;
        double             last_t   = 0.0;   // on the plots' time base
        int64_t            last_ns  = 0;     // node clock
        bool               has_last = false;
        int                behind   = 0;       // samples in a row well before last_t
        uint64_t           late     = 0;       // samples left out, as a later one was there
        bool               alive    = false;   // tick(): its series is still there
        // XY: samples whose other half has not come yet, and the time of each
        // point, for the history.
        std::deque<FieldSample> x_queue;
        std::deque<FieldSample> y_queue;
        std::deque<double>      point_times;

        std::unique_ptr<ExpressionSeries> expression;

        bool waiting() const { return inputs.empty(); }
        void restart();   // forgets the samples so far
    };

    // Sees whether simulated time stands (see clock_stands()).
    void look_at_clock();
    // `sample` came while it stood.
    bool held(const Feed& feed, const FieldSample& sample) const;
    // The live windows go on with the clock while no topic of their axes sends.  True when
    // a figure of `shown` needs a redraw for it.
    bool follow_clock(std::span<Figure* const> shown, std::span<Figure* const> all);

    Topic* subscribe(const std::string& topic, std::string& error);
    // The next message of each topic that `figure` plots calls the wake function.
    void want_wake(Figure& figure);
    void release_unused(const std::string& topic);
    void drop_feed(std::unordered_map<const Series*, Feed>::iterator it);
    void release_unused(const std::vector<std::string>& topics);
    // A feed for `spec` on `ax`, connected when its topics are known.
    bool make_feed(const RosPlotSpec& spec, const Axes& ax, Feed& feed, std::string& error);
    void attach(LineSeries& line, Axes& ax, Feed feed);
    // Subscribes the feed's topics (their types are known), starts the fields.
    bool   connect(Feed& feed, std::string& error);
    void   connect_waiting(std::span<Figure* const> figures);
    void   follow_live(Axes& ax);
    size_t pump(LineSeries& s, Axes& ax, Feed& feed);
    size_t pump_time(LineSeries& s, Feed& feed);
    size_t pump_xy(LineSeries& s, Feed& feed);
    size_t pump_expression(LineSeries& s, Feed& feed);
    // A sample at `x` can go after the last one.  Time going back clears the
    // line first; a late sample is left out (false).
    bool    in_order(LineSeries& s, Feed& feed, double x);
    void    append(LineSeries& s, Feed& feed, double x, double y);
    double  sample_time(const FieldSample& sample, TimeSource source) const;
    int64_t node_now_ns() const;

    RosCore&                                core_;
    int64_t                                 origin_ns_;
    std::shared_ptr<rclcpp::Clock>          clock_;
    std::map<std::string, Topic>            topics_;
    std::unordered_map<const Series*, Feed> feeds_;
    double                                  view_s_;
    bool                                    clock_stands_{false};
    int64_t                                 clock_ns_{0};   // when the clock last moved
    std::chrono::steady_clock::time_point   clock_moved_{};
    std::chrono::steady_clock::time_point   silent_frame_{};
    double                                  history_s_{kDefaultHistorySeconds};
    TimeSource                              time_{TimeSource::Receive};
    std::string                             error_;
    std::map<uint64_t, std::string>         failed_;   // lines that got no feed, and why

    std::function<void(uint64_t, const RosPlotSpec&)> lost_;
    std::function<void()>                             wake_;
};

}   // namespace spectra::adapters::ros2
