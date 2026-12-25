#include "ros_bag_plots.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

#include "data/live_gap.hpp"
#include "figure_lines.hpp"
#include "message_introspector.hpp"
#include "ros_core.hpp"
#include "ros_live_plots.hpp"
#include "ros_plugin_bag.hpp"

namespace spectra::adapters::ros2
{

namespace
{

// A NaN where nothing was recorded for a while, as a live line gets one.
void break_at_silences(std::vector<double>& x, std::vector<double>& y)
{
    LiveGapDetector     gap;
    std::vector<double> with_x;
    std::vector<double> with_y;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const bool silent = gap.gap_before(x[i]);
        if (!silent && with_x.empty())
            continue;
        if (with_x.empty())   // most lines have none, and no copy
        {
            with_x.assign(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(i));
            with_y.assign(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(i));
        }
        if (silent && !std::isnan(with_y.back()))
        {
            with_x.push_back(0.5 * (x[i - 1] + x[i]));
            with_y.push_back(std::numeric_limits<double>::quiet_NaN());
        }
        with_x.push_back(x[i]);
        with_y.push_back(y[i]);
    }
    if (!with_x.empty())
    {
        x.swap(with_x);
        y.swap(with_y);
    }
}

}   // namespace

RosBagPlots::RosBagPlots(RosCore& core, RosPluginBag& bag)
    : core_(core), bag_(bag), bag_generation_(bag.generation())
{
}

RosBagPlots::~RosBagPlots()
{
    forget_old_bag();
    for (const Pending& p : pending_)
        bag_.unread().insert(p.instance);
}

std::string RosBagPlots::topic_type(const std::string& topic) const
{
    return bag_.topic_type(topic);
}

std::vector<BagTopicInfo> RosBagPlots::topics() const
{
    const BagPlayer* player = core_.bag_player();
    return player && player->is_open() ? player->metadata().topics : std::vector<BagTopicInfo>();
}

uint64_t RosBagPlots::generation() const
{
    return bag_.generation();
}

bool RosBagPlots::busy() const
{
    return !unsent_.empty() || (loader_ && loader_->busy());
}

bool RosBagPlots::shows_bag(const Axes& ax) const
{
    if (ax.twin() && shows_bag(*ax.twin()))
        return true;
    const std::map<uint64_t, RosPlotSpec>& lines = bag_.lines();
    return std::any_of(ax.series().begin(),
                       ax.series().end(),
                       [&](const auto& s)
                       {
                           const auto it = s ? lines.find(s->instance_id()) : lines.end();
                           return it != lines.end() && !it->second.is_xy();
                       });
}

std::string RosBagPlots::loading_text(const Axes& ax) const
{
    if (!loader_ || bag_.generation() != bag_generation_)
        return {};
    const auto waits = [&](const auto& s)
    {
        return s
               && std::ranges::any_of(pending_,
                                      [&](const Pending& p)
                                      { return p.instance == s->instance_id(); });
    };
    if (std::ranges::any_of(ax.series(), waits))
        return "Loading " + std::to_string(static_cast<int>(loader_->progress() * 100.0)) + " %";
    return ax.twin() ? loading_text(*ax.twin()) : std::string();
}

void RosBagPlots::forget_old_bag()
{
    if (bag_.generation() == bag_generation_)
        return;
    bag_generation_ = bag_.generation();
    if (loader_)
        loader_->cancel();
    pending_.clear();
    unsent_.clear();
    warned_ = false;
}

bool RosBagPlots::check(const std::string& topic, std::string& field, std::string& error)
{
    forget_old_bag();
    const std::string type = topic_type(topic);
    if (type.empty())
    {
        error = topic + " is not in the open bag";
        return false;
    }
    MessageIntrospector* intr   = core_.introspector();
    const auto           schema = intr ? intr->introspect(type) : nullptr;
    if (!schema)
    {
        error = "The type " + type + " is not available on this machine";
        return false;
    }
    if (field.empty())
        field = default_plot_field(core_, type);
    const std::vector<std::string> numeric = schema->numeric_paths();
    if (std::find(numeric.begin(), numeric.end(), field) == numeric.end())
    {
        error = "No numeric field " + field + " in " + topic;
        return false;
    }
    return true;
}

