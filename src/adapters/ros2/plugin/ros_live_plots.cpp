#include "ros_live_plots.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <rclcpp/rclcpp.hpp>
#include <utility>
#include <vector>

#include "default_plot_field.hpp"
#include "figure_lines.hpp"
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

// The node clock going back further than this is a restart, not jitter.
constexpr int64_t kClockRestartNs = kNsPerS;
// Header stamps (of a looping bag, say) can go back while the clock does not.
// One late message may too, so it takes this many in a row.
constexpr double kStampRestartS       = 1.0;
constexpr int    kStampRestartSamples = 3;

// Simulated time that has not moved for so long stands still, and is not only slow.
constexpr std::chrono::seconds      kClockStands{2};
constexpr std::chrono::milliseconds kSilentFrame{100};

std::string missing_type_text(const std::string& type)
{
    return "The ROS type " + type + " is not installed on this machine";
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
    if (lost_)
    {
        for (const auto& [series, feed] : feeds_)
            lost_(feed.instance, feed.spec);
    }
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

void RosLivePlots::look_at_clock()
{
    if (!clock_ || !clock_->ros_time_is_active())
        return;
    const int64_t now    = node_now_ns();
    const auto    steady = std::chrono::steady_clock::now();
    if (now != clock_ns_ || clock_moved_ == std::chrono::steady_clock::time_point{})
    {
        clock_ns_    = now;
        clock_moved_ = steady;
    }
    // At 0 it was never published.
    clock_stands_ = now == 0 || steady - clock_moved_ > kClockStands;
}

bool RosLivePlots::held(const Feed& feed, const FieldSample& sample) const
{
    return (sample.receive_ns <= 0 || (clock_stands_ && sample.receive_ns == clock_ns_))
           && (feed.spec.time == TimeSource::Receive || sample.stamp_ns <= 0);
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
        [arrival = t.clock, clock = clock_, wake = wake_](const SubscriberStats&)
        {
            if (wake && arrival->wake_wanted.exchange(false, std::memory_order_acq_rel))
                wake();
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
        error = missing_type_text(type);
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
        const std::vector<std::string> used = feed.spec.topics();
        if (std::find(used.begin(), used.end(), topic) != used.end())
            return;
    }
    topics_.erase(it);
}

void RosLivePlots::release_unused(const std::vector<std::string>& topics)
{
    for (const std::string& topic : topics)
        release_unused(topic);
}

void RosLivePlots::drop_feed(std::unordered_map<const Series*, Feed>::iterator it)
{
    for (const Input& in : it->second.inputs)
    {
        if (auto t = topics_.find(in.topic); t != topics_.end() && t->second.sub)
            t->second.sub->remove_field(in.extractor);
    }
    feeds_.erase(it);
}

void RosLivePlots::Feed::restart()
{
    gap.reset();
    has_last = false;
    behind   = 0;
    x_queue.clear();
    y_queue.clear();
    point_times.clear();
    if (expression)
        expression->reset();
}

void RosLivePlots::set_view_seconds(double seconds, std::span<Figure* const> figures)
{
    if (!std::isfinite(seconds))
        return;
    view_s_ = std::clamp(seconds, kMinViewSeconds, kMaxViewSeconds);
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        for_each_axes(*fig,
                      [&](Axes& ax)
                      {
                          const auto live = [&](const auto& sp)
                          { return feeds_.count(sp.get()) != 0; };
                          if (ax.has_presented_buffer()
                              && std::any_of(ax.series().begin(), ax.series().end(), live))
                              ax.presented_buffer(static_cast<float>(view_s_));
                      });
    }
}

void RosLivePlots::set_history_seconds(double seconds)
{
    if (std::isfinite(seconds))
        history_s_ = std::max(0.0, seconds);
}

