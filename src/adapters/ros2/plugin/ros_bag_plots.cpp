#include "ros_bag_plots.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>

#include "message_introspector.hpp"
#include "ros_core.hpp"
#include "ros_live_plots.hpp"
#include "ros_plugin_bag.hpp"

namespace spectra::adapters::ros2
{

namespace
{

// The line `instance` and its axes in `figures`, or nulls.
std::pair<LineSeries*, Axes*> find_line(std::span<Figure* const> figures, uint64_t instance)
{
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        for (const auto& ax : fig->axes())
        {
            if (!ax)
                continue;
            for (const auto& s : ax->series())
            {
                if (s && s->instance_id() == instance)
                    return {dynamic_cast<LineSeries*>(s.get()), ax.get()};
            }
        }
    }
    return {nullptr, nullptr};
}

}   // namespace

RosBagPlots::RosBagPlots(RosCore& core, RosPluginBag& bag)
    : core_(core), bag_(bag), bag_generation_(bag.generation())
{
}

RosBagPlots::~RosBagPlots() = default;

std::string RosBagPlots::topic_type(const std::string& topic) const
{
    return bag_.topic_type(topic);
}

bool RosBagPlots::busy() const
{
    return loader_ && loader_->busy();
}

bool RosBagPlots::shows_bag(const Axes& ax) const
{
    return bag_.is_open() && bag_generation_ == bag_.generation()
           && std::any_of(ax.series().begin(),
                          ax.series().end(),
                          [&](const auto& s) { return s && lines_.count(s->instance_id()) != 0; });
}

void RosBagPlots::forget_old_bag()
{
    if (bag_.generation() == bag_generation_)
        return;
    bag_generation_ = bag_.generation();
    if (loader_)
        loader_->cancel();
    pending_.clear();
    lines_.clear();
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

LineSeries* RosBagPlots::plot(const std::string& topic,
                              const std::string& field,
                              Axes&              ax,
                              std::string&       error)
{
    std::string path = field;
    if (!check(topic, path, error))
        return nullptr;
    LineSeries& line = ax.line();
    if (!fill(line, ax, topic, path, error))
        return nullptr;
    return &line;
}

bool RosBagPlots::fill(LineSeries&        line,
                       Axes&              ax,
                       const std::string& topic,
                       const std::string& field,
                       std::string&       error)
{
    std::string path = field;
    if (!check(topic, path, error))
        return false;
    if (!loader_)
        loader_ = std::make_unique<BagSeriesLoader>(*core_.introspector());

    line.label(topic + "/" + path);
    if (ax.xlabel().empty())
        ax.xlabel("Time (s)");

    const BagSeriesRequest request{topic, path, TimeSource::Receive};
    pending_.push_back({line.instance_id(), request});
    lines_.insert(line.instance_id());
    loader_->request(bag_.path(), {request});
    return true;
}

bool RosBagPlots::tick(std::span<Figure* const> figures, std::string* error)
{
    forget_old_bag();
    if (!loader_ || pending_.empty())
        return false;

    bool filled = false;
    for (BagSeriesResult& result : loader_->take_results())
    {
        // Every line waiting for this field gets it (two plots of one field
        // may share one read).
        auto waiting =
            std::stable_partition(pending_.begin(),
                                  pending_.end(),
                                  [&](const Pending& p) { return !(p.request == result.request); });
        for (auto it = waiting; it != pending_.end(); ++it)
        {
            if (!result.ok())
                continue;
            auto [line, ax] = find_line(figures, it->instance);
            if (!line || !ax)
                continue;   // closed before its data arrived
            line->set_x(std::span<const double>(result.x));
            line->set_y(std::span<const double>(result.y));
            // The whole recording, not a following window of live data.
            ax->presented_buffer(0.0f);
            ax->auto_fit();
            filled = true;
        }
        if (waiting != pending_.end() && !result.ok() && error)
            *error = "Could not read " + result.request.topic + "/" + result.request.field_path
                     + " from the bag: " + result.error;
        pending_.erase(waiting, pending_.end());
    }
    return filled;
}

}   // namespace spectra::adapters::ros2