bool RosBagPlots::has(const RosPlotSpec& spec) const
{
    const std::vector<std::string> topics = spec.topics();
    return !topics.empty()
           && std::none_of(topics.begin(),
                           topics.end(),
                           [&](const std::string& t) { return topic_type(t).empty(); });
}

LineSeries* RosBagPlots::plot(const RosPlotSpec& spec, Axes& ax, std::string& error)
{
    if (LineSeries* shown = same_line(ax, spec, [this](LineSeries& l) { return spec_of(l); }))
        return shown;
    LineSeries& line = ax.line();
    if (fill(line, ax, spec, error))
        return &line;
    ax.remove_series(ax.series().size() - 1);
    return nullptr;
}

bool RosBagPlots::fill(LineSeries& line, Axes& ax, const RosPlotSpec& wanted, std::string& error)
{
    RosPlotSpec spec = wanted;
    if (spec.is_expression())
    {
        ExpressionSeries    expression;
        const CompileResult compiled = expression.compile(spec.expression);
        if (!compiled.ok || spec.inputs.empty()
            || expression.variables().size() != spec.inputs.size())
        {
            error = !compiled.ok ? compiled.error
                                 : "The expression needs a topic and field for each $variable";
            return false;
        }
        for (ExpressionInput& in : spec.inputs)
        {
            if (!check(in.topic, in.field_path, error))
                return false;
        }
    }
    else if (!check(spec.topic, spec.field, error)
             || (spec.is_xy() && !check(spec.topic, spec.x_field, error)))
    {
        return false;
    }

    if (line.label().empty() || line.label() == plot_label(wanted))
        line.label(plot_label(spec));
    if (ax.xlabel().empty())
        ax.xlabel(spec.is_xy() ? spec.x_field : "Time (s)");
    if (spec.is_xy() && ax.ylabel().empty())
        ax.ylabel(spec.field);
    line.set_data_binding(plot_binding(spec));
    request(line.instance_id(), spec);
    return true;
}

void RosBagPlots::release(uint64_t instance)
{
    std::erase_if(pending_, [&](const Pending& p) { return p.instance == instance; });
    bag_.lines().erase(instance);
    bag_.unread().erase(instance);
}

const RosPlotSpec* RosBagPlots::spec_of(const LineSeries& line) const
{
    const auto it = bag_.lines().find(line.instance_id());
    return it == bag_.lines().end() ? nullptr : &it->second;
}

void RosBagPlots::request(uint64_t instance, const RosPlotSpec& spec)
{
    if (!loader_)
        loader_ = std::make_unique<BagSeriesLoader>(*core_.introspector());
    std::erase_if(pending_, [&](const Pending& p) { return p.instance == instance; });
    bag_.lines()[instance] = spec;
    Pending p;
    p.instance = instance;
    p.spec     = spec;
    for (const auto& [topic, field] : spec.fields())
        p.requests.push_back({topic, field, spec.time});
    p.results.resize(p.requests.size());
    p.done.resize(p.requests.size(), false);
    unsent_.insert(unsent_.end(), p.requests.begin(), p.requests.end());
    pending_.push_back(std::move(p));
}

void RosBagPlots::set_time_source(TimeSource source, std::span<Figure* const> figures)
{
    forget_old_bag();
    const std::map<uint64_t, RosPlotSpec> lines = bag_.lines();
    for (const auto& [instance, spec] : lines)
    {
        if (spec.time == source || !find_line(figures, instance).first)
            continue;
        RosPlotSpec moved = spec;
        moved.time        = source;
        request(instance, moved);
    }
}