void RosLivePlots::set_time_source(TimeSource source, std::span<Figure* const> figures)
{
    time_ = source;
    for (const LivePlot& plot : plots(figures))
    {
        Feed& feed = feeds_.at(plot.series);
        if (feed.spec.time == source)
            continue;
        feed.spec.time = source;
        plot.series->set_data_binding(plot_binding(feed.spec));
        if (feed.spec.is_xy())
            continue;
        feed.restart();
        plot.series->set_x(std::span<const double>{});
        plot.series->set_y(std::span<const double>{});
    }
}

std::vector<RosLivePlots::LivePlot> RosLivePlots::plots(std::span<Figure* const> figures) const
{
    std::vector<LivePlot> out;
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        for_each_axes(
            *fig,
            [&](Axes& ax)
            {
                for (const auto& sp : ax.series())
                {
                    const auto it   = feeds_.find(sp.get());
                    auto*      line = dynamic_cast<LineSeries*>(sp.get());
                    if (line && it != feeds_.end() && it->second.instance == line->instance_id())
                        out.push_back({line, it->second.spec, it->second.waiting()});
                }
            });
    }
    std::sort(out.begin(),
              out.end(),
              [](const LivePlot& a, const LivePlot& b)
              { return a.series->instance_id() < b.series->instance_id(); });
    return out;
}

bool RosLivePlots::has_time(const Axes& ax, double t) const
{
    if (ax.twin() && has_time(*ax.twin(), t))
        return true;
    for (const auto& sp : ax.series())
    {
        const auto* line = dynamic_cast<const LineSeries*>(sp.get());
        const auto  it   = feeds_.find(sp.get());
        if (!line || it == feeds_.end() || it->second.instance != line->instance_id()
            || line->point_count() == 0 || it->second.spec.is_xy())
            continue;
        if (t >= line->x_offset() - line->time_shift() + line->x_at(0) && t <= it->second.last_t)
            return true;
    }
    return false;
}

bool RosLivePlots::set_scale(LineSeries& line, double scale, double offset)
{
    const auto it = feeds_.find(&line);
    if (it == feeds_.end() || it->second.instance != line.instance_id()
        || !valid_scale(scale, offset))
        return false;
    RosPlotSpec& spec = it->second.spec;
    if (scale == spec.scale && offset == spec.offset)
        return true;

    if (const size_t count = line.point_count(); count > 0)
    {
        std::vector<double> y(count);
        for (size_t i = 0; i < count; ++i)
            y[i] = (line.y_offset() + line.y_at(i) - spec.offset) / spec.scale * scale + offset;
        line.set_y(std::span<const double>(y));
    }
    const bool own_name = line.label() == plot_label(spec);
    spec.scale          = scale;
    spec.offset         = offset;
    if (own_name)   // a name the user gave stays
        line.label(plot_label(spec));
    line.set_data_binding(plot_binding(spec));
    return true;
}

void RosLivePlots::follow_live(Axes& ax)
{
    if (ax.xlabel().empty())
        ax.xlabel("Time (s)");
    ax.presented_buffer(static_cast<float>(view_s_));
}

bool RosLivePlots::topics_known(const RosPlotSpec& spec) const
{
    const std::vector<std::string> topics = spec.topics();
    return std::none_of(topics.begin(),
                        topics.end(),
                        [&](const std::string& t) { return core_.topic_type(t).empty(); });
}

bool RosLivePlots::connect(Feed& feed, std::string& error)
{
    RosPlotSpec& spec = feed.spec;
    if (!spec.is_expression() && spec.field.empty())
    {
        spec.field = default_plot_field(core_, core_.topic_type(spec.topic));
        if (spec.field.empty())
        {
            const std::string type = core_.topic_type(spec.topic);
            error                  = core_.introspector() && core_.introspector()->introspect(type)
                                         ? "No numeric field to plot in " + spec.topic
                                         : missing_type_text(type);
            return false;
        }
    }
    std::vector<Input> inputs;
    for (const auto& [topic, field] : spec.fields())
    {
        Topic*    t  = subscribe(topic, error);
        const int id = t ? t->sub->add_field(field) : -1;
        if (id >= 0)
        {
            inputs.push_back({topic, id});
            continue;
        }
        if (t)
            error = "No numeric field " + field + " in " + topic;
        for (const Input& in : inputs)
            topics_.at(in.topic).sub->remove_field(in.extractor);
        release_unused(spec.topics());
        return false;
    }
    feed.inputs = std::move(inputs);
    return true;
}

