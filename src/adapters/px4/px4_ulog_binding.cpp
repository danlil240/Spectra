#include "px4_ulog_binding.hpp"

#include <spectra/series.hpp>

#include <algorithm>
#include <cctype>
#include <span>
#include <string>
#include <vector>

namespace spectra::adapters::px4
{

bool Px4UlogBindingProvider::split_topic(const std::string& text,
                                         std::string&       topic,
                                         uint8_t&           multi_id)
{
    topic.clear();
    multi_id         = 0;
    const auto slash = text.rfind('/');
    if (slash == std::string::npos)
    {
        topic = text;
        return !topic.empty();
    }
    const std::string digits = text.substr(slash + 1);
    if (slash == 0 || digits.empty() || digits.size() > 3
        || !std::all_of(digits.begin(),
                        digits.end(),
                        [](unsigned char c) { return std::isdigit(c) != 0; }))
        return false;
    const int id = std::stoi(digits);
    if (id > 255)
        return false;
    topic    = text.substr(0, slash);
    multi_id = static_cast<uint8_t>(id);
    return true;
}

spectra::BindingResult Px4UlogBindingProvider::bind_ulog(const std::string& topic_text,
                                                         const std::string& field,
                                                         spectra::Series&   series)
{
    const auto fail = [](std::string why)
    { return spectra::BindingResult{spectra::BindingStatus::Unresolved, std::move(why)}; };

    std::string topic;
    uint8_t     multi_id = 0;
    if (!split_topic(topic_text, topic, multi_id))
        return fail("bad ULog topic '" + topic_text + "' (use topic or topic/instance)");

    auto* line = dynamic_cast<spectra::LineSeries*>(&series);
    if (!line)
        return fail("only line series can take ULog data");

    const Px4PlotManager* mgr = source_ ? source_() : nullptr;
    if (!mgr || !mgr->has_ulog_data())
        return fail("no ULog is open");

    std::vector<double> times;
    std::vector<float>  values;
    if (!mgr->extract_ulog_field(topic, field, -1, multi_id, times, values))
    {
        const bool has_topic = !mgr->topic_fields(topic, multi_id).empty();
        return fail(has_topic ? "no field '" + field + "' in ULog topic " + topic_text
                              : "no topic " + topic_text + " in the open ULog");
    }
    line->set_x(std::span<const double>(times)).set_y(std::span<const float>(values));
    return {spectra::BindingStatus::Bound,
            std::to_string(values.size()) + " samples from " + topic_text + "." + field};
}

}   // namespace spectra::adapters::px4
