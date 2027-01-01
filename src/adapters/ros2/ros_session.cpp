// ros_session.cpp — RosSession save/load implementation (G3).

#include "ros_session.hpp"

#include "core/config_paths.hpp"
#include "core/json_read.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string_view>

namespace spectra::adapters::ros2
{

namespace
{
using json = nlohmann::json;

// Strings that come from outside (paths, topic names, message text, UI layout
// text) are not always valid UTF-8; bad bytes become U+FFFD instead of making
// dump() throw.
std::string dump_json(const json& j, int indent = -1)
{
    return j.dump(indent, ' ', false, json::error_handler_t::replace);
}

std::string panel_legacy_key_to_id_impl(std::string_view legacy_key)
{
    if (legacy_key.starts_with("ros."))
        return std::string(legacy_key);

    static const std::pair<const char*, const char*> kLegacyToId[] = {
        {"topic_list", "ros.topic_list"},
        {"topic_echo", "ros.topic_echo"},
        {"topic_stats", "ros.topic_stats"},
        {"plot_area", "ros.plot_area"},
        {"expression_editor", "ros.expression_editor"},
        {"bag_info", "ros.bag_info"},
        {"bag_playback", "ros.bag_playback"},
        {"log_viewer", "ros.log_viewer"},
        {"diagnostics", "ros.diagnostics"},
        {"node_graph", "ros.node_graph"},
        {"displays_panel", "ros.displays"},
        {"displays", "ros.displays"},
        {"scene_viewport", "ros.scene_viewport"},
        {"inspector_panel", "ros.inspector"},
        {"inspector", "ros.inspector"},
        {"tf_tree", "ros.tf_tree"},
        {"param_editor", "ros.param_editor"},
        {"service_caller", "ros.service_caller"},
    };

    for (const auto& [legacy, id] : kLegacyToId)
    {
        if (legacy_key == legacy)
            return id;
    }
    return std::string(legacy_key);
}

}   // namespace

std::string panel_legacy_key_to_id(std::string_view legacy_key)
{
    return panel_legacy_key_to_id_impl(legacy_key);
}

bool PanelVisibility::visible(std::string_view panel_id, bool default_val) const
{
    const auto it = by_id.find(std::string(panel_id));
    return it != by_id.end() ? it->second : default_val;
}

void PanelVisibility::set_visible(std::string_view panel_id, bool v)
{
    by_id[std::string(panel_id)] = v;
}

PanelVisibility default_panel_visibility()
{
    PanelVisibility panels;
    panels.by_id = {
        {"ros.topic_list", true},
        {"ros.topic_echo", false},
        {"ros.topic_stats", true},
        {"ros.plot_area", true},
        {"ros.expression_editor", false},
        {"ros.bag_info", false},
        {"ros.bag_playback", false},
        {"ros.log_viewer", false},
        {"ros.diagnostics", false},
        {"ros.node_graph", false},
        {"ros.displays", false},
        {"ros.scene_viewport", false},
        {"ros.inspector", false},
        {"ros.tf_tree", false},
        {"ros.param_editor", false},
        {"ros.service_caller", false},
    };
    panels.nav_rail = true;
    return panels;
}

namespace
{

json to_json(const SeriesStyleEntry& style)
{
    json result{
        {"width", style.width},
        {"visible", style.visible},
        {"label", style.label},
        {"scale", style.scale},
        {"offset", style.offset},
        {"line_style", style.line_style},
    };
    if (style.has_color)
        result["color"] = style.color;
    return result;
}

json to_json(const SubscriptionEntry& entry)
{
    json out{
        {"topic", entry.topic},
        {"field_path", entry.field_path},
        {"type_name", entry.type_name},
        {"subplot_slot", entry.subplot_slot},
        {"time_window_s", entry.time_window_s},
        {"scroll_paused", entry.scroll_paused},
        {"time_source", time_source_name(entry.time_source)},
        {"axis_mode", axis_mode_name(entry.axis_mode)},
        {"x_field_path", entry.x_field_path},
        {"y_field_path", entry.y_field_path},
        {"style", to_json(entry.style)},
        {"y_manual", entry.y_manual},
        {"y_min", entry.y_min},
        {"y_max", entry.y_max},
    };
    if (entry.right_axis)
        out["right_axis"] = true;
    return out;
}

json to_json(const ExpressionEntry::VarBinding& binding)
{
    return json{
        {"variable", binding.variable},
        {"topic", binding.topic},
        {"field_path", binding.field_path},
        {"type_name", binding.type_name},
    };
}

json to_json(const ExpressionEntry& entry)
{
    json bindings = json::array();
    for (const auto& binding : entry.bindings)
        bindings.push_back(to_json(binding));

    json out{
        {"expression", entry.expression},
        {"label", entry.label},
        {"subplot_slot", entry.subplot_slot},
        {"time_source", time_source_name(entry.time_source)},
        {"style", to_json(entry.style)},
        {"bindings", std::move(bindings)},
    };
    if (entry.right_axis)
        out["right_axis"] = true;
    return out;
}

json to_json(const ExpressionPresetEntry& entry)
{
    return json{
        {"name", entry.name},
        {"expression", entry.expression},
        {"variables", entry.variables},
    };
}

json to_json(const DisplaySessionEntry& entry)
{
    return json{
        {"type_id", entry.type_id},
        {"topic", entry.topic},
        {"enabled", entry.enabled},
        {"config_blob", entry.config_blob},
    };
}

json to_json(const SceneCameraPose& pose)
{
    return json{
        {"azimuth", pose.azimuth},
        {"elevation", pose.elevation},
        {"distance", pose.distance},
        {"target", pose.target},
        {"projection", pose.projection},
        {"fov", pose.fov},
    };
}

json to_json(const PanelVisibility& panels)
{
    json result = json::object();
    for (const auto& [id, visible] : panels.by_id)
        result[id] = visible;
    result["nav_rail"] = panels.nav_rail;
    return result;
}

json to_json(const TopicMonitorState& topic_monitor)
{
    return json{
        {"show_type", topic_monitor.show_type},
        {"show_hz", topic_monitor.show_hz},
        {"show_pubs", topic_monitor.show_pubs},
        {"show_subs", topic_monitor.show_subs},
        {"show_bw", topic_monitor.show_bw},
        {"show_age", topic_monitor.show_age},
        {"show_hidden", topic_monitor.show_hidden},
    };
}

SeriesStyleEntry series_style_from_json(const json& value)
{
    SeriesStyleEntry style;
    if (!value.is_object())
        return style;

    if (const auto it = value.find("color"); it != value.end() && it->is_array() && it->size() == 4)
    {
        bool numeric = true;
        for (size_t i = 0; i < 4; ++i)
            numeric = numeric && (*it)[i].is_number();
        if (numeric)
        {
            for (size_t i = 0; i < 4; ++i)
                style.color[i] = (*it)[i].get<double>();
            style.has_color = true;
        }
    }
    style.width   = value.value("width", 0.0);
    style.visible = value.value("visible", true);
    style.label   = value.value("label", std::string{});

    // A hand-edited file may hold a zero or non-numeric scale; keep the identity.
    const auto scale_it  = value.find("scale");
    const auto offset_it = value.find("offset");
    if (scale_it != value.end() && scale_it->is_number())
    {
        const double scale = scale_it->get<double>();
        if (std::isfinite(scale) && scale != 0.0)
            style.scale = scale;
    }
    if (offset_it != value.end() && offset_it->is_number())
    {
        const double offset = offset_it->get<double>();
        if (std::isfinite(offset))
            style.offset = offset;
    }
    const auto line_it = value.find("line_style");
    if (line_it != value.end() && line_it->is_string())
        style.line_style = line_it->get<std::string>();
    return style;
}

PanelVisibility panel_visibility_from_json(const json& value)
{
    PanelVisibility panels = default_panel_visibility();
    if (!value.is_object())
        return panels;

    for (auto it = value.begin(); it != value.end(); ++it)
    {
        const std::string key = it.key();
        if (key == "nav_rail")
        {
            if (it->is_boolean())
                panels.nav_rail = it->get<bool>();
            continue;
        }
        if (!it->is_boolean())
            continue;
        panels.by_id[panel_legacy_key_to_id_impl(key)] = it->get<bool>();
    }
    return panels;
}

TopicMonitorState topic_monitor_state_from_json(const json& value)
{
    TopicMonitorState topic_monitor;
    if (!value.is_object())
        return topic_monitor;

    topic_monitor.show_type   = value.value("show_type", true);
    topic_monitor.show_hz     = value.value("show_hz", true);
    topic_monitor.show_pubs   = value.value("show_pubs", true);
    topic_monitor.show_subs   = value.value("show_subs", true);
    topic_monitor.show_bw     = value.value("show_bw", true);
    topic_monitor.show_age    = value.value("show_age", true);
    topic_monitor.show_hidden = value.value("show_hidden", false);
    return topic_monitor;
}

SceneCameraPose scene_camera_pose_from_json(const json& value)
{
    SceneCameraPose pose;
    if (!value.is_object())
        return pose;

    pose.azimuth    = value.value("azimuth", pose.azimuth);
    pose.elevation  = value.value("elevation", pose.elevation);
    pose.distance   = value.value("distance", pose.distance);
    pose.projection = value.value("projection", pose.projection);
    pose.fov        = value.value("fov", pose.fov);

    if (const auto target_it = value.find("target");
        target_it != value.end() && target_it->is_array() && target_it->size() == 3)
    {
        for (size_t i = 0; i < 3; ++i)
            pose.target[i] = (*target_it)[i].get<double>();
    }

    return pose;
}

std::array<double, 4> background_color_from_json(const json& value)
{
    std::array<double, 4> rgba{{0.08, 0.09, 0.12, 1.0}};
    if (!value.is_array() || value.size() != 4)
        return rgba;

    for (size_t i = 0; i < 4; ++i)
        rgba[i] = value[i].get<double>();

    return rgba;
}

json serialize_session_v2_json(const RosSession& session)
{
    json subscriptions = json::array();
    for (const auto& entry : session.subscriptions)
        subscriptions.push_back(to_json(entry));

    json expressions = json::array();
    for (const auto& entry : session.expressions)
        expressions.push_back(to_json(entry));

    json presets = json::array();
    for (const auto& entry : session.expression_presets)
        presets.push_back(to_json(entry));

    json displays = json::array();
    for (const auto& entry : session.displays)
        displays.push_back(to_json(entry));

    return json{
        {"version", SESSION_FORMAT_VERSION},
        {"node_name", session.node_name},
        {"node_ns", session.node_ns},
        {"layout", session.layout},
        {"subplot_rows", session.subplot_rows},
        {"subplot_cols", session.subplot_cols},
        {"time_window_s", session.time_window_s},
        {"pruning_enabled", session.pruning_enabled},
        {"prune_buffer_s", session.prune_buffer_s},
        {"link_x", session.link_x},
        {"bag_path", session.bag_path},
        {"saved_at", session.saved_at},
        {"description", session.description},
        {"subscriptions", std::move(subscriptions)},
        {"expressions", std::move(expressions)},
        {"expression_presets", std::move(presets)},
        {"scene",
         {
             {"fixed_frame", session.fixed_frame},
             {"camera_pose", to_json(session.camera_pose)},
             {"background_color", session.scene_background_color},
             {"displays", std::move(displays)},
         }},
        {"ui",
         {
             {"panels", to_json(session.panels)},
             {"topic_monitor", to_json(session.topic_monitor)},
             {"nav_rail",
              {
                  {"visible", session.panels.nav_rail},
                  {"expanded", session.nav_rail_expanded},
                  {"width", session.nav_rail_width},
              }},
             {"imgui_layout", session.imgui_ini_data},
         }},
    };
}

bool deserialize_session_v2_json(const json& root, RosSession& out, std::string& error_out)
{
    if (!root.is_object())
    {
        error_out = "top-level JSON must be an object";
        return false;
    }

    out                 = RosSession{};
    out.version         = root.value("version", SESSION_FORMAT_VERSION);
    out.node_name       = root.value("node_name", std::string{});
    out.node_ns         = root.value("node_ns", std::string{});
    out.layout          = root.value("layout", std::string{"default"});
    out.subplot_rows    = root.value("subplot_rows", 1);
    out.subplot_cols    = root.value("subplot_cols", 1);
    out.time_window_s   = root.value("time_window_s", 30.0);
    out.pruning_enabled = root.value("pruning_enabled", true);
    out.prune_buffer_s  = root.value("prune_buffer_s", 20.0);
    out.link_x          = root.value("link_x", true);
    out.bag_path        = root.value("bag_path", std::string{});
    out.saved_at        = root.value("saved_at", std::string{});
    out.description     = root.value("description", std::string{});

    if (const auto it = root.find("subscriptions"); it != root.end() && it->is_array())
    {
        for (const auto& item : *it)
        {
            if (!item.is_object())
                continue;
            SubscriptionEntry entry;
            entry.topic         = item.value("topic", std::string{});
            entry.field_path    = item.value("field_path", std::string{});
            entry.type_name     = item.value("type_name", std::string{});
            entry.subplot_slot  = item.value("subplot_slot", 0);
            entry.right_axis    = item.value("right_axis", false);
            entry.time_window_s = item.value("time_window_s", 0.0);
            entry.scroll_paused = item.value("scroll_paused", false);
            entry.time_source =
                time_source_from_name(item.value("time_source", std::string{"receive"}));
            entry.axis_mode =
                axis_mode_from_name(item.value("axis_mode", std::string{"time-series"}));
            entry.x_field_path = item.value("x_field_path", std::string{});
            entry.y_field_path = item.value("y_field_path", std::string{});
            if (const auto style_it = item.find("style"); style_it != item.end())
                entry.style = series_style_from_json(*style_it);
            entry.y_manual = item.value("y_manual", false);
            entry.y_min    = item.value("y_min", 0.0);
            entry.y_max    = item.value("y_max", 1.0);
            if (!entry.topic.empty())
                out.subscriptions.push_back(std::move(entry));
        }
    }

    if (const auto it = root.find("expressions"); it != root.end() && it->is_array())
    {
        for (const auto& item : *it)
        {
            if (!item.is_object())
                continue;
            ExpressionEntry entry;
            entry.expression   = item.value("expression", std::string{});
            entry.label        = item.value("label", std::string{});
            entry.subplot_slot = item.value("subplot_slot", 0);
            entry.right_axis   = item.value("right_axis", false);
            entry.time_source =
                time_source_from_name(item.value("time_source", std::string{"receive"}));
            if (const auto style_it = item.find("style"); style_it != item.end())
                entry.style = series_style_from_json(*style_it);
            if (const auto bindings_it = item.find("bindings");
                bindings_it != item.end() && bindings_it->is_array())
            {
                for (const auto& binding_item : *bindings_it)
                {
                    if (!binding_item.is_object())
                        continue;
                    ExpressionEntry::VarBinding binding;
                    binding.variable   = binding_item.value("variable", std::string{});
                    binding.topic      = binding_item.value("topic", std::string{});
                    binding.field_path = binding_item.value("field_path", std::string{});
                    binding.type_name  = binding_item.value("type_name", std::string{});
                    if (!binding.variable.empty())
                        entry.bindings.push_back(std::move(binding));
                }
            }
            if (!entry.expression.empty())
                out.expressions.push_back(std::move(entry));
        }
    }

    if (const auto it = root.find("expression_presets"); it != root.end() && it->is_array())
    {
        for (const auto& item : *it)
        {
            if (!item.is_object())
                continue;
            ExpressionPresetEntry entry;
            entry.name       = item.value("name", std::string{});
            entry.expression = item.value("expression", std::string{});
            if (const auto vars_it = item.find("variables");
                vars_it != item.end() && vars_it->is_array())
            {
                for (const auto& variable : *vars_it)
                {
                    if (variable.is_string())
                        entry.variables.push_back(variable.get<std::string>());
                }
            }
            if (!entry.name.empty())
                out.expression_presets.push_back(std::move(entry));
        }
    }

    const json& scene =
        root.contains("scene") && root["scene"].is_object() ? root["scene"] : json::object();
    out.fixed_frame = scene.value("fixed_frame", std::string{});
    if (const auto it = scene.find("camera_pose"); it != scene.end())
        out.camera_pose = scene_camera_pose_from_json(*it);
    if (const auto it = scene.find("background_color"); it != scene.end())
        out.scene_background_color = background_color_from_json(*it);
    if (const auto it = scene.find("displays"); it != scene.end() && it->is_array())
    {
        for (const auto& item : *it)
        {
            if (!item.is_object())
                continue;
            DisplaySessionEntry entry;
            entry.type_id     = item.value("type_id", std::string{});
            entry.topic       = item.value("topic", std::string{});
            entry.enabled     = item.value("enabled", true);
            entry.config_blob = item.value("config_blob", std::string{});
            if (!entry.type_id.empty())
                out.displays.push_back(std::move(entry));
        }
    }

    const json& ui = root.contains("ui") && root["ui"].is_object() ? root["ui"] : json::object();
    if (const auto it = ui.find("panels"); it != ui.end())
        out.panels = panel_visibility_from_json(*it);
    else
        out.panels = panel_visibility_from_json(json::object());
    if (const auto it = ui.find("topic_monitor"); it != ui.end())
        out.topic_monitor = topic_monitor_state_from_json(*it);
    const json& nav_rail =
        ui.contains("nav_rail") && ui["nav_rail"].is_object() ? ui["nav_rail"] : json::object();
    out.panels.nav_rail   = nav_rail.value("visible", out.panels.nav_rail);
    out.nav_rail_expanded = nav_rail.value("expanded", false);
    out.nav_rail_width    = nav_rail.value("width", 220.0);
    out.imgui_ini_data    = ui.value("imgui_layout", std::string{});

    return true;
}

}   // namespace

// ===========================================================================
// RosSessionManager — public API
// ===========================================================================

RosSessionManager::RosSessionManager() = default;

// ---------------------------------------------------------------------------
// favorite topics
// ---------------------------------------------------------------------------

std::vector<std::string> RosSessionManager::load_favorites()
{
    std::string content;
    if (!read_file(default_favorites_path(), content))
        return {};

    try
    {
        const json parsed = json::parse(content);
        if (!parsed.is_array())
            return {};
        std::vector<std::string> favorites;
        favorites.reserve(parsed.size());
        for (const auto& item : parsed)
        {
            if (item.is_string())
                favorites.push_back(item.get<std::string>());
        }
        std::sort(favorites.begin(), favorites.end());
        favorites.erase(std::unique(favorites.begin(), favorites.end()), favorites.end());
        return favorites;
    }
    catch (...)
    {
        return {};
    }
}

bool RosSessionManager::save_favorites(const std::vector<std::string>& topics)
{
    std::vector<std::string> sorted = topics;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    if (!ensure_directory(default_favorites_path()))
        return false;

    json out = json::array();
    for (const auto& topic : sorted)
    {
        if (!topic.empty())
            out.push_back(topic);
    }
    return write_file(default_favorites_path(), dump_json(out, 2));
}

bool RosSessionManager::load_param_live_edit()
{
    std::string content;
    if (!read_file(default_param_editor_path(), content))
        return false;
    const json parsed = json::parse(content, nullptr, false);
    const auto on     = parsed.find("live_edit");
    return on != parsed.end() && on->is_boolean() && on->get<bool>();
}

bool RosSessionManager::save_param_live_edit(bool on)
{
    if (!ensure_directory(default_param_editor_path()))
        return false;
    return write_file(default_param_editor_path(), dump_json(json{{"live_edit", on}}, 2));
}

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

namespace
{
// Spectra's config dir (see core/config_paths.hpp); /tmp/.config/spectra when
// no home directory is known (historical fallback).
std::string ros_config_dir()
{
    const std::filesystem::path dir = spectra::user_config_dir();
    if (dir.empty())
        return "/tmp/.config/spectra";
    return dir.string();
}
}   // namespace

std::string RosSessionManager::default_favorites_path()
{
    return ros_config_dir() + "/ros_favorites.json";
}

std::string RosSessionManager::default_param_editor_path()
{
    return ros_config_dir() + "/ros_param_editor.json";
}

std::string RosSessionManager::default_autosave_path()
{
    return ros_config_dir() + "/ros_autosave.session.json";
}

// ---------------------------------------------------------------------------
// serialize (full session)
// ---------------------------------------------------------------------------

std::string RosSessionManager::serialize(const RosSession& session)
{
    RosSession normalized = session;
    normalized.version    = SESSION_FORMAT_VERSION;
    return dump_json(serialize_session_v2_json(normalized), 2) + "\n";
}

// ---------------------------------------------------------------------------
// Version 1 files: flat, written by hand-made code, so damaged ones are read too
// ---------------------------------------------------------------------------

static int read_int(const JsonValue& json, std::string_view key, int fallback)
{
    return static_cast<int>(std::clamp(json.number(key, fallback),
                                       static_cast<double>(std::numeric_limits<int>::min()),
                                       static_cast<double>(std::numeric_limits<int>::max())));
}

static ExpressionEntry read_v1_expression(const JsonValue& json)
{
    ExpressionEntry e;
    e.expression   = json.text("expression");
    e.label        = json.text("label");
    e.subplot_slot = read_int(json, "subplot_slot", 0);
    for (const JsonValue& binding : json.objects("bindings"))
    {
        ExpressionEntry::VarBinding b;
        b.variable   = binding.text("variable");
        b.topic      = binding.text("topic");
        b.field_path = binding.text("field_path");
        if (!b.variable.empty())
            e.bindings.push_back(std::move(b));
    }
    return e;
}

static RosSession read_v1_session(const JsonValue& json)
{
    RosSession out;
    out.version   = 1;
    out.node_name = json.text("node_name");
    out.node_ns   = json.text("node_ns");
    out.layout    = json.text("layout");
    if (out.layout.empty())
        out.layout = "default";
    out.subplot_rows      = read_int(json, "subplot_rows", 1);
    out.subplot_cols      = read_int(json, "subplot_cols", 1);
    out.time_window_s     = json.number("time_window_s", 30.0);
    out.pruning_enabled   = json.flag("pruning_enabled", true);
    out.prune_buffer_s    = json.number("prune_buffer_s", 20.0);
    out.nav_rail_expanded = json.flag("nav_rail_expanded", false);
    out.nav_rail_width    = json.number("nav_rail_width", 220.0);
    out.fixed_frame       = json.text("fixed_frame");
    out.saved_at          = json.text("saved_at");
    out.description       = json.text("description");

    for (const JsonValue& item : json.objects("subscriptions"))
    {
        SubscriptionEntry e;
        e.topic         = item.text("topic");
        e.field_path    = item.text("field_path");
        e.type_name     = item.text("type_name");
        e.subplot_slot  = read_int(item, "subplot_slot", 0);
        e.time_window_s = item.number("time_window_s", 0.0);
        e.scroll_paused = item.flag("scroll_paused", false);
        if (!e.topic.empty())
            out.subscriptions.push_back(std::move(e));
    }
    for (const JsonValue& item : json.objects("expressions"))
    {
        if (ExpressionEntry e = read_v1_expression(item); !e.expression.empty())
            out.expressions.push_back(std::move(e));
    }
    for (const JsonValue& item : json.objects("expression_presets"))
    {
        ExpressionPresetEntry e;
        e.name       = item.text("name");
        e.expression = item.text("expression");
        e.variables  = item.texts("variables");
        if (!e.name.empty())
            out.expression_presets.push_back(std::move(e));
    }
    for (const JsonValue& item : json.objects("displays"))
    {
        DisplaySessionEntry e;
        e.type_id     = item.text("type_id");
        e.topic       = item.text("topic");
        e.enabled     = item.flag("enabled", true);
        e.config_blob = item.text("config_blob");
        if (!e.type_id.empty())
            out.displays.push_back(std::move(e));
    }

    out.panels = panel_visibility_from_json(
        nlohmann::json::parse(json.find("panels").dump(), nullptr, false));
    if (const JsonValue monitor = json.find("topic_monitor"); monitor.is_object())
    {
        TopicMonitorState& state = out.topic_monitor;
        state.show_type          = monitor.flag("show_type", true);
        state.show_hz            = monitor.flag("show_hz", true);
        state.show_pubs          = monitor.flag("show_pubs", true);
        state.show_subs          = monitor.flag("show_subs", true);
        state.show_bw            = monitor.flag("show_bw", true);
        state.show_age           = monitor.flag("show_age", true);
        state.show_hidden        = monitor.flag("show_hidden", false);
    }
    out.imgui_ini_data = json.text("imgui_layout");
    return out;
}

// ---------------------------------------------------------------------------
// deserialize (full session)
// ---------------------------------------------------------------------------

bool RosSessionManager::deserialize(const std::string& text,
                                    RosSession&        out,
                                    std::string&       error_out)
{
    if (text.empty())
    {
        error_out = "empty input";
        return false;
    }

    const JsonValue saved = read_json(text);
    const int       ver   = read_int(saved, "version", 1);
    if (ver > SESSION_FORMAT_VERSION)
    {
        error_out = "session format version " + std::to_string(ver) + " is newer than supported ("
                    + std::to_string(SESSION_FORMAT_VERSION) + ")";
        return false;
    }

    if (ver <= 1)
    {
        out = read_v1_session(saved);
        return true;
    }

    try
    {
        const json root = json::parse(text);
        return deserialize_session_v2_json(root, out, error_out);
    }
    catch (const nlohmann::json::parse_error& e)
    {
        error_out = e.what();
        return false;
    }
    catch (const nlohmann::json::type_error& e)
    {
        error_out = e.what();
        return false;
    }
}

// ===========================================================================
// File I/O helpers
// ===========================================================================

bool RosSessionManager::ensure_directory(const std::string& path)
{
    try
    {
        std::filesystem::path p(path);
        auto                  dir = p.parent_path();
        if (!dir.empty() && !std::filesystem::exists(dir))
        {
            std::filesystem::create_directories(dir);
        }
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool RosSessionManager::write_file(const std::string& path, const std::string& content)
{
    // Atomic write: write to a temp file then rename.
    std::string tmp = path + ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!ofs.is_open())
            return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!ofs.good())
            return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        // Fallback: copy then remove (different filesystems).
        std::filesystem::copy_file(tmp,
                                   path,
                                   std::filesystem::copy_options::overwrite_existing,
                                   ec);
        std::filesystem::remove(tmp, ec);
        return !ec;
    }
    return true;
}

bool RosSessionManager::read_file(const std::string& path, std::string& content_out)
{
    std::ifstream ifs(path, std::ios::in | std::ios::binary);
    if (!ifs.is_open())
        return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    if (!ifs.good() && !ifs.eof())
        return false;
    content_out = ss.str();
    return true;
}

}   // namespace spectra::adapters::ros2