LineSeries* RosLivePlots::plot(const std::string& topic,
                               const std::string& field,
                               Axes&              ax,
                               std::string&       error)
{
    return plot({.topic = topic, .field = field, .time = time_}, ax, error);
}

LineSeries* RosLivePlots::plot(const RosPlotSpec& spec, Axes& ax, std::string& error)
{
    for (const std::string& topic : spec.topics())
    {
        if (core_.topic_type(topic).empty())
        {
            error = "Unknown ROS topic " + topic;
            return nullptr;
        }
    }
    return plot_when_ready(spec, ax, error);
}

LineSeries* RosLivePlots::plot_when_ready(const std::string& topic,
                                          const std::string& field,
                                          Axes&              ax,
                                          std::string&       error)
{
    return plot_when_ready({.topic = topic, .field = field, .time = time_}, ax, error);
}

LineSeries* RosLivePlots::plot_when_ready(const RosPlotSpec& spec, Axes& ax, std::string& error)
{
    Feed       feed;
    const bool first = ax.series().empty();
    if (!make_feed(spec, ax, feed, error))
        return nullptr;
    if (LineSeries* shown = same_line(ax, feed.spec, [this](LineSeries& l) { return spec_of(l); }))
        return shown;
    LineSeries& line = ax.line();
    line.label(plot_label(feed.spec));
    if (first && !spec.is_xy())
        follow_live(ax);
    attach(line, ax, std::move(feed));
    ax.auto_fit();
    return &line;
}

bool RosLivePlots::bind(LineSeries& line, Axes& ax, const RosPlotSpec& spec, std::string& error)
{
    release(line.instance_id());
    Feed feed;
    if (!make_feed(spec, ax, feed, error))
        return false;
    const bool only_live =
        std::all_of(ax.series().begin(),
                    ax.series().end(),
                    [&](const auto& s) { return s.get() == &line || feeds_.count(s.get()) != 0; });
    if (only_live && !spec.is_xy() && !ax.has_presented_buffer())
        follow_live(ax);
    if (line.label().empty())
        line.label(plot_label(feed.spec));
    attach(line, ax, std::move(feed));
    return true;
}

bool RosLivePlots::resume(LineSeries& line, Axes& ax, const RosPlotSpec& spec, std::string& error)
{
    if (!bind(line, ax, spec, error))
        return false;
    const size_t count = line.point_count();
    Feed&        feed  = feeds_.at(&line);
    if (count == 0)
        return true;
    if (spec.is_xy())
    {
        feed.point_times.assign(count, now_s());
        return true;
    }
    const double x_offset = line.x_offset() - line.time_shift();
    // The rate of the last samples, for the gap until the next one.
    for (size_t i = count - std::min<size_t>(count, 16); i < count; ++i)
        feed.gap.gap_before(x_offset + line.x_at(i));
    feed.last_t   = x_offset + line.x_at(count - 1);
    feed.has_last = true;
    return true;
}

const RosPlotSpec* RosLivePlots::spec_of(const LineSeries& line) const
{
    const auto it = feeds_.find(&line);
    return it != feeds_.end() && it->second.instance == line.instance_id() ? &it->second.spec
                                                                           : nullptr;
}

void RosLivePlots::attach(LineSeries& line, Axes& ax, Feed feed)
{
    if (feed.spec.is_xy())
    {
        if (ax.xlabel().empty())
            ax.xlabel(feed.spec.x_field);
        if (ax.ylabel().empty())
            ax.ylabel(feed.spec.field);
    }
    feed.instance = line.instance_id();
    failed_.erase(feed.instance);
    line.set_data_binding(plot_binding(feed.spec));
    feeds_[&line] = std::move(feed);
}