void RosBagPlots::show(LineSeries& line, Axes& ax, const Pending& read)
{
    const RosPlotSpec&  spec = read.spec;
    std::vector<double> x;
    std::vector<double> y;
    if (spec.is_expression())
    {
        ExpressionSeries expression;
        expression.compile(spec.expression);
        std::vector<ExpressionSeries::InputSeries> inputs;
        for (const BagSeriesResult& r : read.results)
            inputs.push_back({r.x, r.y});
        std::vector<ExpressionPoint> points;
        expression.evaluate_series(inputs, points);
        x.reserve(points.size());
        y.reserve(points.size());
        for (const ExpressionPoint& p : points)
        {
            x.push_back(p.t);
            y.push_back(p.value);
        }
    }
    else if (spec.is_xy())
    {
        // Two fields of one message have one time; a message without one of
        // them gives no point.
        const BagSeriesResult& xs = read.results[0];
        const BagSeriesResult& ys = read.results[1];
        for (size_t i = 0, j = 0; i < xs.x.size() && j < ys.x.size();)
        {
            if (xs.x[i] == ys.x[j])
            {
                x.push_back(xs.y[i++]);
                y.push_back(ys.y[j++]);
            }
            else if (xs.x[i] < ys.x[j])
                ++i;
            else
                ++j;
        }
    }
    else
    {
        x = read.results[0].x;
        y = read.results[0].y;
    }
    for (double& v : y)
        v = v * spec.scale + spec.offset;
    if (!spec.is_xy())
        break_at_silences(x, y);
    line.set_data_binding(plot_binding(spec));
    line.set_x(std::span<const double>(x));
    line.set_y(std::span<const double>(y));
    // The whole recording, not a following window of live data.
    for (Axes* a : {&ax, ax.twin_host()})
    {
        if (a)
        {
            a->presented_buffer(0.0f);
            a->auto_fit();
        }
    }
}

void RosBagPlots::take_unread(std::span<Figure* const> figures)
{
    std::set<uint64_t>& unread = bag_.unread();
    if (unread.empty())
        return;
    for_each_line(figures,
                  [&](LineSeries& line, Axes&)
                  {
                      const uint64_t instance = line.instance_id();
                      const auto     spec     = bag_.lines().find(instance);
                      if (unread.erase(instance) != 0 && spec != bag_.lines().end())
                          request(instance, RosPlotSpec(spec->second));
                  });
}

bool RosBagPlots::tick(std::span<Figure* const> figures, std::string* error)
{
    forget_old_bag();
    take_unread(figures);
    if (!loader_ || pending_.empty())
        return false;
    // The lines of a restored session in one pass over the bag.
    if (!unsent_.empty())
        loader_->request(bag_.path(), std::exchange(unsent_, {}));

    bool filled = false;
    for (const BagSeriesResult& result : loader_->take_results())
    {
        // Every line waiting for this field gets it (two plots of one field
        // may share one read).
        bool wanted = false;
        for (auto p = pending_.begin(); p != pending_.end();)
        {
            for (size_t i = 0; i < p->requests.size(); ++i)
            {
                if (p->done[i] || !(p->requests[i] == result.request))
                    continue;
                wanted        = true;
                p->done[i]    = true;
                p->results[i] = result;
            }
            const bool failed = std::any_of(p->results.begin(),
                                            p->results.end(),
                                            [](const auto& r) { return !r.ok(); });
            if (!failed && std::find(p->done.begin(), p->done.end(), false) != p->done.end())
            {
                ++p;
                continue;
            }
            auto [line, ax] = find_line(figures, p->instance);
            if (!failed && line && ax)
            {
                show(*line, *ax, *p);
                filled = true;
            }
            else if (!failed)   // closed, or its tab is in another window now
                bag_.unread().insert(p->instance);
            p = pending_.erase(p);
        }
        if (wanted && !result.ok() && error)
            *error = "Could not read " + result.request.topic + "/" + result.request.field_path
                     + " from the bag: " + result.error;
        if (wanted && !result.warning.empty() && !std::exchange(warned_, true))
            bag_.warn(result.warning);
    }
    return filled;
}

}   // namespace spectra::adapters::ros2
