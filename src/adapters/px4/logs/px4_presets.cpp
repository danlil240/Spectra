#include "adapters/px4/logs/px4_presets.hpp"

#include "adapters/px4/logs/px4_instances.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"

// Generated at configure time from presets/*.json (cmake/EmbedAssets.cmake).
#include "px4_preset_attitude_tracking.hpp"
#include "px4_preset_failsafe_arming.hpp"
#include "px4_preset_flight_overview.hpp"
#include "px4_preset_gps_ekf_health.hpp"
#include "px4_preset_position_tracking.hpp"
#include "px4_preset_power.hpp"
#include "px4_preset_rate_tracking.hpp"
#include "px4_preset_vibration.hpp"

#include <cctype>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iterator>

namespace spectra::px4
{

namespace
{

struct EmbeddedPreset
{
    const unsigned char* data;
    unsigned int         size;
};

// The files in presets/, in menu order; the first is the Auto Plot.
const EmbeddedPreset kEmbedded[] = {
    {Px4PresetFlightOverview_data, Px4PresetFlightOverview_size},
    {Px4PresetAttitudeTracking_data, Px4PresetAttitudeTracking_size},
    {Px4PresetRateTracking_data, Px4PresetRateTracking_size},
    {Px4PresetPositionTracking_data, Px4PresetPositionTracking_size},
    {Px4PresetVibration_data, Px4PresetVibration_size},
    {Px4PresetPower_data, Px4PresetPower_size},
    {Px4PresetGpsEkfHealth_data, Px4PresetGpsEkfHealth_size},
    {Px4PresetFailsafeArming_data, Px4PresetFailsafeArming_size},
};

std::vector<BuiltinPreset> load_builtins()
{
    std::vector<BuiltinPreset> out;
    for (const EmbeddedPreset& e : kEmbedded)
    {
        BuiltinPreset p;
        p.json.assign(reinterpret_cast<const char*>(e.data), e.size);
        const auto j = nlohmann::json::parse(p.json, nullptr, false);
        if (j.is_object())
        {
            p.name        = j.value("name", std::string());
            p.description = j.value("description", std::string());
        }
        out.push_back(std::move(p));
    }
    return out;
}

const std::vector<BuiltinPreset>& builtins()
{
    static const std::vector<BuiltinPreset> presets = load_builtins();
    return presets;
}

}   // namespace

std::span<const BuiltinPreset> builtin_presets()
{
    return builtins();
}

const BuiltinPreset* find_builtin_preset(std::string_view name)
{
    for (const auto& p : builtins())
        if (name == p.name)
            return &p;
    return nullptr;
}

const char* default_preset_name()
{
    return builtins().front().name.c_str();
}

std::vector<std::string> list_preset_files(const std::string& dir)
{
    std::vector<std::string> names;
    if (dir.empty())
        return names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto& p = it->path();
        if (p.extension() == ".json" && it->is_regular_file(ec))
            names.push_back(p.stem().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string sanitize_preset_name(const std::string& name)
{
    std::string out;
    for (const char ch : name)
    {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c >= 0x80 || c == ' ' || c == '-' || c == '_' || c == '.')
            out += ch;
        else if (c >= 0x20)
            out += '_';
    }
    const auto keep = [](char c) { return c != ' ' && c != '.'; };
    const auto b    = std::find_if(out.begin(), out.end(), keep);
    const auto e    = std::find_if(out.rbegin(), out.rend(), keep).base();
    if (b >= e)
        return {};
    out = std::string(b, e);
    if (out.size() > 64)
    {
        // Not in the middle of a character: the file could not be named so.
        size_t end = 64;
        while (end > 0 && (static_cast<unsigned char>(out[end]) & 0xC0) == 0x80)
            --end;
        out.resize(end);
    }
    return out;
}

namespace
{

// Whether the field takes more than one value in the log.
bool changes(const Px4LogFields& log, const std::string& topic, uint8_t id, const std::string& path)
{
    std::vector<double> times;
    std::vector<double> values;
    if (!log.read(topic, path, -1, id, times, values))
        return false;
    std::erase_if(values, [](double v) { return std::isnan(v); });
    return std::any_of(values.begin(), values.end(), [&](double v) { return v != values.front(); });
}

// The fields `pattern` ("check_fail_*") stands for, or nothing when none changes.
std::vector<AutoPlotField> changing_fields(const AutoPlotField&      pattern,
                                           std::vector<std::string>& taken,
                                           const Px4LogFields&       log,
                                           const Px4LogFields*       comparison)
{
    std::vector<AutoPlotField> out;
    const std::string          prefix = pattern.field.substr(0, pattern.field.size() - 1);
    const std::string&         topic  = pattern.topic;
    for (const std::string& path : log.topic_fields(topic, pattern.multi_id))
    {
        // mode_req_...: of failsafe_flags, the modes that need something as a bit mask.
        if (!path.starts_with(prefix) || path.starts_with("mode_req_")
            || std::find(taken.begin(), taken.end(), topic + "." + path) != taken.end()
            || !(changes(log, topic, pattern.multi_id, path)
                 || (comparison
                     && changes(*comparison, topic, comparison->best_instance(topic), path))))
            continue;
        taken.push_back(topic + "." + path);
        AutoPlotField f = pattern;
        f.field         = path;
        f.auto_instance = false;
        f.alternatives.clear();
        if (const size_t star = f.label.find('*'); star != std::string::npos)
            f.label.replace(star, 1, px4_flag_name(path.substr(prefix.size())));
        out.push_back(std::move(f));
    }
    return out;
}

}   // namespace

void expand_changing_fields(std::vector<SubplotGroup>& groups,
                            const Px4LogFields&        log,
                            const Px4LogFields*        comparison,
                            std::vector<std::string>*  notes)
{
    const auto is_pattern = [](const AutoPlotField& f)
    { return !f.live && f.log_id == 0 && f.field.ends_with('*'); };
    std::vector<SubplotGroup> out;
    for (SubplotGroup& group : groups)
    {
        if (std::none_of(group.fields.begin(), group.fields.end(), is_pattern))
        {
            out.push_back(std::move(group));
            continue;
        }
        std::vector<std::string> taken;
        for (const AutoPlotField& f : group.fields)
            taken.push_back(f.topic + "." + f.key().path());

        std::vector<AutoPlotField> own;    // what the group names, for its first plot
        std::vector<AutoPlotField> more;   // what the patterns stand for
        for (AutoPlotField& f : group.fields)
        {
            if (!is_pattern(f))
            {
                own.push_back(std::move(f));
                continue;
            }
            const FieldAlternative first{f.topic, f.field, f.multi_id, f.auto_instance, {}, {}};
            std::vector<FieldAlternative> sources{first};
            sources.insert(sources.end(), f.alternatives.begin(), f.alternatives.end());
            const auto source = std::find_if(sources.begin(),
                                             sources.end(),
                                             [&](const FieldAlternative& s)
                                             { return !log.topic_instances(s.topic).empty(); });
            if (source == sources.end())
            {
                if (notes && f.field == "*")
                    notes->push_back("This log has no topic " + f.topic);
                continue;
            }
            f.topic    = source->topic;
            f.field    = source->field;
            f.multi_id = source->auto_instance ? log.best_instance(f.topic) : source->multi_id;
            f.label    = source->label.empty() ? f.label : source->label;
            f.scale    = source->scale.value_or(f.scale);
            auto found = changing_fields(f, taken, log, comparison);
            if (found.empty() && notes && f.field == "*")
                notes->push_back("No field of " + f.topic + " changes in this log");
            // One at the right belongs to no particular plot.
            auto& to = f.right_axis ? own : more;
            to.insert(to.end(),
                      std::make_move_iterator(found.begin()),
                      std::make_move_iterator(found.end()));
        }
        const size_t plots =
            std::max<size_t>(1, (more.size() + kPx4FlagsPerPlot - 1) / kPx4FlagsPerPlot);
        for (size_t i = 0; i < plots; ++i)
        {
            SubplotGroup part = group;
            part.fields       = i == 0 ? std::move(own) : std::vector<AutoPlotField>{};
            for (size_t k = i * kPx4FlagsPerPlot;
                 k < std::min(more.size(), (i + 1) * kPx4FlagsPerPlot);
                 ++k)
                part.fields.push_back(std::move(more[k]));
            if (i > 0)
                part.title += " (" + std::to_string(i + 1) + ")";
            if (!part.fields.empty())
                out.push_back(std::move(part));
        }
    }
    groups = std::move(out);
}

size_t resolve_preset_fields(std::vector<SubplotGroup>& groups,
                             const HasFieldFn&          has_field,
                             bool                       drop_missing,
                             const HasFieldFn&          has_field_comparison,
                             const BestInstanceFn&      best_instance,
                             const BestInstanceFn&      best_instance_comparison,
                             std::vector<std::string>*  not_found)
{
    size_t settled = 0;
    for (auto& group : groups)
    {
        std::vector<AutoPlotField> kept;
        std::vector<size_t>        orig;   // position of each kept field in the group
        size_t                     index = 0;
        for (auto& f : group.fields)
        {
            const size_t at = index++;
            if (f.live)
            {
                kept.push_back(std::move(f));
                orig.push_back(at);
                continue;
            }
            const HasFieldFn& lookup =
                (f.log_id == 1 && has_field_comparison) ? has_field_comparison : has_field;
            const BestInstanceFn& best = (f.log_id == 1 && best_instance_comparison)
                                             ? best_instance_comparison
                                             : best_instance;
            // Instance a source is read from: the best one for a source that named
            // none (when it holds the field), else the instance it names.
            auto instance_for = [&](const std::string& topic,
                                    const std::string& path,
                                    uint8_t            multi_id,
                                    bool               automatic)
            {
                if (automatic && best)
                {
                    const uint8_t id = best(topic);
                    if (id != multi_id && lookup(topic, id, path))
                        return id;
                }
                return multi_id;
            };

            const std::string first_default =
                px4_default_field_label(f.topic, f.key().path(), f.multi_id);
            const uint8_t first_id =
                instance_for(f.topic, f.key().path(), f.multi_id, f.auto_instance);
            bool found = lookup(f.topic, first_id, f.key().path());
            if (found)
            {
                f.multi_id = first_id;
                if (f.label == first_default)
                    f.label = px4_default_field_label(f.topic, f.key().path(), f.multi_id);
            }
            else
            {
                for (const auto& alt : f.alternatives)
                {
                    const uint8_t id =
                        instance_for(alt.topic, alt.field, alt.multi_id, alt.auto_instance);
                    if (!lookup(alt.topic, id, alt.field))
                        continue;
                    if (!alt.label.empty())
                        f.label = alt.label;
                    else if (f.label == first_default)
                        f.label = px4_default_field_label(alt.topic, alt.field, id);
                    f.topic     = alt.topic;
                    f.field     = alt.field;
                    f.array_idx = -1;
                    f.multi_id  = id;
                    if (alt.scale)
                        f.scale = *alt.scale;
                    found = true;
                    break;
                }
            }
            f.auto_instance = false;
            f.alternatives.clear();
            if (!found && not_found)
                not_found->push_back(first_default);
            if (found)
                ++settled;
            else if (drop_missing)
                continue;
            kept.push_back(std::move(f));
            orig.push_back(at);
        }
        // A trajectory track needs both of its fields.
        if (group.kind == SubplotKind::Trajectory)
            keep_complete_pairs(kept, orig);
        group.fields = std::move(kept);
    }
    std::erase_if(groups, [](const SubplotGroup& g) { return g.fields.empty(); });
    return settled;
}

std::string px4_name_list(const std::vector<std::string>& names, size_t most)
{
    std::string out;
    for (size_t i = 0; i < std::min(names.size(), most); ++i)
        out += (i ? ", " : " (") + names[i];
    if (names.size() > most)
        out += " and " + std::to_string(names.size() - most) + " more";
    return out.empty() ? out : out + ")";
}

}   // namespace spectra::px4
