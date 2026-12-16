// mavlink_provider.cpp — Data sidebar adapter for live MAVLink connections.

#include "adapters/px4/ui/mavlink_provider.hpp"

#include <functional>

#include "adapters/px4/ui/mavlink_live.hpp"

namespace spectra::ui::data_sidebar
{

uint64_t MavlinkProvider::key_for(const std::string& channel, const std::string& field)
{
    return static_cast<uint64_t>(std::hash<std::string>{}(channel + '\n' + field));
}

void MavlinkProvider::list_sources(std::vector<DataSource>& out)
{
    if (!live_)
        return;
    std::unordered_map<uint64_t, std::unordered_map<uint64_t, std::pair<std::string, std::string>>>
        fields;
    for (const auto& cp : live_->connections())
    {
        const live::MavlinkLive::Connection& c = *cp;
        DataSource                           src;
        src.name   = c.link;
        src.key    = c.id;
        src.detail = live::MavlinkLive::status_text(c);
        switch (live::MavlinkLive::link_state(c))
        {
            case live::MavlinkLive::LinkState::Stopped:
                src.state = DataSource::State::Stopped;
                break;
            case live::MavlinkLive::LinkState::LinkLost:
                src.state = DataSource::State::Faulted;
                break;
            default:
                src.state = DataSource::State::Running;
                break;
        }
        auto& keys = fields[c.id];
        for (const auto& channel : live::MavlinkLive::channels(c))
        {
            for (const auto& name : live::MavlinkLive::channel_fields(c, channel))
            {
                DataField f;
                f.group = channel;
                f.name  = name;
                f.key   = key_for(channel, name);
                keys.emplace(f.key, std::make_pair(channel, name));
                src.fields.push_back(std::move(f));
            }
        }
        out.push_back(std::move(src));
    }
    fields_ = std::move(fields);
}

PlotResult MavlinkProvider::plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t)
{
    if (!live_)
        return {false, "MAVLink is not available"};
    if (!t.axes)
        return {false, "No plot to add the field to"};
    const auto conn = fields_.find(source_key);
    if (conn == fields_.end())
        return {false, "That MAVLink connection is gone"};
    const auto field = conn->second.find(field_key);
    if (field == conn->second.end())
        return {false, "That MAVLink field is gone"};
    const auto& [channel, name] = field->second;
    std::string error;
    if (!live_->plot(static_cast<uint32_t>(source_key), channel, name, *t.axes, error))
        return {false, error};
    return {true, "Plotting " + channel + "." + name + " live"};
}

bool MavlinkProvider::set_source_running(uint64_t source_key, bool run)
{
    if (!live_ || !live_->find(static_cast<uint32_t>(source_key)))
        return false;
    if (!run)
    {
        live_->stop(static_cast<uint32_t>(source_key));
        return true;
    }
    std::string error;
    return live_->start(static_cast<uint32_t>(source_key), error);
}

bool MavlinkProvider::close_source(uint64_t source_key)
{
    if (!live_)
        return false;
    fields_.erase(source_key);
    return live_->remove(static_cast<uint32_t>(source_key));
}

void MavlinkProvider::open()
{
    if (live_)
        live_->set_visible(true);
}

std::string MavlinkProvider::empty_hint() const
{
    return "Connect to a vehicle or a simulator (PX4 SITL: udp://:14540).";
}

}   // namespace spectra::ui::data_sidebar
