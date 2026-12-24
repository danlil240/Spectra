#include "adapters/px4/logs/px4_instances.hpp"

namespace spectra::px4
{

std::string px4_default_field_label(const std::string& topic,
                                    const std::string& field_path,
                                    uint8_t            multi_id)
{
    return (multi_id == 0 ? topic : topic + "[" + std::to_string(multi_id) + "]") + "."
           + field_path;
}

uint8_t px4_choose_instance(const std::string& topic, std::span<const Px4TopicInstance> instances)
{
    if (instances.empty())
        return 0;
    // Most messages wins, the lowest id on a tie.
    auto better = [](const Px4TopicInstance& a, const Px4TopicInstance& b)
    { return a.messages > b.messages || (a.messages == b.messages && a.multi_id < b.multi_id); };

    const Px4TopicInstance* best = nullptr;
    if (topic == "battery_status")
    {
        for (const auto& in : instances)
            if (in.connected_fraction > 0.5 && in.messages > 0 && (!best || better(in, *best)))
                best = &in;
    }
    for (const auto& in : instances)
        if (in.selected > 0 && in.messages > 0 && (!best || in.selected > best->selected))
            best = &in;
    if (!best)
        for (const auto& in : instances)
            if (!best || better(in, *best))
                best = &in;
    return best->multi_id;
}

}   // namespace spectra::px4
