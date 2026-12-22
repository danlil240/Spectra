#include "ros_live_plots.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <rclcpp/rclcpp.hpp>
#include <set>
#include <utility>
#include <vector>

#include "default_plot_field.hpp"
#include "generic_subscriber.hpp"
#include "message_introspector.hpp"
#include "ros2_bridge.hpp"
#include "ros_core.hpp"
#include "ros_start_config.hpp"

namespace spectra::adapters::ros2
{

namespace
{

constexpr int64_t kNsPerS = 1'000'000'000;

// Silence longer than this (and kGapFactor usual intervals) faults a topic,
// the same rule that breaks its lines.
constexpr double kMinSilenceS   = LiveGapDetector::kMinGapS;
constexpr double kSilenceFactor = LiveGapDetector::kGapFactor;

template <class Fn>
void for_each_axes(Figure& figure, Fn&& fn)
{
    for (auto& axp : figure.axes_mut())
    {
        if (!axp)
            continue;
        fn(*axp);
        if (Axes* twin = axp->twin())
            fn(*twin);
    }
}

std::string line_label(const std::string& topic, const std::string& field)
{
    return field.empty() ? topic : topic + "/" + field;
}

}   // namespace

std::string default_plot_field(RosCore& core, const std::string& type)
{
    std::vector<PlotFieldCandidate> candidates;
    MessageIntrospector*            intr = core.introspector();
    if (const auto schema = (intr && !type.empty()) ? intr->introspect(type) : nullptr)
    {
        for (const std::string& path : schema->numeric_paths())
        {
            const FieldDescriptor* fd = schema->find_field(path);
            const bool             floating =
                fd && (fd->type == FieldType::Float32 || fd->type == FieldType::Float64);
            candidates.push_back({path, floating});
        }
    }
    return pick_default_plot_field(candidates);
}

RosLivePlots::RosLivePlots(RosCore& core, int64_t origin_ns)
    : core_(core), origin_ns_(origin_ns), view_s_(kDefaultViewSeconds)
{
    if (Ros2Bridge* bridge = core_.bridge(); bridge && bridge->node())
        clock_ = bridge->node()->get_clock();
}

RosLivePlots::~RosLivePlots()
{
    feeds_.clear();
    topics_.clear();   // each subscriber waits for its callbacks
}

int64_t RosLivePlots::node_now_ns() const
{
    return clock_ ? clock_->now().nanoseconds() : origin_ns_;
}

double RosLivePlots::now_s() const
{
    return static_cast<double>(node_now_ns() - origin_ns_) / static_cast<double>(kNsPerS);
}

RosLivePlots::Topic* RosLivePlots::subscribe(const std::string& topic, std::string& error)
{
    if (auto it = topics_.find(topic); it != topics_.end() && it->second.sub)
        return &it->second;

    Ros2Bridge* bridge = core_.bridge();
    if (!bridge || !bridge->hub() || !core_.introspector())
    {
        error = "ROS 2 is not running";
        return nullptr;
    }
    const std::string type = core_.topic_type(topic);
    if (type.empty())
    {
        error = "Unknown ROS topic " + topic;
        return nullptr;
    }

    Topic t;
    t.sub = std::make_unique<GenericSubscriber>(*bridge->hub(), topic, type, *core_.introspector());
    t.clock = std::make_shared<ArrivalClock>();
    // When messages arrive, for the topic's state.  Hub thread; one writer.
    t.sub->set_message_callback(
        [arrival = t.clock, clock = clock_](const SubscriberStats&)
        {
            if (!clock)
                return;
            const int64_t now  = clock->now().nanoseconds();
            const int64_t last = arrival->last_ns.exchange(now, std::memory_order_relaxed);
            if (last <= 0 || now <= last)
                return;
            const double dt       = static_cast<double>(now - last);
            const double interval = static_cast<double>(arrival->interval_ns.load());
            double       next     = dt;
            if (interval > 0.0)
            {
                // As LiveGapDetector learns it: an outage counts weakly.
                const bool gap = dt > std::max(kMinSilenceS * kNsPerS, kSilenceFactor * interval);
                next = gap ? std::max(interval, dt / kSilenceFactor) : 0.8 * interval + 0.2 * dt;
            }
            arrival->interval_ns.store(static_cast<int64_t>(next), std::memory_order_relaxed);
        });
    if (!t.sub->start())
    {
        error = "The ROS type " + type + " is not available on this machine";
        return nullptr;
    }
    t.subscribed_ns      = node_now_ns();
    Topic& stored        = topics_[topic];
    stored.sub           = std::move(t.sub);
    stored.clock         = std::move(t.clock);
    stored.subscribed_ns = t.subscribed_ns;
    return &stored;
}

void RosLivePlots::release_unused(const std::string& topic)
{
    auto it = topics_.find(topic);
    if (it == topics_.end() || it->second.started)
        return;
    for (const auto& [series, feed] : feeds_)
    {
        if (feed.topic == topic)
            return;
    }
    topics_.erase(it);
}

void RosLivePlots::drop_feed(std::unordered_map<const Series*, Feed>::iterator it)
{
    const std::string topic = it->second.topic;
    if (auto t = topics_.find(topic);
        it->second.extractor >= 0 && t != topics_.end() && t->second.sub)
        t->second.sub->remove_field(it->second.extractor);
    feeds_.erase(it);
}

void RosLivePlots::set_view_seconds(double seconds)
{
    view_s_ = std::clamp(seconds, kMinViewSeconds, kMaxViewSeconds);
}

void RosLivePlots::follow_live(Axes& ax)
{
    if (ax.xlabel().empty())
        ax.xlabel("Time (s)");
    ax.presented_buffer(static_cast<float>(view_s_));
}

bool RosLivePlots::connect(Feed& feed, std::string& error)
{
    Topic* t = subscribe(feed.topic, error);
    if (!t)
        return false;
    if (feed.field.empty())
        feed.field = default_plot_field(core_, core_.topic_type(feed.topic));
    feed.extractor = feed.field.empty() ? -1 : t->sub->add_field(feed.field);
    if (feed.extractor >= 0)
        return true;
    error = feed.field.empty() ? "No numeric field to plot in " + feed.topic
                               : "No numeric field " + feed.field + " in " + feed.topic;
    release_unused(feed.topic);
    return false;
}

LineSeries* RosLivePlots::plot(const std::string& topic,
                               const std::string& field,
                               Axes&              ax,
                               std::string&       error)
{
    if (core_.topic_type(topic).empty())
    {
        error = "Unknown ROS topic " + topic;
        return nullptr;
    }
    return plot_when_ready(topic, field, ax, error);
}

LineSeries* RosLivePlots::plot_when_ready(const std::string& topic,
                                          const std::string& field,
                                          Axes&              ax,
                                          std::string&       error)
{
    Feed feed;
    feed.topic = topic;
    feed.field = field;
    if (!core_.topic_type(topic).empty() && !connect(feed, error))
        return nullptr;

    const bool  first = ax.series().empty();
    LineSeries& line  = ax.line();
    line.label(line_label(topic, feed.field));
    feed.instance = line.instance_id();
    feeds_[&line] = std::move(feed);
    if (first)
        follow_live(ax);
    ax.auto_fit();
    return &line;
}

std::vector<RosLivePlots::Waiting> RosLivePlots::waiting() const
{
    std::vector<Waiting> out;
    for (const auto& [series, feed] : feeds_)
    {
        if (feed.extractor < 0)
            out.push_back({feed.instance, feed.topic, feed.field});
    }
    return out;
}

void RosLivePlots::release(uint64_t instance)
{
    for (auto it = feeds_.begin(); it != feeds_.end(); ++it)
    {
        if (it->second.instance != instance)
            continue;
        const std::string topic = it->second.topic;
        drop_feed(it);
        release_unused(topic);
        return;
    }
}

void RosLivePlots::connect_waiting(std::span<Figure* const> figures)
{
    for (auto it = feeds_.begin(); it != feeds_.end();)
    {
        Feed& feed = it->second;
        if (feed.extractor >= 0 || core_.topic_type(feed.topic).empty())
        {
            ++it;
            continue;
        }
        const bool  named = !feed.field.empty();
        std::string error;
        if (!connect(feed, error))
        {
            error_ = error;
            it     = feeds_.erase(it);
            continue;
        }
        if (!named)
        {
            // The line was named after its topic until the field was known.
            for (Figure* fig : figures)
            {
                if (!fig)
                    continue;
                for_each_axes(*fig,
                              [&](Axes& ax)
                              {
                                  for (const auto& sp : ax.series())
                                  {
                                      if (sp.get() == it->first && sp->label() == feed.topic)
                                          sp->label(line_label(feed.topic, feed.field));
                                  }
                              });
            }
        }
        ++it;
    }
}

size_t RosLivePlots::pump(Series& s, Feed& feed)
{
    auto t = topics_.find(feed.topic);
    if (t == topics_.end() || !t->second.sub)
        return 0;

    constexpr double             nan = std::numeric_limits<double>::quiet_NaN();
    std::array<FieldSample, 256> batch;
    size_t                       added = 0;
    size_t                       n     = 0;
    while ((n = t->second.sub->pop_bulk(feed.extractor, batch.data(), batch.size())) > 0)
    {
        for (size_t i = 0; i < n; ++i)
        {
            const double x = static_cast<double>(batch[i].timestamp_ns - origin_ns_)
                             / static_cast<double>(kNsPerS);
            if (feed.has_last && x < feed.last_t)
                continue;   // out of order: the series keeps its X sorted
            if (feed.gap.gap_before(x) && feed.has_last)
                s.append(0.5 * (feed.last_t + x), nan);   // a break in the line
            s.append(x, batch[i].value);
            feed.last_t   = x;
            feed.has_last = true;
            ++added;
        }
        if (n < batch.size())
            break;
    }
    if (added > 0)
        s.erase_before(feed.last_t - history_seconds());
    return added;
}

size_t RosLivePlots::update(Figure& figure)
{
    if (feeds_.empty())
        return 0;
    size_t added = 0;
    for_each_axes(figure,
                  [&](Axes& ax)
                  {
                      for (const auto& sp : ax.series())
                      {
                          const auto it = feeds_.find(sp.get());
                          if (it == feeds_.end())
                              continue;
                          if (it->second.instance != sp->instance_id())
                          {
                              drop_feed(it);   // another series now lives at that address
                              continue;
                          }
                          added += pump(*sp, it->second);
                      }
                  });
    return added;
}

bool RosLivePlots::tick(std::span<Figure* const> shown, std::span<Figure* const> all)
{
    if (feeds_.empty() && topics_.empty())
        return false;

    // Feeds whose series is gone (removed, or its figure closed).
    if (!feeds_.empty())
    {
        std::set<std::pair<const Series*, uint64_t>> alive;
        for (Figure* fig : all.empty() ? shown : all)
        {
            if (!fig)
                continue;
            for_each_axes(*fig,
                          [&](Axes& ax)
                          {
                              for (const auto& sp : ax.series())
                                  alive.emplace(sp.get(), sp->instance_id());
                          });
        }
        std::vector<std::string> touched;
        for (auto it = feeds_.begin(); it != feeds_.end();)
        {
            if (alive.count({it->first, it->second.instance}) != 0)
            {
                ++it;
                continue;
            }
            touched.push_back(it->second.topic);
            auto gone = it++;
            drop_feed(gone);
        }
        for (const std::string& topic : touched)
            release_unused(topic);
        connect_waiting(all.empty() ? shown : all);
    }

    // Every figure records, shown or not (a hidden tab must not lose data);
    // only a shown figure that grew asks for a redraw.
    auto is_shown = [&](const Figure* fig)
    { return std::find(shown.begin(), shown.end(), fig) != shown.end(); };
    bool redraw = false;
    for (Figure* fig : all.empty() ? shown : all)
    {
        if (fig && update(*fig) > 0 && is_shown(fig))
            redraw = true;
    }
    for (Figure* fig : shown)   // shown but not listed in `all`
    {
        if (fig && !all.empty() && std::find(all.begin(), all.end(), fig) == all.end()
            && update(*fig) > 0)
            redraw = true;
    }
    return redraw;
}

bool RosLivePlots::start(const std::string& topic, std::string& error)
{
    Topic* t = subscribe(topic, error);
    if (!t)
        return false;
    t->started = true;
    return true;
}

void RosLivePlots::stop(const std::string& topic)
{
    for (auto it = feeds_.begin(); it != feeds_.end();)
    {
        if (it->second.topic == topic)
            it = feeds_.erase(it);
        else
            ++it;
    }
    topics_.erase(topic);
}

RosLivePlots::State RosLivePlots::state(const std::string& topic, double now_s) const
{
    const auto it = topics_.find(topic);
    if (it == topics_.end() || !it->second.sub || !it->second.sub->is_running())
        return State::Stopped;
    const Topic&  t       = it->second;
    const int64_t last_ns = t.clock->last_ns.load(std::memory_order_relaxed);
    const int64_t since   = last_ns > 0 ? last_ns : t.subscribed_ns;
    const double  silent  = now_s - static_cast<double>(since - origin_ns_) / kNsPerS;
    const double  interval =
        static_cast<double>(t.clock->interval_ns.load(std::memory_order_relaxed)) / kNsPerS;
    return silent > std::max(kMinSilenceS, kSilenceFactor * interval) ? State::Faulted
                                                                      : State::Running;
}

}   // namespace spectra::adapters::ros2
