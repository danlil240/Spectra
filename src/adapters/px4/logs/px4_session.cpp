#include "adapters/px4/logs/px4_session.hpp"

#include "adapters/px4/logs/px4_instances.hpp"
#include "core/config_paths.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace spectra::px4
{

namespace
{

using json = nlohmann::ordered_json;

// Typed lookups that never throw: a missing or wrongly typed value gives the
// default.
std::string get_string(const json& obj, const char* key)
{
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string())
        return {};
    return it->get<std::string>();
}

bool get_bool(const json& obj, const char* key, bool fallback)
{
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_boolean())
        return fallback;
    return it->get<bool>();
}

double get_number(const json& obj, const char* key, double fallback)
{
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number())
        return fallback;
    const double v = it->get<double>();
    return std::isfinite(v) ? v : fallback;
}

uint8_t to_multi_id(double multi)
{
    return static_cast<uint8_t>(multi < 0.0 ? 0.0 : (multi > 255.0 ? 255.0 : multi));
}

json field_to_json(const AutoPlotField& f)
{
    json j;
    j["topic"]    = f.topic;
    j["multi_id"] = static_cast<int>(f.multi_id);
    j["field"]    = f.key().path();   // "q[2]" whether stored as ("q", 2) or ("q[2]", -1)
    j["label"]    = f.label;
    j["scale"]    = f.scale;
    j["live"]     = f.live;
    if (f.log_id != 0)
        j["log"] = static_cast<int>(f.log_id);   // absent means the primary log
    if (f.right_axis)
        j["right_axis"] = true;
    if (f.steps)
        j["steps"] = true;
    if (!f.alternatives.empty())
    {
        json alts = json::array();
        for (const auto& a : f.alternatives)
        {
            json aj;
            aj["topic"]    = a.topic;
            aj["multi_id"] = static_cast<int>(a.multi_id);
            aj["field"]    = a.field;
            if (a.scale)
                aj["scale"] = *a.scale;
            if (!a.label.empty())
                aj["label"] = a.label;
            alts.push_back(std::move(aj));
        }
        j["any_of"] = std::move(alts);
    }
    return j;
}

bool field_from_json(const json& j, AutoPlotField& out)
{
    if (!j.is_object())
        return false;
    // The sources of the field: the top-level topic (when there is one), then
    // each entry of "any_of" (which inherits the top-level field and multi_id
    // when it gives none).  The first is the field, the rest its alternatives.
    const std::string             parent_field = get_string(j, "field");
    const uint8_t                 parent_multi = to_multi_id(get_number(j, "multi_id", 0.0));
    std::vector<FieldAlternative> sources;
    const bool                    parent_auto = !j.contains("multi_id");
    if (const std::string t = get_string(j, "topic"); !t.empty() && !parent_field.empty())
        sources.push_back({t, parent_field, parent_multi, parent_auto});
    if (const auto any = j.find("any_of"); any != j.end() && any->is_array())
    {
        for (const auto& aj : *any)
        {
            if (!aj.is_object())
                continue;
            FieldAlternative a;
            a.topic         = get_string(aj, "topic");
            a.field         = aj.contains("field") ? get_string(aj, "field") : parent_field;
            a.multi_id      = aj.contains("multi_id") ? to_multi_id(get_number(aj, "multi_id", 0.0))
                                                      : parent_multi;
            a.auto_instance = !aj.contains("multi_id") && parent_auto;
            if (aj.contains("scale"))
                a.scale = get_number(aj, "scale", 1.0);
            a.label = get_string(aj, "label");
            if (!a.topic.empty() && !a.field.empty())
                sources.push_back(std::move(a));
        }
    }
    if (sources.empty())
        return false;
    out.topic         = sources.front().topic;
    out.field         = sources.front().field;
    out.multi_id      = sources.front().multi_id;
    out.auto_instance = sources.front().auto_instance;
    out.alternatives.assign(sources.begin() + 1, sources.end());
    out.array_idx = -1;
    out.label     = get_string(j, "label");
    if (out.label.empty())
        out.label = px4_default_field_label(out.topic, out.field, out.multi_id);
    out.scale      = get_number(j, "scale", 1.0);
    out.live       = get_bool(j, "live", false);
    out.log_id     = get_number(j, "log", 0.0) >= 1.0 ? 1 : 0;
    out.right_axis = get_bool(j, "right_axis", false);
    out.steps      = get_bool(j, "steps", false);
    return true;
}