bool RosLivePlots::make_feed(const RosPlotSpec& spec,
                             const Axes&        ax,
                             Feed&              feed,
                             std::string&       error)
{
    feed.spec = spec;
    if (spec.is_expression())
    {
        feed.expression              = std::make_unique<ExpressionSeries>();
        const CompileResult compiled = feed.expression->compile(spec.expression);
        if (!compiled.ok || spec.inputs.empty()
            || feed.expression->variables().size() != spec.inputs.size())
        {
            error = !compiled.ok ? compiled.error
                                 : "The expression needs a topic and field for each $variable";
            return false;
        }
    }
    for (const auto& sp : ax.series())
    {
        const auto it = feeds_.find(sp.get());
        if (it != feeds_.end() && it->second.spec.is_xy() != spec.is_xy())
        {
            error = "Lines over time and XY lines need plots of their own";
            return false;
        }
    }
    return !topics_known(spec) || connect(feed, error);
}

std::vector<RosLivePlots::Waiting> RosLivePlots::waiting() const
{
    std::vector<Waiting> out;
    for (const auto& [series, feed] : feeds_)
    {
        if (feed.waiting())
            out.push_back({feed.instance, feed.spec});
    }
    return out;
}

void RosLivePlots::release(uint64_t instance)
{
    for (auto it = feeds_.begin(); it != feeds_.end(); ++it)
    {
        if (it->second.instance != instance)
            continue;
        const std::vector<std::string> topics = it->second.spec.topics();
        drop_feed(it);
        release_unused(topics);
        return;
    }
}

void RosLivePlots::connect_waiting(std::span<Figure* const> figures)
{
    for (auto it = feeds_.begin(); it != feeds_.end();)
    {
        Feed& feed = it->second;
        if (!feed.waiting() || !topics_known(feed.spec))
        {
            ++it;
            continue;
        }
        const bool        named = feed.spec.is_expression() || !feed.spec.field.empty();
        const std::string name  = plot_label(feed.spec);
        std::string       error;
        if (!connect(feed, error))
        {
            const std::vector<std::string> topics = feed.spec.topics();
            error_                                = error;
            failed_[feed.instance]                = error;
            it                                    = feeds_.erase(it);
            release_unused(topics);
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
                                      if (sp.get() != it->first)
                                          continue;
                                      sp->set_data_binding(plot_binding(feed.spec));
                                      if (sp->label() == name)
                                          sp->label(plot_label(feed.spec));
                                  }
                              });
            }
        }
        ++it;
    }
}

double RosLivePlots::sample_time(const FieldSample& sample, TimeSource source) const
{
    const int64_t ns = choose_sample_time_ns(source, sample.stamp_ns, sample.receive_ns);
    return static_cast<double>(ns - origin_ns_) / static_cast<double>(kNsPerS);
}

bool RosLivePlots::in_order(LineSeries& s, Feed& feed, double x)
{
    if (!feed.has_last || x >= feed.last_t)
    {
        feed.behind = 0;
        return true;
    }
    if (x + kStampRestartS >= feed.last_t)
        feed.behind = 0;
    else if (++feed.behind >= kStampRestartSamples)
    {
        // Not Feed::restart(): an expression keeps the values it holds.
        feed.gap.reset();
        feed.has_last = false;
        feed.behind   = 0;
        s.set_x(std::span<const double>{});
        s.set_y(std::span<const double>{});
        return true;
    }
    ++feed.late;
    return false;
}

std::string RosLivePlots::note(const Axes& ax) const
{
    std::string text;
    for (const auto& sp : ax.series())
    {
        const auto* line = dynamic_cast<const LineSeries*>(sp.get());
        if (!line)
            continue;
        if (line->point_count() > 0)
            return {};
        if (!text.empty())
            continue;
        if (const auto why = failed_.find(line->instance_id()); why != failed_.end())
            text = why->second;
        const auto it = feeds_.find(sp.get());
        if (it == feeds_.end() || it->second.instance != line->instance_id())
            continue;
        if (clock_stands_ && it->second.spec.time == TimeSource::Receive)
        {
            text = "Waiting for /clock: simulated time stands still";
            continue;
        }
        for (const std::string& topic : it->second.spec.topics())
        {
            if (it->second.waiting() && core_.topic_type(topic).empty())
                text = "Waiting for " + topic;
            const auto t = topics_.find(topic);
            if (t != topics_.end() && t->second.clock && t->second.clock->last_ns.load() <= 0
                && node_now_ns() - t->second.subscribed_ns > kNsPerS)
                text = "No message on " + topic + " yet";
        }
    }
    return text;
}

