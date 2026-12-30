#include "settings_store.hpp"
#include "core/config_paths.hpp"
#include "core/json_key.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <spectra/figure.hpp>
#include <spectra/style.hpp>
#include <sstream>

#include "core/axis_ticks.hpp"
#include "core/time_zone.hpp"
#include "platform/reduced_motion.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/workspace_document.hpp"

namespace spectra::ui::settings
{

namespace
{

std::string escape_json(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s)
    {
        switch (c)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += c;
                break;
        }
    }
    return out;
}

// A string value with its JSON escapes resolved.
std::string read_json_string(const std::string& json, const std::string& key)
{
    auto pos = json_find_key(json, key);
    if (pos == std::string::npos)
        return {};
    pos = json.find(':', pos + key.size() + 2);
    if (pos == std::string::npos)
        return {};
    pos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos || json[pos] != '"')
        return {};
    std::string value;
    for (++pos; pos < json.size() && json[pos] != '"'; ++pos)
    {
        char c = json[pos];
        if (c == '\\' && pos + 1 < json.size())
        {
            const char e = json[++pos];
            c            = e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e;
        }
        value += c;
    }
    return value;
}

bool read_json_bool(const std::string& json, const std::string& key, bool def)
{
    std::string search = "\"" + key + "\"";
    auto        pos    = json_find_key(json, key);
    if (pos == std::string::npos)
        return def;
    pos = json.find(':', pos + search.size());
    if (pos == std::string::npos)
        return def;
    auto   rest  = json.substr(pos + 1, 10);
    size_t start = rest.find_first_not_of(" \t\n\r");
    if (start == std::string::npos)
        return def;
    if (rest.substr(start, 4) == "true")
        return true;
    if (rest.substr(start, 5) == "false")
        return false;
    return def;
}

// Reads a JSON array of strings ("key": ["a", "b"]), unescaping \\ \" \n \r \t.
std::vector<std::string> read_json_string_array(const std::string& json, const std::string& key)
{
    std::vector<std::string> out;
    auto                     pos = json_find_key(json, key);
    if (pos == std::string::npos)
        return out;
    pos = json.find(':', pos + key.size() + 2);
    if (pos == std::string::npos)
        return out;
    pos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos || json[pos] != '[')
        return out;
    ++pos;
    while (pos < json.size())
    {
        pos = json.find_first_not_of(" \t\r\n,", pos);
        if (pos == std::string::npos || json[pos] == ']')
            break;
        if (json[pos] != '"')
            break;   // not a string array
        std::string value;
        ++pos;
        while (pos < json.size() && json[pos] != '"')
        {
            char c = json[pos];
            if (c == '\\' && pos + 1 < json.size())
            {
                const char e = json[++pos];
                c            = e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e;
            }
            value += c;
            ++pos;
        }
        ++pos;   // closing quote
        out.push_back(std::move(value));
    }
    return out;
}

double read_json_number(const std::string& json, const std::string& key, double def)
{
    auto pos = json_find_key(json, key);
    if (pos == std::string::npos)
        return def;
    pos = json.find(':', pos + key.size() + 2);
    if (pos == std::string::npos)
        return def;
    const char*  begin = json.c_str() + pos + 1;
    char*        end   = nullptr;
    const double v     = std::strtod(begin, &end);
    return (end == begin || !std::isfinite(v)) ? def : v;
}

const char* transform_output_key(SeriesTransformMode mode)
{
    switch (mode)
    {
        case SeriesTransformMode::Overwrite:
            return "replace";
        case SeriesTransformMode::NewSubplot:
            return "new_subplot";
        case SeriesTransformMode::Copy:
            break;
    }
    return "same_plot";
}

SeriesTransformMode transform_output_from_key(const std::string& key)
{
    if (key == "replace")
        return SeriesTransformMode::Overwrite;
    if (key == "new_subplot")
        return SeriesTransformMode::NewSubplot;
    return SeriesTransformMode::Copy;
}

