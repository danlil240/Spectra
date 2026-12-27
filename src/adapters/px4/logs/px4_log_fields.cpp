#include "adapters/px4/logs/px4_log_fields.hpp"

#include <algorithm>
#include <limits>
#include <charconv>

#include "adapters/px4/logs/px4_derived.hpp"
#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "io/logs/ulog_log_reader.hpp"

namespace spectra::px4
{

namespace
{

std::string field_path(const std::string& field, int array_idx)
{
    return array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
}

}   // namespace

Px4LogFields::Px4LogFields(const logs::ULogLogReader& index) : ulog_(&index.ulog()), index_(&index)
{
}

Px4LogFields Px4LogFields::with_euler_cache() const
{
    Px4LogFields out = *this;
    out.euler_cache_ = std::make_shared<EulerCache>();
    return out;
}

bool Px4LogFields::valid() const
{
    return ulog_ && ulog_->is_open() && index_;
}

std::vector<std::string> Px4LogFields::available_topics() const
{
    std::vector<std::string> result;
    if (!valid())
        return result;
    result = ulog_->topic_names();
    std::sort(result.begin(), result.end());
    return result;
}

std::pair<std::string, uint8_t> Px4LogFields::split_topic_key(const std::string& key)
{
    const size_t open = key.rfind('[');
    if (open != std::string::npos && open > 0 && key.back() == ']')
    {
        int         id    = 0;
        const char* first = key.data() + open + 1;
        const char* last  = key.data() + key.size() - 1;
        const auto  res   = std::from_chars(first, last, id);
        if (res.ec == std::errc() && res.ptr == last && id >= 0 && id <= 255)
            return {key.substr(0, open), static_cast<uint8_t>(id)};
    }
    return {key, 0};
}

std::string Px4LogFields::topic_key(const std::string& topic, uint8_t multi_id)
{
    return multi_id == 0 ? topic : topic + "[" + std::to_string(multi_id) + "]";
}

std::vector<Px4TopicInstance> Px4LogFields::topic_instances(const std::string& topic) const
{
    std::vector<Px4TopicInstance> result;
    if (!valid())
        return result;
    for (const auto& [key, series] : ulog_->all_data())
    {
        if (series.message_name != topic)
            continue;
        Px4TopicInstance in;
        in.multi_id = series.multi_id;
        in.messages = series.rows.size();
        if (topic == "battery_status" && in.messages > 0)
        {
            logs::LogSeries connected;
            const auto      idx =
                index_->find_number_field(topic_key(topic, series.multi_id), "connected");
            if (idx && index_->read(*idx, connected) && !connected.values.empty())
            {
                size_t on = 0;
                for (double v : connected.values)
                    on += v != 0.0f ? 1 : 0;
                in.connected_fraction =
                    static_cast<double>(on) / static_cast<double>(connected.values.size());
            }
        }
        result.push_back(in);
    }
    // With several EKF2 instances the instance number of an estimator topic is that of its EKF.
    logs::LogSeries used;
    if (result.size() > 1 && topic.starts_with("estimator_"))
        if (const auto idx =
                index_->find_number_field("estimator_selector_status", "primary_instance");
            idx && index_->read(*idx, used))
            for (Px4TopicInstance& in : result)
                in.selected = static_cast<size_t>(
                    std::count(used.values.begin(), used.values.end(), in.multi_id));
    std::sort(result.begin(),
              result.end(),
              [](const Px4TopicInstance& a, const Px4TopicInstance& b)
              { return a.multi_id < b.multi_id; });
    return result;
}

uint8_t Px4LogFields::best_instance(const std::string& topic) const
{
    const auto instances = topic_instances(topic);
    return px4_choose_instance(topic, instances);
}

std::vector<std::string> Px4LogFields::topic_fields(const std::string& topic,
                                                    uint8_t            multi_id) const
{
    std::vector<std::string> result;
    if (!valid())
        return result;
    const std::string key = topic_key(topic, multi_id);
    for (const auto& f : index_->fields())
        if (f.topic == key && !f.text)
            result.push_back(f.path);
    // Derived signals the log can supply (a real field of the same name wins).
    if (!result.empty())
        for (auto& name :
             available_derived_signals(topic,
                                       multi_id,
                                       [this](const std::string& t, uint8_t m, const std::string& p)
                                       { return has_field(t, m, p); }))
            if (std::find(result.begin(), result.end(), name) == result.end())
                result.push_back(std::move(name));
    return result;
}

std::optional<double> px4_no_value(std::string_view topic, std::string_view path)
{
    if (topic == "battery_status")
    {
        for (const std::string_view f : {"current_a",
                                         "current_filtered_a",
                                         "current_average_a",
                                         "discharged_mah",
                                         "remaining",
                                         "scale"})
            if (path == f)
                return -1.0;
    }
    // While disarmed or not driven at all: far above any real output.
    if (topic.starts_with("actuator_outputs") && path.starts_with("output["))
        return 65535.0;
    return std::nullopt;
}

bool Px4LogFields::read(const std::string&   topic,
                        const std::string&   field,
                        int                  array_idx,
                        uint8_t              multi_id,
                        std::vector<double>& times,
                        std::vector<double>& values) const
{
    if (!valid())
        return false;

    // A user formula: the field is the expression text.
    if (topic == kFormulaTopic)
    {
        std::string error;
        return evaluate_formula_text(field, times, values, error);
    }

    const auto idx =
        index_->find_number_field(topic_key(topic, multi_id), field_path(field, array_idx));
    if (!idx)
    {
        // Not logged: a derived signal of this topic, computed from logged fields.
        const DerivedSignalDef* def = find_derived_signal(topic, field_path(field, array_idx));
        if (!def)
            return false;
        return compute_derived_signal(
            *def,
            multi_id,
            [this](const std::string&   t,
                   uint8_t              m,
                   const std::string&   p,
                   std::vector<double>& ts,
                   std::vector<double>& vs) { return read(t, p, -1, m, ts, vs); },
            times,
            values,
            euler_cache_.get());
    }

    logs::LogSeries series;
    if (!index_->read(*idx, series))
        return false;
    times = std::move(series.time);
    values.assign(series.values.begin(), series.values.end());
    if (const auto none = px4_no_value(topic, field_path(field, array_idx)))
        std::replace(values.begin(), values.end(), *none, std::numeric_limits<double>::quiet_NaN());
    return true;
}

bool Px4LogFields::has_field(const std::string& topic,
                             uint8_t            multi_id,
                             const std::string& path) const
{
    if (!valid())
        return false;

    if (topic == kFormulaTopic)
    {
        ParsedFormula formula;
        std::string   error;
        if (!parse_formula(path, formula, error))
            return false;
        return std::all_of(formula.operands.begin(),
                           formula.operands.end(),
                           [this](const FormulaOperand& op)
                           {
                               const uint8_t multi = op.multi_id >= 0
                                                         ? static_cast<uint8_t>(op.multi_id)
                                                         : best_instance(op.topic);
                               return has_field(op.topic, multi, op.path);
                           });
    }

    if (index_->find_number_field(topic_key(topic, multi_id), path))
        return true;
    const DerivedSignalDef* def = find_derived_signal(topic, path);
    if (!def)
        return false;
    const auto inputs = derived_inputs(*def, multi_id);
    return std::all_of(
        inputs.begin(),
        inputs.end(),
        [this](const DerivedInput& in) {
            return index_->find_number_field(topic_key(in.topic, in.multi_id), in.path).has_value();
        });
}

bool Px4LogFields::evaluate_formula_text(const std::string&   text,
                                         std::vector<double>& times,
                                         std::vector<double>& values,
                                         std::string&         error) const
{
    times.clear();
    values.clear();
    if (!valid())
    {
        error = "Open a ULog first";
        return false;
    }
    ParsedFormula formula;
    if (!parse_formula(text, formula, error))
        return false;
    return evaluate_formula(
        formula,
        [this](const std::string&   t,
               uint8_t              m,
               const std::string&   p,
               std::vector<double>& ts,
               std::vector<double>& vs) { return read(t, p, -1, m, ts, vs); },
        [this](const std::string& topic) { return best_instance(topic); },
        times,
        values,
        error,
        [this](const std::string& topic, const std::string& path)
        {
            const std::string type = log_field_type(*ulog_, topic, path);
            return !type.empty() && type != "float" && type != "double";
        });
}

}   // namespace spectra::px4