json groups_to_json(const std::vector<SubplotGroup>& groups)
{
    json groups_json = json::array();
    for (const auto& g : groups)
    {
        json gj;
        gj["title"]  = g.title;
        gj["ylabel"] = g.ylabel;
        if (!g.ylabel_right.empty())
            gj["ylabel_right"] = g.ylabel_right;
        if (g.kind != SubplotKind::Time)
            gj["kind"] = subplot_kind_name(g.kind);
        if (!g.xlabel.empty())
            gj["xlabel"] = g.xlabel;
        if (g.has_range())
            gj["range_s"] = json::array({g.range_from, g.range_to});
        json fields = json::array();
        for (const auto& f : g.fields)
            fields.push_back(field_to_json(f));
        gj["fields"] = std::move(fields);
        groups_json.push_back(std::move(gj));
    }
    return groups_json;
}

std::vector<SubplotGroup> groups_from_json(const json& list)
{
    std::vector<SubplotGroup> out;
    if (!list.is_array())
        return out;
    for (const auto& gj : list)
    {
        if (!gj.is_object())
            continue;
        SubplotGroup group;
        group.title        = get_string(gj, "title");
        group.ylabel       = get_string(gj, "ylabel");
        group.ylabel_right = get_string(gj, "ylabel_right");
        group.kind         = subplot_kind_from_name(get_string(gj, "kind"));
        group.xlabel       = get_string(gj, "xlabel");
        if (const auto range = gj.find("range_s"); range != gj.end() && range->is_array()
                                                   && range->size() == 2 && (*range)[0].is_number()
                                                   && (*range)[1].is_number())
        {
            group.range_from = (*range)[0].get<double>();
            group.range_to   = (*range)[1].get<double>();
        }
        const auto fields_it = gj.find("fields");
        if (fields_it != gj.end() && fields_it->is_array())
        {
            for (const auto& fj : *fields_it)
            {
                AutoPlotField f;
                if (field_from_json(fj, f))
                    group.fields.push_back(std::move(f));
            }
        }
        if (!group.fields.empty())
            out.push_back(std::move(group));
    }
    return out;
}

}   // namespace

std::string Px4Session::default_path()
{
    return (user_config_dir() / "px4_session.json").string();
}

std::string Px4Session::default_presets_dir()
{
    return (user_config_dir() / "presets").string();
}

std::vector<Px4Session::Tab> Px4Session::tabs() const
{
    std::vector<Tab> out = other_tabs;
    if (!groups.empty())
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(std::min(tab_index, out.size())),
                   {title, groups});
    return out;
}

std::string Px4Session::to_json_text() const
{
    json root;
    root["version"]           = version;
    root["last_file"]         = last_file;
    root["link_x"]            = link_x;
    root["show_flight_modes"] = show_flight_modes;
    root["show_events"]       = show_events;
    root["history_window_s"]  = history_window_s;
    root["time_origin"]       = time_origin_key(time_origin);
    if (manual_offset_s != 0.0)
        root["manual_offset_s"] = manual_offset_s;
    if (!link.empty())
    {
        root["link"]           = link;
        root["send_heartbeat"] = send_heartbeat;
        root["rate_requests"]  = rate_requests;
    }
    if (!comparison_file.empty())
    {
        root["comparison_file"]            = comparison_file;
        root["comparison_time_origin"]     = time_origin_key(comparison_time_origin);
        root["comparison_manual_offset_s"] = comparison_manual_offset_s;
    }

    root["groups"] = groups_to_json(groups);
    if (!title.empty())
        root["title"] = title;
    if (!other_tabs.empty())
    {
        json others = json::array();
        for (const Tab& t : other_tabs)
            others.push_back({{"title", t.title}, {"groups", groups_to_json(t.groups)}});
        root["tab_index"]  = tab_index;
        root["other_tabs"] = std::move(others);
    }

    // Invalid UTF-8 (a label from a damaged log) is replaced, not thrown on.
    return root.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
}