// The key of an add-on in the settings: its name in lower case, escaped as in the
// file, where the keys are looked up as they are written.
std::string addon_key(std::string_view addon)
{
    std::string key = escape_json(std::string(addon));
    std::ranges::transform(key,
                           key.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return key;
}

// The keys start with @p prefix: they are looked up in the whole file.
void write_window(std::ostringstream& os, const RememberedWindow& w, const std::string& prefix = "")
{
    const auto flag = [](bool v) { return v ? "true" : "false"; };
    os << "  \"" << prefix << "window\": {\n";
    os << "    \"" << prefix << "window_x\": " << w.at.rect.x << ",\n";
    os << "    \"" << prefix << "window_y\": " << w.at.rect.y << ",\n";
    os << "    \"" << prefix << "window_width\": " << w.at.rect.w << ",\n";
    os << "    \"" << prefix << "window_height\": " << w.at.rect.h << ",\n";
    os << "    \"" << prefix << "window_scale\": " << w.at.scale << ",\n";
    os << "    \"" << prefix << "window_positioned\": " << flag(w.at.positioned) << ",\n";
    os << "    \"" << prefix << "window_maximized\": " << flag(w.at.maximized) << ",\n";
    os << "    \"" << prefix << "window_nav_rail\": " << flag(w.nav_rail) << ",\n";
    os << "    \"" << prefix << "window_nav_rail_expanded\": " << flag(w.nav_rail_expanded)
       << ",\n";
    os << "    \"" << prefix << "window_panels\": [";
    for (size_t i = 0; i < w.panels.size(); ++i)
        os << (i ? ", " : "") << '"' << escape_json(w.panels[i]) << '"';
    os << "],\n";
    os << "    \"" << prefix << "window_data_width\": " << w.data_width << ",\n";
    os << "    \"" << prefix << "window_inspector_width\": " << w.inspector_width << ",\n";
    os << "    \"" << prefix << R"(window_docking": ")" << escape_json(w.docking) << "\",\n";
    os << "    \"" << prefix << "window_docking_scale\": " << w.docking_scale << "\n";
    os << "  },\n";
}

RememberedWindow read_window(const std::string& json, const std::string& prefix = "")
{
    RememberedWindow w;
    // No screen is further away than this.
    const auto pixels = [&](const std::string& key)
    { return static_cast<int>(std::clamp(read_json_number(json, key, 0.0), -1e6, 1e6)); };
    const auto width = [&](const std::string& key)
    { return static_cast<float>(std::clamp(read_json_number(json, key, 0.0), 0.0, 1e4)); };
    const auto factor = [&](const std::string& key)
    {
        const double v = read_json_number(json, key, 1.0);
        return v >= 0.1 && v <= 20.0 ? static_cast<float>(v) : 1.0f;
    };
    w.at.rect       = {pixels(prefix + "window_x"),
                       pixels(prefix + "window_y"),
                       std::max(0, pixels(prefix + "window_width")),
                       std::max(0, pixels(prefix + "window_height"))};
    w.at.scale      = factor(prefix + "window_scale");
    w.at.positioned = read_json_bool(json, prefix + "window_positioned", w.at.positioned);
    w.at.maximized  = read_json_bool(json, prefix + "window_maximized", w.at.maximized);
    w.nav_rail      = read_json_bool(json, prefix + "window_nav_rail", w.nav_rail);
    w.nav_rail_expanded =
        read_json_bool(json, prefix + "window_nav_rail_expanded", w.nav_rail_expanded);
    w.panels          = read_json_string_array(json, prefix + "window_panels");
    w.data_width      = width(prefix + "window_data_width");
    w.inspector_width = width(prefix + "window_inspector_width");
    w.docking         = read_json_string(json, prefix + "window_docking");
    w.docking_scale   = factor(prefix + "window_docking_scale");
    return w;
}

std::string serialize(const SettingsData& d)
{
    std::ostringstream os;
    os << "{\n";
    os << "  \"version\": 1,\n";
    os << "  \"ui\": {\n";
    os << R"(    "default_theme": ")" << escape_json(d.default_theme) << "\",\n";
    os << R"(    "default_data_palette": ")" << escape_json(d.default_data_palette) << "\",\n";
    os << R"(    "last_dark_theme": ")" << escape_json(d.last_dark_theme) << "\",\n";
    os << R"(    "last_light_theme": ")" << escape_json(d.last_light_theme) << "\",\n";
    os << "    \"startup_inspector_visible\": " << (d.inspector_visible ? "true" : "false")
       << ",\n";
    os << "    \"nav_rail_visible\": " << (d.nav_rail_visible ? "true" : "false") << ",\n";
    os << "    \"timeline_visible\": " << (d.timeline_visible ? "true" : "false") << ",\n";
    os << "    \"remember_window\": " << (d.remember_window ? "true" : "false") << ",\n";
    os << "    \"check_for_updates\": " << (d.check_for_updates ? "true" : "false") << ",\n";
    os << "    \"updates_checked_at\": " << d.updates_checked_at << ",\n";
    os << "    \"ui_scale\": " << d.ui_scale << ",\n";
    os << "    \"motion\": \"" << motion_key(d.motion) << "\",\n";
    os << "    \"transform_output\": \"" << transform_output_key(d.transform_output) << "\"\n";
    os << "  },\n";
    os << "  \"plot_defaults\": {\n";
    os << "    \"plot_line_width\": " << d.plot.line_width << ",\n";
    os << "    \"plot_marker_size\": " << d.plot.marker_size << ",\n";
    os << "    \"plot_text_size\": " << d.plot.text_size << ",\n";
    os << "    \"plot_grid\": " << (d.plot.grid ? "true" : "false") << ",\n";
    os << "    \"plot_legend_position\": " << d.plot.legend_position << ",\n";
    os << "    \"plot_tick_number_format\": " << d.plot.tick_number_format << ",\n";
    os << "    \"plot_decimal_comma\": " << (d.plot.decimal_comma ? "true" : "false") << ",\n";
    os << R"(    "plot_time_zone": ")" << escape_json(d.plot.time_zone) << "\"\n";
    os << "  },\n";
    write_window(os, d.window);
    os << "  \"addon_windows\": [";
    for (bool first = true; const auto& [addon, window] : d.addon_windows)
    {
        os << (first ? "" : ", ") << '"' << addon << '"';
        first = false;
    }
    os << "],\n";
    for (const auto& [addon, window] : d.addon_windows)
        write_window(os, window, addon + ".");
    // Keys are unique across the file (the reader looks them up by name).
    const ExportDialogSettings& e = d.export_dialog;
    os << "  \"export\": {\n";
    os << R"(    "export_format": ")" << export_format_extension(e.format) << "\",\n";
    os << R"(    "export_theme": ")" << escape_json(e.theme) << "\",\n";
    os << R"(    "export_style": ")" << escape_json(e.style) << "\",\n";
    os << R"(    "export_unit": ")" << (e.unit == ExportSizeUnit::Inches ? "in" : "px") << "\",\n";
    os << "    \"export_width_px\": " << e.width_px << ",\n";
    os << "    \"export_height_px\": " << e.height_px << ",\n";
    os << "    \"export_width_in\": " << e.width_in << ",\n";
    os << "    \"export_height_in\": " << e.height_in << ",\n";
    os << "    \"export_dpi\": " << e.dpi << ",\n";
    os << "    \"export_scale\": " << e.scale << ",\n";
    os << "    \"export_transparent\": " << (e.transparent ? "true" : "false") << ",\n";
    os << "    \"export_vectors_only\": " << (e.vectors_only ? "true" : "false") << ",\n";
    os << "    \"export_notes\": " << (e.notes ? "true" : "false") << "\n";
    os << "  },\n";
    // Glass / transparency (Settings -> Appearance).  "glass_custom" is always
    // written so a reader can tell "defaults" from "file predates glass".
    os << "  \"glass\": {\n";
    os << "    \"glass_custom\": " << (d.glass ? "true" : "false");
    if (d.glass)
    {
        const ui::ThemeGlassSettings& g = *d.glass;
        os << ",\n";
        os << R"(    "glass_theme": ")" << escape_json(d.glass_theme) << "\",\n";
        os << "    \"glass_master_intensity\": " << g.master_intensity << ",\n";
        os << "    \"glass_panel_alpha\": " << g.panel_alpha << ",\n";
        os << "    \"glass_plot_alpha\": " << g.plot_alpha << ",\n";
        os << "    \"glass_toolbar_alpha\": " << g.toolbar_alpha << ",\n";
        os << "    \"glass_glow_strength\": " << g.glow_strength << ",\n";
        os << "    \"glass_blur_enabled\": " << (g.blur_enabled ? "true" : "false");
    }
    os << "\n  },\n";
    os << R"(  "last_export_dir": ")" << escape_json(d.last_export_dir) << "\",\n";
    os << "  \"recent_files\": [";
    for (size_t i = 0; i < d.recent_files.size(); ++i)
        os << (i ? ", " : "") << '"' << escape_json(d.recent_files[i]) << '"';
    os << "],\n";
    os << "  \"disabled_native_plugins\": [";
    for (size_t i = 0; i < d.disabled_native_plugins.size(); ++i)
        os << (i ? ", " : "") << '"' << escape_json(d.disabled_native_plugins[i]) << '"';
    os << "],\n";
    os << "  \"enabled_native_plugins\": [";
    for (size_t i = 0; i < d.enabled_native_plugins.size(); ++i)
        os << (i ? ", " : "") << '"' << escape_json(d.enabled_native_plugins[i]) << '"';
    os << "],\n";
    os << "  \"plugin_scan_dirs\": [";
    for (size_t i = 0; i < d.plugin_scan_dirs.size(); ++i)
        os << (i ? ", " : "") << '"' << escape_json(d.plugin_scan_dirs[i]) << '"';
    os << "],\n";
    os << "  \"disabled_plugins\": [";
    for (size_t i = 0; i < d.disabled_plugins.size(); ++i)
        os << (i ? ", " : "") << '"' << escape_json(d.disabled_plugins[i]) << '"';
    os << "],\n";
    // Formula presets as three arrays of the same length (name, formula, x/y).
    auto preset_array = [&](const char* key, auto field)
    {
        os << "  \"" << key << "\": [";
        for (size_t i = 0; i < d.formula_presets.size(); ++i)
            os << (i ? ", " : "") << '"' << escape_json(field(d.formula_presets[i])) << '"';
        os << "]";
    };
    preset_array("formula_preset_names", [](const FormulaPreset& p) { return p.name; });
    os << ",\n";
    preset_array("formula_preset_formulas", [](const FormulaPreset& p) { return p.formula; });
    os << ",\n";
    preset_array("formula_preset_targets",
                 [](const FormulaPreset& p) { return std::string(p.to_x ? "x" : "y"); });
    os << "\n";
    os << "}\n";
    return os.str();
}