RosLivePlots::Losses RosLivePlots::losses() const
{
    Losses out;
    for (const auto& [name, topic] : topics_)
        out.dropped += topic.sub ? topic.sub->stats().samples_dropped : 0;
    for (const auto& [series, feed] : feeds_)
        out.late += feed.late;
    return out;
}

void RosLivePlots::append(LineSeries& s, Feed& feed, double x, double y)
{
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    if (feed.gap.gap_before(x) && feed.has_last)
        s.append(0.5 * (feed.last_t + x), nan);   // a break in the line
    s.append(x, y * feed.spec.scale + feed.spec.offset);
    feed.last_t   = x;
    feed.has_last = true;
}

size_t RosLivePlots::pump_time(LineSeries& s, Feed& feed)
{
    GenericSubscriber&           sub = *topics_.at(feed.inputs[0].topic).sub;
    std::array<FieldSample, 256> batch;
    size_t                       added = 0;
    size_t                       n     = 0;
    do
    {
        n = sub.pop_bulk(feed.inputs[0].extractor, batch.data(), batch.size());
        for (size_t i = 0; i < n; ++i)
        {
            if (held(feed, batch[i]))
                continue;
            if (feed.has_last && batch[i].receive_ns + kClockRestartNs < feed.last_ns)
            {
                // Simulated time began again (a restarted simulation, a
                // looped bag): so does the line.
                feed.restart();
                s.set_x(std::span<const double>{});
                s.set_y(std::span<const double>{});
            }
            feed.last_ns   = batch[i].receive_ns;
            const double x = sample_time(batch[i], feed.spec.time);
            if (!in_order(s, feed, x))
                continue;   // the series keeps its X sorted
            append(s, feed, x, batch[i].value);
            ++added;
        }
    } while (n == batch.size());
    return added;
}

size_t RosLivePlots::pump_xy(LineSeries& s, Feed& feed)
{
    GenericSubscriber&           sub = *topics_.at(feed.inputs[0].topic).sub;
    std::array<FieldSample, 256> batch;
    std::deque<FieldSample>*     queues[] = {&feed.x_queue, &feed.y_queue};
    for (size_t k = 0; k < 2; ++k)
    {
        size_t n = 0;
        do
        {
            n = sub.pop_bulk(feed.inputs[k].extractor, batch.data(), batch.size());
            queues[k]->insert(queues[k]->end(), batch.begin(), batch.begin() + n);
        } while (n == batch.size());
    }
    // A pair is two samples of one message; a message without one of the
    // fields (a shorter array) gives no point.
    size_t added = 0;
    while (!feed.x_queue.empty() && !feed.y_queue.empty())
    {
        const FieldSample x = feed.x_queue.front();
        const FieldSample y = feed.y_queue.front();
        if (x.receive_ns <= y.receive_ns)
            feed.x_queue.pop_front();
        if (y.receive_ns <= x.receive_ns)
            feed.y_queue.pop_front();
        if (x.receive_ns != y.receive_ns)
            continue;
        s.append(x.value, y.value * feed.spec.scale + feed.spec.offset);
        feed.last_t = sample_time(y, TimeSource::Receive);
        feed.point_times.push_back(feed.last_t);
        ++added;
    }
    return added;
}