bool Px4Session::from_json_text(const std::string& text, std::string& error)
{
    *this = Px4Session{};
    error.clear();

    json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object())
    {
        error = "session file is not valid JSON";
        return false;
    }

    const auto ver = root.find("version");
    if (ver == root.end() || !ver->is_number_integer())
    {
        error = "session file has no version";
        return false;
    }
    const auto file_version = ver->get<int64_t>();
    if (file_version != kVersion)
    {
        error = "unsupported session version " + std::to_string(file_version)
                + " (this build reads version " + std::to_string(kVersion) + ")";
        return false;
    }

    Px4Session s;
    s.last_file         = get_string(root, "last_file");
    s.link_x            = get_bool(root, "link_x", true);
    s.show_flight_modes = get_bool(root, "show_flight_modes", true);
    s.show_events       = get_bool(root, "show_events", true);
    s.history_window_s  = get_number(root, "history_window_s", 60.0);
    if (s.history_window_s <= 0.0)
        s.history_window_s = 60.0;
    s.time_origin                = time_origin_from_key(get_string(root, "time_origin"));
    s.manual_offset_s            = get_number(root, "manual_offset_s", 0.0);
    s.link                       = get_string(root, "link");
    s.send_heartbeat             = get_bool(root, "send_heartbeat", false);
    s.rate_requests              = get_bool(root, "rate_requests", true);
    s.comparison_file            = get_string(root, "comparison_file");
    s.comparison_time_origin     = time_origin_from_key(get_string(root, "comparison_time_origin"));
    s.comparison_manual_offset_s = get_number(root, "comparison_manual_offset_s", 0.0);

    const auto groups_it = root.find("groups");
    if (groups_it != root.end())
    {
        if (!groups_it->is_array())
        {
            error = "session file is damaged: \"groups\" is not a list";
            return false;
        }
        s.groups = groups_from_json(*groups_it);
    }
    s.title = get_string(root, "title");
    if (const auto others = root.find("other_tabs"); others != root.end() && others->is_array())
        for (const auto& tj : *others)
            if (tj.is_object() && tj.contains("groups"))
                if (auto shown = groups_from_json(tj["groups"]); !shown.empty())
                    s.other_tabs.push_back({get_string(tj, "title"), std::move(shown)});
    const double place = get_number(root, "tab_index", 0.0);
    s.tab_index =
        static_cast<size_t>(std::clamp(place, 0.0, static_cast<double>(s.other_tabs.size())));

    *this = std::move(s);
    return true;
}

bool Px4Session::save(const std::string& path, std::string& error) const
{
    error.clear();
    if (path.empty())
    {
        error = "no session path";
        return false;
    }

    std::string text;
    try
    {
        text = to_json_text();
    }
    catch (const std::exception& e)
    {
        error = std::string("cannot serialize session: ") + e.what();
        return false;
    }

    const std::filesystem::path p(path);
    std::error_code             ec;
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path(), ec);

    // Write to a temporary file and rename so a crash never leaves a torn file.
    const std::filesystem::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.is_open())
        {
            error = "cannot write " + tmp.string();
            return false;
        }
        f << text;
        f.close();   // a full disk may only show now
        if (!f)
        {
            std::filesystem::remove(tmp, ec);
            error = "write failed: " + tmp.string();
            return false;
        }
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec)
    {
        std::filesystem::remove(tmp, ec);
        error = "cannot replace " + path;
        return false;
    }
    return true;
}

bool Px4Session::load(const std::string& path, std::string& error)
{
    *this = Px4Session{};
    error.clear();
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open())
    {
        error = "cannot open " + path;
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return from_json_text(text, error);
}

}   // namespace spectra::px4