// @p now with every setting that did not change since @p before taken from
// @p file, which another process may have written.
SettingsData merge_with_file(const SettingsData& file,
                             const SettingsData& before,
                             const SettingsData& now)
{
    SettingsData out  = now;
    auto         take = [&](auto member)
    {
        if (now.*member == before.*member)
            out.*member = file.*member;
    };
    take(&SettingsData::plot);
    take(&SettingsData::default_theme);
    take(&SettingsData::default_data_palette);
    take(&SettingsData::last_dark_theme);
    take(&SettingsData::last_light_theme);
    take(&SettingsData::inspector_visible);
    take(&SettingsData::nav_rail_visible);
    take(&SettingsData::timeline_visible);
    take(&SettingsData::remember_window);
    take(&SettingsData::window);
    // Of the windows of add-ons only those that changed here: another program writes
    // its own, or forgets them all.
    out.addon_windows = file.addon_windows;
    for (const auto& [addon, window] : before.addon_windows)
        if (!now.addon_windows.contains(addon))
            out.addon_windows.erase(addon);
    for (const auto& [addon, window] : now.addon_windows)
    {
        const auto was = before.addon_windows.find(addon);
        if (was == before.addon_windows.end() || was->second != window)
            out.addon_windows[addon] = window;
    }
    take(&SettingsData::check_for_updates);
    take(&SettingsData::updates_checked_at);
    take(&SettingsData::ui_scale);
    take(&SettingsData::motion);
    take(&SettingsData::transform_output);
    take(&SettingsData::last_export_dir);
    take(&SettingsData::export_dialog);
    // The switch of a plugin is one choice kept in two lists.
    out.disabled_native_plugins = file.disabled_native_plugins;
    out.enabled_native_plugins  = file.enabled_native_plugins;
    const auto listed           = [](const std::vector<std::string>& names, const std::string& name)
    { return std::ranges::find(names, name) != names.end(); };
    for (const auto* names : {&before.disabled_native_plugins,
                              &before.enabled_native_plugins,
                              &now.disabled_native_plugins,
                              &now.enabled_native_plugins})
        for (const std::string& name : *names)
        {
            const bool off = listed(now.disabled_native_plugins, name);
            const bool on  = listed(now.enabled_native_plugins, name);
            if (off == listed(before.disabled_native_plugins, name)
                && on == listed(before.enabled_native_plugins, name))
                continue;
            std::erase(out.disabled_native_plugins, name);
            std::erase(out.enabled_native_plugins, name);
            if (off)
                out.disabled_native_plugins.push_back(name);
            if (on)
                out.enabled_native_plugins.push_back(name);
        }
    take(&SettingsData::plugin_scan_dirs);
    take(&SettingsData::disabled_plugins);
    take(&SettingsData::formula_presets);
    if (now.glass == before.glass && now.glass_theme == before.glass_theme)
    {
        out.glass       = file.glass;
        out.glass_theme = file.glass_theme;
    }
    if (now.recent_files == before.recent_files)
    {
        out.recent_files = file.recent_files;
        return out;
    }
    // Both changed: this list first, then what the other process added.
    auto has = [](const std::vector<std::string>& list, const std::string& f)
    { return std::find(list.begin(), list.end(), f) != list.end(); };
    for (const std::string& f : file.recent_files)
    {
        if (out.recent_files.size() < MAX_RECENT_FILES && !has(out.recent_files, f)
            && !has(before.recent_files, f))
            out.recent_files.push_back(f);
    }
    return out;
}

}   // namespace