size_t RosLivePlots::pump_expression(LineSeries& s, Feed& feed)
{
    // Everything that arrived goes in before anything is evaluated, so the
    // time order across the topics is respected.
    std::array<FieldSample, 256> batch;
    for (size_t k = 0; k < feed.inputs.size(); ++k)
    {
        GenericSubscriber& sub = *topics_.at(feed.inputs[k].topic).sub;
        size_t             n   = 0;
        do
        {
            n = sub.pop_bulk(feed.inputs[k].extractor, batch.data(), batch.size());
            for (size_t i = 0; i < n; ++i)
            {
                if (!held(feed, batch[i]))
                    feed.expression->push(k, sample_time(batch[i], feed.spec.time), batch[i].value);
            }
        } while (n == batch.size());
    }
    std::vector<ExpressionPoint> points;
    feed.expression->evaluate_pending(points);
    size_t added = 0;
    for (const ExpressionPoint& p : points)
    {
        if (!in_order(s, feed, p.t))
            continue;
        append(s, feed, p.t, p.value);
        ++added;
    }
    return added;
}

size_t RosLivePlots::pump(LineSeries& s, Axes& ax, Feed& feed)
{
    if (feed.waiting())
        return 0;
    const size_t added = feed.spec.is_expression() ? pump_expression(s, feed)
                         : feed.spec.is_xy()       ? pump_xy(s, feed)
                                                   : pump_time(s, feed);
    if (added == 0)
        return 0;
    if (history_s_ > 0.0)
    {
        double keep_from = feed.last_t - std::max(history_s_, view_s_);
        if (feed.spec.is_xy())
        {
            // X is not time: the oldest points go, by count.
            size_t old = 0;
            while (old + 1 < feed.point_times.size() && feed.point_times[old] < keep_from)
                ++old;
            if (old > 0)
            {
                feed.point_times.erase(feed.point_times.begin(), feed.point_times.begin() + old);
                s.trim_to_max_points(feed.point_times.size());
            }
        }
        else
        {
            // What is on screen stays: a paused view must not lose its samples.
            if (!ax.is_presented_buffer_following())
                keep_from = std::min(keep_from, static_cast<double>(ax.x_limits().min));
            s.erase_before(keep_from);
        }
    }
    s.trim_to_max_points(kMaxPoints);
    while (feed.point_times.size() > kMaxPoints)
        feed.point_times.pop_front();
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
                          auto* line = dynamic_cast<LineSeries*>(sp.get());
                          if (!line || it->second.instance != sp->instance_id())
                          {
                              drop_feed(it);   // another series now lives at that address
                              continue;
                          }
                          added += pump(*line, ax, it->second);
                      }
                  });
    return added;
}

void RosLivePlots::want_wake(Figure& figure)
{
    for_each_axes(figure,
                  [&](Axes& ax)
                  {
                      for (const auto& sp : ax.series())
                      {
                          const auto it = feeds_.find(sp.get());
                          if (it == feeds_.end())
                              continue;
                          for (const Input& in : it->second.inputs)
                          {
                              if (const auto t = topics_.find(in.topic); t != topics_.end())
                                  t->second.clock->wake_wanted.store(true,
                                                                     std::memory_order_release);
                          }
                      }
                  });
}

bool RosLivePlots::tick(std::span<Figure* const> shown, std::span<Figure* const> all)
{
    if (feeds_.empty() && topics_.empty())
        return false;

    // Feeds whose series is gone (removed, or its figure closed).
    if (!feeds_.empty())
    {
        for (auto& [series, feed] : feeds_)
            feed.alive = false;
        for (Figure* fig : all.empty() ? shown : all)
        {
            if (!fig)
                continue;
            for_each_axes(
                *fig,
                [&](Axes& ax)
                {
                    for (const auto& sp : ax.series())
                    {
                        const auto it = feeds_.find(sp.get());
                        if (it != feeds_.end() && it->second.instance == sp->instance_id())
                            it->second.alive = true;
                    }
                });
        }
        std::vector<std::string> touched;
        for (auto it = feeds_.begin(); it != feeds_.end();)
        {
            if (it->second.alive)
            {
                ++it;
                continue;
            }
            for (std::string& topic : it->second.spec.topics())
                touched.push_back(std::move(topic));
            if (lost_)
                lost_(it->second.instance, it->second.spec);
            auto gone = it++;
            drop_feed(gone);
        }
        release_unused(touched);
        connect_waiting(all.empty() ? shown : all);
    }

    look_at_clock();
    // Every figure records, shown or not (a hidden tab must not lose data);
    // only a shown figure that grew asks for a redraw.
    auto is_shown = [&](const Figure* fig)
    { return std::find(shown.begin(), shown.end(), fig) != shown.end(); };
    bool redraw = false;
    // Before the samples are taken, so that one that comes meanwhile is not left waiting.
    for (Figure* fig : shown)
    {
        if (fig)
            want_wake(*fig);
    }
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
    return follow_clock(shown, all.empty() ? shown : all) || redraw;
}

