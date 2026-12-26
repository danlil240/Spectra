#include "adapters/px4/ui/px4_ulog_binding.hpp"

#include <spectra/series.hpp>

#include "adapters/px4/logs/px4_derived.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"
#include "core/data_binding.hpp"

#include <algorithm>
#include <cctype>
#include <span>
#include <string>
#include <vector>

namespace spectra::px4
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
    return bind_ulog_of({}, topic_text, field, series);
}

spectra::BindingResult Px4UlogBindingProvider::bind_ulog_of(const std::string& file,
                                                            const std::string& topic_text,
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

    const Log           from = log_ ? log_(file) : source_ ? Log{source_(), {}} : Log{};
    const Px4LogFields& log  = from.fields;
    if (!log.valid())
        return fail(file.empty() ? "no ULog is open"
                                 : std::string(csv_file_name(file)) + " is not open");

    std::vector<double> times;
    std::vector<double> values;
    if (!log.read(topic, field, -1, multi_id, times, values))
    {
        const bool has_topic = !log.topic_fields(topic, multi_id).empty();
        auto       none = fail(has_topic ? "no field '" + field + "' in ULog topic " + topic_text
                                   : "no topic " + topic_text + " in the open ULog");
        none.no_field   = true;
        return none;
    }
    const size_t samples = values.size();
    set_field_samples(*line,
                      log,
                      std::move(times),
                      std::move(values),
                      angle_full_turn(topic, field));
    if (bound_)
        bound_(series, topic, field, multi_id);
    return {spectra::BindingStatus::Bound,
            std::to_string(samples) + " samples from " + topic_text + "." + field,
            from.file};
}

}   // namespace spectra::px4