StartupTheme resolve_startup_theme(const SettingsData* user,
                                   const std::string&  theme,
                                   const std::string&  data_palette)
{
    const SettingsData  defaults;
    const SettingsData& base = user ? *user : defaults;

    StartupTheme out;
    out.theme        = !theme.empty() ? theme : base.default_theme;
    out.data_palette = !data_palette.empty() ? data_palette : base.default_data_palette;
    if (out.theme.empty())
        out.theme = defaults.default_theme;
    if (out.data_palette.empty())
        out.data_palette = defaults.default_data_palette;
    return out;
}

// ─── SettingsStore ───────────────────────────────────────────────────────────

RememberedWindow& remembered_window(SettingsData& d, std::string_view addon)
{
    return addon.empty() ? d.window : d.addon_windows[addon_key(addon)];
}

const RememberedWindow& remembered_window(const SettingsData& d, std::string_view addon)
{
    static const RememberedWindow none;
    if (addon.empty())
        return d.window;
    const auto it = d.addon_windows.find(addon_key(addon));
    return it == d.addon_windows.end() ? none : it->second;
}

void set_native_plugin_enabled(SettingsData& d, const std::string& name, bool enabled)
{
    std::erase(d.disabled_native_plugins, name);
    std::erase(d.enabled_native_plugins, name);
    (enabled ? d.enabled_native_plugins : d.disabled_native_plugins).push_back(name);
}