bool RosLivePlots::follow_clock(std::span<Figure* const> shown, std::span<Figure* const> all)
{
    const double       now = now_s();
    std::vector<Axes*> sending;
    bool               scrolls = false;
    for (Figure* fig : all)
    {
        if (!fig)
            continue;
        for_each_axes(*fig,
                      [&](Axes& ax)
                      {
                          double newest = -std::numeric_limits<double>::infinity();
                          double silent = std::numeric_limits<double>::infinity();
                          for (const auto& sp : ax.series())
                          {
                              const auto it = feeds_.find(sp.get());
                              if (it == feeds_.end() || !it->second.has_last)
                                  continue;
                              newest = std::max(newest, it->second.last_t);
                              for (const Input& in : it->second.inputs)
                                  silent = std::min(silent, silence(in.topic, now));
                          }
                          if (!std::isfinite(newest) || !ax.has_presented_buffer())
                              return;
                          // A paused view stays where it is.
                          if (silent > 0.0 && ax.is_presented_buffer_following())
                          {
                              ax.set_presented_buffer_right_edge(newest + silent);
                              scrolls = scrolls || std::ranges::find(shown, fig) != shown.end();
                          }
                          else if (ax.presented_buffer_right_edge())
                              sending.push_back(&ax);
                      });
    }
    // Last: one that sends keeps the window of the axes that share its x.
    for (Axes* ax : sending)
        ax->clear_presented_buffer_right_edge();

    const auto steady = std::chrono::steady_clock::now();
    if (!scrolls || steady - silent_frame_ < kSilentFrame)
        return !sending.empty();
    silent_frame_ = steady;
    return true;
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
    std::vector<std::string> others;   // of the expressions that read it
    for (auto it = feeds_.begin(); it != feeds_.end();)
    {
        const std::vector<std::string> used = it->second.spec.topics();
        auto                           cur  = it++;
        if (std::find(used.begin(), used.end(), topic) == used.end())
            continue;
        drop_feed(cur);
        others.insert(others.end(), used.begin(), used.end());
    }
    topics_.erase(topic);
    release_unused(others);
}

RosLivePlots::State RosLivePlots::state(const std::string& topic, double now_s) const
{
    const auto it = topics_.find(topic);
    if (it == topics_.end() || !it->second.sub || !it->second.sub->is_running())
        return State::Stopped;
    return silence(topic, now_s) > 0.0 ? State::Faulted : State::Running;
}

double RosLivePlots::silence(const std::string& topic, double now_s) const
{
    const auto it = topics_.find(topic);
    if (it == topics_.end() || !it->second.clock)
        return 0.0;
    const Topic&  t       = it->second;
    const int64_t last_ns = t.clock->last_ns.load(std::memory_order_relaxed);
    const int64_t since   = last_ns > 0 ? last_ns : t.subscribed_ns;
    const double  silent  = now_s - static_cast<double>(since - origin_ns_) / kNsPerS;
    const double  interval =
        static_cast<double>(t.clock->interval_ns.load(std::memory_order_relaxed)) / kNsPerS;
    return silent > std::max(kMinSilenceS, kSilenceFactor * interval) ? silent : 0.0;
}

}   // namespace spectra::adapters::ros2
