#include "ros_topic_provider.hpp"

#include <algorithm>

#include "default_plot_field.hpp"
#include "message_introspector.hpp"
#include "ros_bag_plots.hpp"
#include "ros_core.hpp"
#include "ros_live_plots.hpp"
#include "topic_discovery.hpp"

namespace spectra::adapters::ros2
{

using ui::data_sidebar::DataField;
using ui::data_sidebar::DataSource;
using ui::data_sidebar::PlotResult;
using ui::data_sidebar::PlotTarget;

RosTopicProvider::RosTopicProvider(RosCore& core, RosLivePlots& plots, RosBagPlots* bag_plots)
    : core_(core), plots_(plots), bag_plots_(bag_plots)
{
    if (const TopicDiscovery* discovery = core_.discovery())
    {
        for (const TopicInfo& info : discovery->topics())
            add_topic(info.name, info.types.empty() ? std::string() : info.types.front());
    }
    listener_ = core_.add_topic_events_listener(
        [this](const std::vector<RosTopicEvent>& events)
        {
            for (const RosTopicEvent& ev : events)
            {
                if (ev.added)
                    add_topic(ev.info.name,
                              ev.info.types.empty() ? std::string() : ev.info.types.front());
                else
                    topics_.erase(ev.info.name);
            }
        });
}

RosTopicProvider::~RosTopicProvider()
{
    core_.remove_topic_events_listener(listener_);
}

uint64_t RosTopicProvider::key_for(std::string_view s)
{
    uint64_t h = 14695981039346656037ull;
    for (const char c : s)
    {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

void RosTopicProvider::add_topic(const std::string& name, const std::string& type)
{
    Topic& t = topics_[name];
    if (t.type != type)
    {
        t.type         = type;
        t.fields_known = false;
        t.fields.clear();
    }
    t.key = key_for(name);
}

const std::vector<std::string>& RosTopicProvider::fields(const std::string& topic)
{
    static const std::vector<std::string> none;
    auto                                  it = topics_.find(topic);
    if (it == topics_.end())
        return none;
    Topic& t = it->second;
    if (!t.fields_known && !t.type.empty() && core_.introspector())
    {
        // Cached by the introspector; a type unknown here stays without fields.
        if (const auto schema = core_.introspector()->introspect(t.type))
            t.fields = schema->numeric_paths();
        t.fields_known = true;
    }
    return t.fields;
}

RosTopicProvider::Topic* RosTopicProvider::find(uint64_t key, std::string* name)
{
    for (auto& [topic_name, t] : topics_)
    {
        if (t.key == key)
        {
            if (name)
                *name = topic_name;
            return &t;
        }
    }
    return nullptr;
}

void RosTopicProvider::list_sources(std::vector<DataSource>& out)
{
    const double now_s = plots_.now_s();
    for (auto& [name, t] : topics_)
    {
        DataSource src;
        src.name   = name;
        src.detail = t.type;
        src.key    = t.key;
        switch (plots_.state(name, now_s))
        {
            case RosLivePlots::State::Stopped:
                src.state = DataSource::State::Stopped;
                break;
            case RosLivePlots::State::Running:
                src.state = DataSource::State::Running;
                break;
            case RosLivePlots::State::Faulted:
                src.state = DataSource::State::Faulted;
                break;
        }
        for (const std::string& path : fields(name))
        {
            DataField    f;
            const size_t dot = path.rfind('.');
            if (dot != std::string::npos)
            {
                f.group = path.substr(0, dot);
                f.name  = path.substr(dot + 1);
            }
            else
                f.name = path;
            f.key = key_for(path);
            src.fields.push_back(std::move(f));
        }
        // Fields sharing a group are contiguous: numeric_paths() lists them
        // depth first, so they already are.
        out.push_back(std::move(src));
    }
}

PlotResult RosTopicProvider::plot_topic(const std::string& topic,
                                        std::string        field,
                                        const std::string& type_hint,
                                        const PlotTarget&  target)
{
    if (field.empty())
    {
        // The topic's most useful numeric field (Imu: linear acceleration, ...).
        std::string type = type_hint;
        if (type.empty() && bag_plots_)
            type = bag_plots_->topic_type(topic);
        if (type.empty())
            type = core_.topic_type(topic);
        std::vector<PlotFieldCandidate> candidates;
        MessageIntrospector*            intr = core_.introspector();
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
        field = pick_default_plot_field(candidates);
        if (field.empty())
            return {false, "No numeric field to plot in " + topic};
    }
    return plot_topic_field(topic, field, target);
}

PlotResult RosTopicProvider::plot_topic_field(const std::string& topic,
                                              const std::string& field,
                                              const PlotTarget&  target)
{
    if (!target.axes)
        return {false, "Open or create a figure first"};
    std::string error;
    if (bag_plots_ && !bag_plots_->topic_type(topic).empty())
    {
        // The open bag has the topic: its recording, not live data.
        if (!bag_plots_->plot(topic, field, *target.axes, error))
            return {false, error};
        return {true, "Plotting " + topic + "/" + field + " from the bag"};
    }
    if (!plots_.plot(topic, field, *target.axes, error))
        return {false, error};
    return {true, "Plotting " + topic + "/" + field};
}

PlotResult RosTopicProvider::plot_field(uint64_t          source_key,
                                        uint64_t          field_key,
                                        const PlotTarget& target)
{
    std::string name;
    if (!find(source_key, &name))
        return {false, "That ROS topic is gone"};
    for (const std::string& path : fields(name))
    {
        if (key_for(path) == field_key)
            return plot_topic_field(name, path, target);
    }
    return {false, "That field is not in " + name};
}

bool RosTopicProvider::set_source_running(uint64_t source_key, bool run)
{
    std::string name;
    if (!find(source_key, &name))
        return false;
    if (!run)
    {
        plots_.stop(name);
        return true;
    }
    std::string error;
    return plots_.start(name, error);
}

}   // namespace spectra::adapters::ros2