std::string SettingsStore::default_path()
{
    std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        dir = std::filesystem::path(".") / ".config" / "spectra";
    return (dir / "settings.json").string();
}

bool SettingsStore::load()
{
    return load(default_path());
}

bool SettingsStore::load(const std::string& path)
{
    std::ifstream f(path);
    if (!f.is_open())
        return false;
    std::string json(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>{});

    const std::string theme = read_json_string(json, "default_theme");
    if (!theme.empty())
        data_.default_theme = theme;

    const std::string palette = read_json_string(json, "default_data_palette");
    if (!palette.empty())
        data_.default_data_palette = palette;

    const std::string last_dark = read_json_string(json, "last_dark_theme");
    if (!last_dark.empty())
        data_.last_dark_theme = last_dark;
    const std::string last_light = read_json_string(json, "last_light_theme");
    if (!last_light.empty())
        data_.last_light_theme = last_light;

    // Not the legacy "inspector_visible" key (see SettingsData).
    data_.inspector_visible =
        read_json_bool(json, "startup_inspector_visible", data_.inspector_visible);
    data_.nav_rail_visible = read_json_bool(json, "nav_rail_visible", data_.nav_rail_visible);
    data_.timeline_visible = read_json_bool(json, "timeline_visible", data_.timeline_visible);
    data_.remember_window  = read_json_bool(json, "remember_window", data_.remember_window);
    data_.window           = read_window(json);
    data_.addon_windows.clear();
    for (const std::string& name : read_json_string_array(json, "addon_windows"))
        if (const std::string addon = addon_key(name); !addon.empty())
            data_.addon_windows[addon] = read_window(json, addon + ".");
    data_.check_for_updates  = read_json_bool(json, "check_for_updates", data_.check_for_updates);
    data_.updates_checked_at = static_cast<int64_t>(
        std::clamp(read_json_number(json, "updates_checked_at", 0.0), 0.0, 1e15));
    data_.ui_scale = ui::ThemeManager::clamp_ui_scale(
        static_cast<float>(read_json_number(json, "ui_scale", data_.ui_scale)));
    data_.motion = motion_from_key(read_json_string(json, "motion"));
    if (const std::string output = read_json_string(json, "transform_output"); !output.empty())
        data_.transform_output = transform_output_from_key(output);
    else if (read_json_bool(json, "transform_overwrite", false))
        data_.transform_output = SeriesTransformMode::Overwrite;
    {
        PlotDefaults p;
        p.line_width = static_cast<float>(read_json_number(json, "plot_line_width", p.line_width));
        p.marker_size =
            static_cast<float>(read_json_number(json, "plot_marker_size", p.marker_size));
        p.text_size = static_cast<float>(read_json_number(json, "plot_text_size", p.text_size));
        p.grid      = read_json_bool(json, "plot_grid", p.grid);
        p.legend_position =
            static_cast<int>(read_json_number(json, "plot_legend_position", p.legend_position));
        p.tick_number_format = static_cast<int>(
            read_json_number(json, "plot_tick_number_format", p.tick_number_format));
        p.decimal_comma = read_json_bool(json, "plot_decimal_comma", p.decimal_comma);
        p.time_zone     = read_json_string(json, "plot_time_zone");
        data_.plot      = sanitize_plot_defaults(p);
    }

    {
        ExportDialogSettings& e   = data_.export_dialog;
        const std::string     fmt = read_json_string(json, "export_format");
        if (!fmt.empty())
            e.format = export_format_from_string(fmt);
        const std::string theme = read_json_string(json, "export_theme");
        if (!theme.empty())
            e.theme = theme;
        e.style       = read_json_string(json, "export_style");
        e.unit        = read_json_string(json, "export_unit") == "in" ? ExportSizeUnit::Inches
                                                                      : ExportSizeUnit::Pixels;
        auto read_u32 = [&](const char* key, uint32_t def)
        {
            const double v = read_json_number(json, key, def);
            return (v >= 0.0 && v <= MAX_EXPORT_PIXELS) ? static_cast<uint32_t>(v) : def;
        };
        e.width_px    = read_u32("export_width_px", e.width_px);
        e.height_px   = read_u32("export_height_px", e.height_px);
        e.width_in    = static_cast<float>(read_json_number(json, "export_width_in", e.width_in));
        e.height_in   = static_cast<float>(read_json_number(json, "export_height_in", e.height_in));
        e.dpi         = static_cast<float>(read_json_number(json, "export_dpi", e.dpi));
        e.scale       = static_cast<float>(read_json_number(json, "export_scale", e.scale));
        e.transparent = read_json_bool(json, "export_transparent", e.transparent);
        e.vectors_only = read_json_bool(json, "export_vectors_only", e.vectors_only);
        e.notes        = read_json_bool(json, "export_notes", e.notes);
        e              = sanitized(e);
    }
    has_saved_glass_ = json_has_key_token(json, "glass_custom");
    data_.glass.reset();
    data_.glass_theme.clear();
    if (read_json_bool(json, "glass_custom", false))
    {
        const std::string glass_theme = read_json_string(json, "glass_theme");
        if (!glass_theme.empty())
        {
            ui::ThemeGlassSettings g;
            auto                   read_f = [&](const char* key, float def)
            { return static_cast<float>(read_json_number(json, key, def)); };
            g.master_intensity = read_f("glass_master_intensity", g.master_intensity);
            g.panel_alpha      = read_f("glass_panel_alpha", g.panel_alpha);
            g.plot_alpha       = read_f("glass_plot_alpha", g.plot_alpha);
            g.toolbar_alpha    = read_f("glass_toolbar_alpha", g.toolbar_alpha);
            g.glow_strength    = read_f("glass_glow_strength", g.glow_strength);
            g.blur_enabled     = read_json_bool(json, "glass_blur_enabled", g.blur_enabled);
            g.clamp();
            data_.glass       = g;
            data_.glass_theme = glass_theme;
        }
    }

    data_.last_export_dir = read_json_string(json, "last_export_dir");

    data_.recent_files.clear();
    for (const std::string& f : read_json_string_array(json, "recent_files"))
    {
        if (!f.empty()
            && std::find(data_.recent_files.begin(), data_.recent_files.end(), f)
                   == data_.recent_files.end()
            && data_.recent_files.size() < MAX_RECENT_FILES)
            data_.recent_files.push_back(f);
    }

    for (auto* names : {&data_.disabled_native_plugins, &data_.enabled_native_plugins})
    {
        names->clear();
        for (const std::string& name : read_json_string_array(
                 json,
                 names == &data_.disabled_native_plugins ? "disabled_native_plugins"
                                                         : "enabled_native_plugins"))
        {
            if (!name.empty() && std::ranges::find(*names, name) == names->end())
                names->push_back(name);
        }
    }

    data_.plugin_scan_dirs.clear();
    for (const std::string& dir : read_json_string_array(json, "plugin_scan_dirs"))
    {
        if (!dir.empty()
            && std::find(data_.plugin_scan_dirs.begin(), data_.plugin_scan_dirs.end(), dir)
                   == data_.plugin_scan_dirs.end())
            data_.plugin_scan_dirs.push_back(dir);
    }

    data_.disabled_plugins.clear();
    for (const std::string& path : read_json_string_array(json, "disabled_plugins"))
    {
        if (!path.empty()
            && std::find(data_.disabled_plugins.begin(), data_.disabled_plugins.end(), path)
                   == data_.disabled_plugins.end())
            data_.disabled_plugins.push_back(path);
    }

    data_.formula_presets.clear();
    {
        const auto names    = read_json_string_array(json, "formula_preset_names");
        const auto formulas = read_json_string_array(json, "formula_preset_formulas");
        const auto targets  = read_json_string_array(json, "formula_preset_targets");
        for (size_t i = 0; i < names.size() && i < formulas.size(); ++i)
        {
            if (names[i].empty() || formulas[i].empty())
                continue;
            FormulaPreset p;
            p.name    = names[i];
            p.formula = formulas[i];
            p.to_x    = i < targets.size() && targets[i] == "x";
            data_.formula_presets.push_back(std::move(p));
        }
    }

    loaded_path_ = path;
    saved_       = data_;
    return true;
}

bool SettingsStore::save()
{
    const std::string path = loaded_path_.empty() ? default_path() : loaded_path_;
    // Another running Spectra may have saved since: write only what changed
    // here and keep the rest of the file.
    SettingsStore file;
    file.data_ = data_;
    file.load(path);
    file.data_ = merge_with_file(file.data_, saved_, data_);
    if (!file.save(path, &save_error_))
    {
        if (save_error_.empty())
            save_error_ = "cannot write " + path;
        return false;
    }
    saved_ = data_;
    save_error_.clear();
    return true;
}

bool SettingsStore::save(const std::string& path, std::string* error) const
{
    std::filesystem::path p(path);
    if (p.has_parent_path())
    {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    return WorkspaceDocument::write_file(path, serialize(data_), error);
}

void SettingsStore::apply_to(ui::ThemeManager& tm) const
{
    apply_startup_appearance(tm, &data_);
}

const char* motion_key(Motion m)
{
    switch (m)
    {
        case Motion::Full:
            return "full";
        case Motion::Reduced:
            return "reduced";
        case Motion::System:
            break;
    }
    return "system";
}

Motion motion_from_key(const std::string& key)
{
    return key == "full" ? Motion::Full : (key == "reduced" ? Motion::Reduced : Motion::System);
}

bool SettingsStore::reduces_motion() const
{
    if (data_.motion != Motion::System)
        return data_.motion == Motion::Reduced;
    if (!system_reduces_motion_)
        system_reduces_motion_ = platform::system_prefers_reduced_motion();
    return *system_reduces_motion_;
}

bool SettingsStore::migrate_legacy_glass(const ui::ThemeManager& tm)
{
    if (has_saved_glass_)
        return false;
    std::string            theme;
    ui::ThemeGlassSettings g;
    if (!tm.read_default_glass(theme, g))
        return false;
    // Mark the file as migrated even when nothing differs, so a later
    // "Reset Theme Defaults" is not undone by the old file at the next start.
    has_saved_glass_       = true;
    const ui::Theme* found = tm.find_theme(theme);
    if (!found || found->glass_defaults == g)
    {
        notify_change();
        return false;
    }
    data_.glass       = g;
    data_.glass_theme = theme;
    notify_change();
    return true;
}

PlotDefaults sanitize_plot_defaults(PlotDefaults p)
{
    const PlotDefaults d;
    auto               fix = [](float v, float lo, float hi, float def)
    { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; };
    p.line_width  = fix(p.line_width, 0.5f, 10.0f, d.line_width);
    p.marker_size = fix(p.marker_size, 1.0f, 30.0f, d.marker_size);
    p.text_size   = fix(p.text_size, 8.0f, 32.0f, d.text_size);
    // LegendPosition: TopRight..OutsideRight without None (4): hiding the
    // legend is a per-figure choice.
    if (p.legend_position < 0 || p.legend_position > 6 || p.legend_position == 4)
        p.legend_position = d.legend_position;
    if (p.tick_number_format < 0 || p.tick_number_format > 2)
        p.tick_number_format = d.tick_number_format;
    if (p.time_zone != "local" && !TimeZone::find(p.time_zone))
        p.time_zone = d.time_zone;
    return p;
}

void apply_tick_label_settings(const PlotDefaults& raw)
{
    const PlotDefaults p = sanitize_plot_defaults(raw);
    spectra::set_tick_label_style({static_cast<spectra::TickNumberFormat>(p.tick_number_format),
                                   p.decimal_comma ? ',' : '.'});
    spectra::set_default_time_zone(p.time_zone);
}

void apply_plot_defaults(spectra::Figure& fig, const PlotDefaults& raw)
{
    const PlotDefaults p = sanitize_plot_defaults(raw);
    if (p == PlotDefaults{})
        return;
    // The built-in "default" style with the user's values: axes and series
    // added later start from it (Figure::subplot, AxesBase::apply_style).
    spectra::StyleSheet sheet;
    if (const spectra::StyleSheet* base = spectra::style::find("default"))
        sheet = *base;
    sheet.line_width  = p.line_width;
    sheet.marker_size = p.marker_size;
    sheet.grid        = p.grid;
    if (p.text_size != PlotDefaults{}.text_size)
    {
        sheet.label_size       = p.text_size;
        sheet.tick_size        = p.text_size - 1.0f;
        sheet.title_size       = p.text_size + 4.0f;
        sheet.legend_font_size = p.text_size - 1.0f;
    }
    fig.apply_style(sheet);
    fig.legend().position = static_cast<spectra::LegendPosition>(p.legend_position);
}

namespace
{
// Glass belongs to the theme it was set for: any other theme gets its own defaults.
void apply_glass_of_theme(ui::ThemeManager& tm, const SettingsData& d)
{
    if (d.glass && d.glass_theme == tm.current_theme_name())
        tm.set_glass_settings(*d.glass, true);
    else
        tm.reset_glass_defaults();
}
}   // namespace

void apply_startup_appearance(ui::ThemeManager&   tm,
                              const SettingsData* user,
                              const std::string&  theme,
                              const std::string&  data_palette)
{
    // A freshly constructed ThemeManager has no themes registered yet, so
    // set_theme()/set_data_palette() would silently no-op and the first
    // ThemeManager::instance() call would then fall back to "night".
    tm.ensure_initialized();
    // Before set_theme(), which records the startup theme as the last of its kind.
    if (user)
        tm.set_last_themes(user->last_dark_theme, user->last_light_theme);
    const StartupTheme startup = resolve_startup_theme(user, theme, data_palette);
    tm.set_theme(startup.theme);
    tm.set_data_palette(startup.data_palette);
    if (!user)
        return;
    tm.set_ui_scale(user->ui_scale);
    apply_glass_of_theme(tm, *user);
}

AppearanceState appearance_state(const ui::ThemeManager& tm, const SettingsData& d)
{
    return AppearanceState{tm.current_theme_name(),
                           d.default_theme,
                           tm.current_data_palette_name(),
                           d.default_data_palette};
}

bool select_theme(ui::ThemeManager& tm, SettingsStore& store, const std::string& theme)
{
    tm.set_theme(theme);
    if (tm.current_theme_name() != theme)
        return false;
    apply_glass_of_theme(tm, store.data());
    store.data_mut().default_theme    = theme;
    store.data_mut().last_dark_theme  = tm.last_dark_theme();
    store.data_mut().last_light_theme = tm.last_light_theme();
    store.notify_change();
    return true;
}

bool select_data_palette(ui::ThemeManager& tm, SettingsStore& store, const std::string& palette)
{
    tm.set_data_palette(palette);
    if (tm.current_data_palette_name() != palette)
        return false;
    store.data_mut().default_data_palette = palette;
    store.notify_change();
    return true;
}

void make_active_theme_default(const ui::ThemeManager& tm, SettingsStore& store)
{
    store.data_mut().default_theme = tm.current_theme_name();
    // Start with the glass the user sees now, not glass saved for another theme.
    if (!remember_glass(tm, store))
        store.notify_change();
}

bool remember_glass(const ui::ThemeManager& tm, SettingsStore& store)
{
    SettingsData&                         d       = store.data_mut();
    const ui::Theme*                      current = tm.find_theme(tm.current_theme_name());
    std::optional<ui::ThemeGlassSettings> glass;
    std::string                           glass_theme;
    if (!current || !(current->glass_defaults == tm.glass()))
    {
        glass       = tm.glass();
        glass_theme = tm.current_theme_name();
    }
    else if (d.glass_theme != tm.current_theme_name())
        return false;   // nothing to keep, and what is kept is another theme's
    if (d.glass == glass && d.glass_theme == glass_theme)
        return false;
    d.glass       = glass;
    d.glass_theme = glass_theme;
    store.notify_change();
    return true;
}

void make_active_data_palette_default(const ui::ThemeManager& tm, SettingsStore& store)
{
    store.data_mut().default_data_palette = tm.current_data_palette_name();
    store.notify_change();
}

namespace
{
std::string normalize_recent_file(const std::string& path)
{
    std::error_code ec;
    auto            abs = std::filesystem::absolute(path, ec);
    return ec ? path : abs.lexically_normal().string();
}
}   // namespace

void push_recent_file(std::vector<std::string>& list, const std::string& path, size_t max_entries)
{
    if (path.empty())
        return;
    const std::string norm = normalize_recent_file(path);
    list.erase(std::remove(list.begin(), list.end(), norm), list.end());
    list.insert(list.begin(), norm);
    if (list.size() > std::max<size_t>(1, max_entries))
        list.resize(std::max<size_t>(1, max_entries));
}

void remove_recent_file(std::vector<std::string>& list, const std::string& path)
{
    const std::string norm = normalize_recent_file(path);
    list.erase(std::remove_if(list.begin(),
                              list.end(),
                              [&](const std::string& e) { return e == path || e == norm; }),
               list.end());
}

void SettingsStore::add_recent_file(const std::string& path)
{
    push_recent_file(data_.recent_files, path);
    notify_change();
}

void SettingsStore::forget_recent_file(const std::string& path)
{
    remove_recent_file(data_.recent_files, path);
    notify_change();
}

void SettingsStore::clear_recent_files()
{
    data_.recent_files.clear();
    notify_change();
}

void SettingsStore::notify_change()
{
    // Tick number format / decimal separator apply to every plot at once.
    apply_tick_label_settings(data_.plot);
    if (on_change_)
        on_change_();
}

}   // namespace spectra::ui::settings
