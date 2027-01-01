#include "workspace.hpp"
#include "core/config_paths.hpp"
#include "core/json_read.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <unordered_set>
#include <utility>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <sstream>

#include "ipc/annotation_state.hpp"
#include "ipc/axes_format_state.hpp"
#include "series_color_source.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "workspace_document.hpp"

namespace spectra
{

// ─── Simple JSON writer ──────────────────────────────────────────────────────

// Like escape_json(), but also writes JSON structural characters as \u
// escapes: the readers of 0.9.0 and earlier count the braces inside strings too.
static std::string escape_json_text(const std::string& s);

// The keys of the levels a series may have.
static std::array<std::pair<const char*, std::optional<double>*>, 4> limit_keys(ValueLimits& limits)
{
    return {{{"warning_low", &limits.warning_low},
             {"warning_high", &limits.warning_high},
             {"alarm_low", &limits.alarm_low},
             {"alarm_high", &limits.alarm_high}}};
}

static std::string escape_json(const std::string& s)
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

static std::string escape_json_text(const std::string& s)
{
    std::string out;
    for (char c : escape_json(s))
    {
        switch (c)
        {
            case '{':
                out += "\\u007b";
                break;
            case '}':
                out += "\\u007d";
                break;
            case '[':
                out += "\\u005b";
                break;
            case ']':
                out += "\\u005d";
                break;
            default:
                out += c;
                break;
        }
    }
    return out;
}

// static void write_indent(std::ostringstream& os, int depth) {
//     for (int i = 0; i < depth; ++i) os << "  ";
// }

std::string Workspace::serialize_json(const WorkspaceData& data)
{
    std::ostringstream os;
    os << "{\n";
    os << "  \"version\": " << data.version << ",\n";
    auto write_dirs = [&os](const char* key, const std::vector<std::string>& dirs)
    {
        if (dirs.empty())
            return;
        os << "  \"" << key << "\": [";
        for (size_t i = 0; i < dirs.size(); ++i)
            os << (i ? ", " : "") << '"' << escape_json(dirs[i]) << '"';
        os << "],\n";
    };
    if (data.layout_only)
    {
        os << "  \"layout_only\": true,\n";
        os << "  \"layout_version\": " << WorkspaceData::LAYOUT_VERSION << ",\n";
        write_dirs("data_dirs", data.data_dirs);
        write_dirs("data_dirs_rel", data.data_dirs_rel);
        write_dirs("data_logs", data.data_logs);
    }
    else
    {
        write_dirs("source_files", data.source_files);
    }
    write_dirs("followed_files", data.followed_files);
    os << R"(  "theme_name": ")" << escape_json(data.theme_name) << "\",\n";
    os << "  \"active_figure_index\": " << data.active_figure_index << ",\n";

    // Panels
    os << "  \"panels\": {\n";
    const auto write_panel = [&os](const char* key, std::optional<bool> on)
    {
        if (on)
            os << "    \"" << key << "\": " << (*on ? "true" : "false") << ",\n";
    };
    write_panel("inspector_visible", data.panels.inspector_visible);
    write_panel("nav_rail_expanded", data.panels.nav_rail_expanded);
    os << "    \"inspector_width\": " << data.panels.inspector_width << "\n";
    os << "  },\n";

    // Figures
    os << "  \"figures\": [\n";
    for (size_t fi = 0; fi < data.figures.size(); ++fi)
    {
        const auto& fig = data.figures[fi];
        os << "    {\n";
        os << R"(      "title": ")" << escape_json(fig.title) << "\",\n";
        os << "      \"width\": " << fig.width << ",\n";
        os << "      \"height\": " << fig.height << ",\n";
        os << "      \"grid_rows\": " << fig.grid_rows << ",\n";
        os << "      \"grid_cols\": " << fig.grid_cols << ",\n";
        os << "      \"is_modified\": " << (fig.is_modified ? "true" : "false") << ",\n";
        os << R"(      "custom_tab_title": ")" << escape_json(fig.custom_tab_title) << "\",\n";
        if (fig.legend_position >= 0)
            os << "      \"legend_position\": " << fig.legend_position << ",\n";
        if (!fig.plot_style.empty())
            os << R"(      "plot_style": ")" << escape_json(fig.plot_style) << "\",\n";
        if (!fig.time_zone.empty())
            os << R"(      "time_zone": ")" << escape_json(fig.time_zone) << "\",\n";
        if (fig.has_layout)
        {
            os << "      \"margin_top\": " << fig.margin_top << ",\n";
            os << "      \"margin_bottom\": " << fig.margin_bottom << ",\n";
            os << "      \"margin_left\": " << fig.margin_left << ",\n";
            os << "      \"margin_right\": " << fig.margin_right << ",\n";
            os << "      \"subplot_hgap\": " << fig.subplot_hgap << ",\n";
            os << "      \"subplot_vgap\": " << fig.subplot_vgap << ",\n";
            os << "      \"min_subplot_height\": " << fig.min_subplot_height << ",\n";
            os << "      \"constrained_layout\": " << (fig.constrained_layout ? "true" : "false")
               << ",\n";
            os << "      \"share_x\": " << fig.share_x << ",\n";
            os << "      \"share_y\": " << fig.share_y << ",\n";
            os << R"(      "suptitle": ")" << escape_json(fig.suptitle) << "\",\n";
        }

        // Axes
        os << "      \"axes\": [\n";
        for (size_t ai = 0; ai < fig.axes.size(); ++ai)
        {
            const auto& ax = fig.axes[ai];
            os << "        {\n";
            // All digits: seconds since 1970 need them.
            const auto digits = os.precision(std::numeric_limits<double>::max_digits10);
            os << "          \"x_min\": " << ax.x_min << ",\n";
            os << "          \"x_max\": " << ax.x_max << ",\n";
            os << "          \"y_min\": " << ax.y_min << ",\n";
            os << "          \"y_max\": " << ax.y_max << ",\n";
            os.precision(digits);
            os << "          \"auto_fit\": " << (ax.auto_fit ? "true" : "false") << ",\n";
            os << "          \"grid_visible\": " << (ax.grid_visible ? "true" : "false") << ",\n";
            os << R"(          "x_label": ")" << escape_json(ax.x_label) << "\",\n";
            os << R"(          "y_label": ")" << escape_json(ax.y_label) << "\",\n";
            os << R"(          "title": ")" << escape_json(ax.title) << "\",\n";
            os << "          \"is_3d\": " << (ax.is_3d ? "true" : "false") << ",\n";
            os << "          \"x_scale\": " << ax.x_scale << ",\n";
            os << "          \"y_scale\": " << ax.y_scale << ",\n";
            os << "          \"x_datetime\": " << (ax.x_datetime ? "true" : "false") << ",\n";
            os << "          \"y_datetime\": " << (ax.y_datetime ? "true" : "false") << ",\n";
            if (ax.keep_y)
                os << "          \"keep_y_fitted\": true,\n";
            os << "          \"minor_grid\": " << (ax.minor_grid ? "true" : "false") << ",\n";
            os << "          \"minor_ticks\": " << (ax.minor_ticks ? "true" : "false") << ",\n";
            os << "          \"despine\": " << (ax.despine ? "true" : "false") << ",\n";
            os << "          \"axes_shown\": " << (ax.axes_shown ? "true" : "false") << ",\n";
            os << "          \"ticks_in\": " << (ax.ticks_in ? "true" : "false") << ",\n";
            os << "          \"bar_mode\": " << ax.bar_mode << "\n";
            os << "        }";
            if (ai + 1 < fig.axes.size())
                os << ",";
            os << "\n";
        }
        os << "      ],\n";

        // 3D axes state
        os << "      \"axes_3d\": [\n";
        for (size_t a3i = 0; a3i < fig.axes_3d.size(); ++a3i)
        {
            const auto& a3 = fig.axes_3d[a3i];
            os << "        {\n";
            os << "          \"axes_index\": " << a3.axes_index << ",\n";
            os << "          \"z_min\": " << a3.z_min << ",\n";
            os << "          \"z_max\": " << a3.z_max << ",\n";
            os << R"(          "z_label": ")" << escape_json(a3.z_label) << "\",\n";
            os << R"(          "camera_state": ")" << escape_json(a3.camera_state) << "\",\n";
            os << "          \"grid_planes\": " << a3.grid_planes << ",\n";
            os << "          \"show_bounding_box\": " << (a3.show_bounding_box ? "true" : "false")
               << ",\n";
            os << "          \"lighting_enabled\": " << (a3.lighting_enabled ? "true" : "false")
               << ",\n";
            os << "          \"equal_aspect\": " << (a3.equal_aspect ? "true" : "false") << ",\n";
            os << "          \"light_dir_x\": " << a3.light_dir_x << ",\n";
            os << "          \"light_dir_y\": " << a3.light_dir_y << ",\n";
            os << "          \"light_dir_z\": " << a3.light_dir_z << ",\n";
            os << "          \"light_mode\": " << a3.light_mode << ",\n";
            os << "          \"fog\": " << a3.fog << "\n";
            os << "        }";
            if (a3i + 1 < fig.axes_3d.size())
                os << ",";
            os << "\n";
        }
        os << "      ],\n";

        // Series
        os << "      \"series\": [\n";
        for (size_t si = 0; si < fig.series.size(); ++si)
        {
            const auto& s = fig.series[si];
            os << "        {\n";
            os << R"(          "name": ")" << escape_json(s.name) << "\",\n";
            os << R"(          "type": ")" << escape_json(s.type) << "\",\n";
            os << "          \"color_r\": " << s.color_r << ",\n";
            os << "          \"color_g\": " << s.color_g << ",\n";
            os << "          \"color_b\": " << s.color_b << ",\n";
            os << "          \"color_a\": " << s.color_a << ",\n";
            if (!s.color_source.empty())
            {
                os << R"(          "color_source": ")" << escape_json(s.color_source) << "\",\n";
                os << "          \"color_index\": " << s.color_index << ",\n";
                os << R"(          "color_letter": ")" << escape_json(s.color_letter) << "\",\n";
            }
            os << "          \"line_width\": " << s.line_width << ",\n";
            os << "          \"marker_size\": " << s.marker_size << ",\n";
            os << "          \"visible\": " << (s.visible ? "true" : "false") << ",\n";
            os << "          \"point_count\": " << s.point_count << ",\n";
            os << "          \"opacity\": " << s.opacity << ",\n";
            os << "          \"line_style\": " << s.line_style << ",\n";
            if (s.draw_style != 0 || s.dense_mode != 0)
            {
                os << "          \"draw_style\": " << s.draw_style << ",\n";
                os << "          \"dense_mode\": " << s.dense_mode << ",\n";
            }
            os << "          \"marker_style\": " << s.marker_style << ",\n";
            os << "          \"colormap_type\": " << s.colormap_type << ",\n";
            os << "          \"ambient\": " << s.ambient << ",\n";
            os << "          \"specular\": " << s.specular << ",\n";
            os << "          \"shininess\": " << s.shininess << ",\n";
            if (s.axes_index >= 0)
                os << "          \"axes_index\": " << s.axes_index << ",\n";
            if (!s.binding.empty())
                os << R"(          "binding": ")" << escape_json_text(s.binding) << "\",\n";
            ValueLimits limits = s.limits;
            for (const auto& [key, level] : limit_keys(limits))
                if (*level)
                    os << std::format("          \"{}\": {},\n", key, **level);
            if (s.time_shift != 0.0)
                os << std::format("          \"time_shift\": {},\n", s.time_shift);
            if (!s.categories.empty())
            {
                os << "          \"categories\": [";
                for (size_t ci = 0; ci < s.categories.size(); ++ci)
                    os << (ci > 0 ? ", " : "") << '"' << escape_json_text(s.categories[ci]) << '"';
                os << "],\n";
            }
            os << "          \"dash_pattern\": [";
            for (size_t di = 0; di < s.dash_pattern.size(); ++di)
            {
                if (di > 0)
                    os << ", ";
                os << s.dash_pattern[di];
            }
            os << "]\n";
            os << "        }";
            if (si + 1 < fig.series.size())
                os << ",";
            os << "\n";
        }
        os << "      ],\n";

        // 2D text annotations (written last: the reader looks keys up by
        // first occurrence, so they must not precede the figure's own keys)
        os << "      \"text_annotations\": [\n";
        for (size_t ti = 0; ti < fig.text_annotations.size(); ++ti)
        {
            const auto& t = fig.text_annotations[ti];
            os << "        {\n";
            os << "          \"axes_index\": " << t.axes_index << ",\n";
            os << std::format("          \"x\": {},\n", t.x);
            os << std::format("          \"y\": {},\n", t.y);
            os << R"(          "text": ")" << escape_json_text(t.text) << "\",\n";
            os << "          \"has_color\": " << (t.has_color ? "true" : "false") << ",\n";
            os << "          \"color_r\": " << t.color_r << ",\n";
            os << "          \"color_g\": " << t.color_g << ",\n";
            os << "          \"color_b\": " << t.color_b << ",\n";
            os << "          \"color_a\": " << t.color_a << ",\n";
            os << "          \"font_size\": " << t.font_size << ",\n";
            os << "          \"halign\": " << t.halign << ",\n";
            os << "          \"valign\": " << t.valign << ",\n";
            os << "          \"has_arrow\": " << (t.has_arrow ? "true" : "false") << ",\n";
            os << std::format("          \"arrow_x\": {},\n", t.arrow_x);
            os << std::format("          \"arrow_y\": {},\n", t.arrow_y);
            if (!t.style.empty())
            {
                os << "          \"style\": [";
                for (size_t k = 0; k < t.style.size(); ++k)
                    os << (k > 0 ? ", " : "") << t.style[k];
                os << "],\n";
            }
            os << "          \"visible\": " << (t.visible ? "true" : "false") << "\n";
            os << "        }";
            if (ti + 1 < fig.text_annotations.size())
                os << ",";
            os << "\n";
        }
        os << "      ],\n";

        // Marked ranges (last for the same reason)
        os << "      \"marked_ranges\": [\n";
        for (size_t ri = 0; ri < fig.marked_ranges.size(); ++ri)
        {
            const MarkedRange& r = fig.marked_ranges[ri].range;
            os << "        {\n";
            os << "          \"axes_index\": " << fig.marked_ranges[ri].axes_index << ",\n";
            os << "          \"id\": " << r.id << ",\n";
            os << std::format("          \"start\": {},\n", r.start);
            os << std::format("          \"end\": {},\n", r.end);
            if (r.color)
                os << std::format("          \"color\": [{}, {}, {}, {}],\n",
                                  r.color->r,
                                  r.color->g,
                                  r.color->b,
                                  r.color->a);
            os << R"(          "name": ")" << escape_json_text(r.name) << "\",\n";
            os << R"(          "note": ")" << escape_json_text(r.note) << "\"\n";
            os << (ri + 1 < fig.marked_ranges.size() ? "        },\n" : "        }\n");
        }
        os << "      ]\n";

        os << "    }";
        if (fi + 1 < data.figures.size())
            os << ",";
        os << "\n";
    }
    os << "  ],\n";

    // Interaction state
    os << "  \"interaction\": {\n";
    os << "    \"crosshair_enabled\": " << (data.interaction.crosshair_enabled ? "true" : "false")
       << ",\n";
    os << "    \"tooltip_enabled\": " << (data.interaction.tooltip_enabled ? "true" : "false")
       << ",\n";
    os << "    \"spikes3d_enabled\": " << (data.interaction.spikes3d_enabled ? "true" : "false")
       << ",\n";
    os << "    \"markers\": [\n";
    for (size_t mi = 0; mi < data.interaction.markers.size(); ++mi)
    {
        const auto& m = data.interaction.markers[mi];
        os << "      {\n";
        // Shortest round-trip form: the default 6 digits would turn an
        // epoch timestamp or 1e7 + 0.123 into "1.7e+09" / "1e+07".
        os << "        \"data_x\": " << std::format("{}", m.data_x) << ",\n";
        os << "        \"data_y\": " << std::format("{}", m.data_y) << ",\n";
        os << R"(        "series_label": ")" << escape_json(m.series_label) << "\",\n";
        os << "        \"point_index\": " << m.point_index << ",\n";
        os << "        \"axes_index\": " << m.axes_index << "\n";
        os << "      }";
        if (mi + 1 < data.interaction.markers.size())
            os << ",";
        os << "\n";
    }
    os << "    ],\n";

    // Annotations
    os << "    \"annotations\": [\n";
    for (size_t ai = 0; ai < data.interaction.annotations.size(); ++ai)
    {
        const auto& a = data.interaction.annotations[ai];
        os << "      {\n";
        os << "        \"data_x\": " << a.data_x << ",\n";
        os << "        \"data_y\": " << a.data_y << ",\n";
        os << R"(        "text": ")" << escape_json(a.text) << "\",\n";
        os << "        \"color_r\": " << a.color.r << ",\n";
        os << "        \"color_g\": " << a.color.g << ",\n";
        os << "        \"color_b\": " << a.color.b << ",\n";
        os << "        \"color_a\": " << a.color.a << ",\n";
        os << "        \"offset_x\": " << a.offset_x << ",\n";
        os << "        \"offset_y\": " << a.offset_y << ",\n";
        os << "        \"axes_index\": " << a.axes_index << "\n";
        os << "      }";
        if (ai + 1 < data.interaction.annotations.size())
            os << ",";
        os << "\n";
    }
    os << "    ]\n";
    os << "  },\n";

    // Undo metadata
    os << "  \"undo_count\": " << data.undo_count << ",\n";
    os << "  \"redo_count\": " << data.redo_count << ",\n";

    // v3: Axis link state
    os << R"(  "axis_link_state": ")" << escape_json(data.axis_link_state) << "\",\n";

    // v3: Data transform pipelines
    os << "  \"transforms\": [\n";
    for (size_t ti = 0; ti < data.transforms.size(); ++ti)
    {
        const auto& t = data.transforms[ti];
        os << "    {\n";
        os << "      \"figure_index\": " << t.figure_index << ",\n";
        os << "      \"axes_index\": " << t.axes_index << ",\n";
        os << "      \"steps\": [\n";
        for (size_t si = 0; si < t.steps.size(); ++si)
        {
            const auto& s = t.steps[si];
            os << "        {\"type\": " << s.type << ", \"param\": " << std::format("{}", s.param)
               << ", \"enabled\": " << (s.enabled ? "true" : "false") << "}";
            if (si + 1 < t.steps.size())
                os << ",";
            os << "\n";
        }
        os << "      ]\n";
        os << "    }";
        if (ti + 1 < data.transforms.size())
            os << ",";
        os << "\n";
    }
    os << "  ],\n";

    // v3: Shortcut overrides
    os << "  \"shortcut_overrides\": [\n";
    for (size_t si = 0; si < data.shortcut_overrides.size(); ++si)
    {
        const auto& o = data.shortcut_overrides[si];
        os << R"(    {"command": ")" << escape_json(o.command_id) << R"(", "shortcut": ")"
           << escape_json(o.shortcut_str) << R"(", "removed": )" << (o.removed ? "true" : "false")
           << "}";
        if (si + 1 < data.shortcut_overrides.size())
            os << ",";
        os << "\n";
    }
    os << "  ],\n";

    // v3: Timeline state
    os << "  \"timeline\": {\n";
    os << "    \"playhead\": " << data.timeline.playhead << ",\n";
    os << "    \"duration\": " << data.timeline.duration << ",\n";
    os << "    \"fps\": " << data.timeline.fps << ",\n";
    os << "    \"loop_mode\": " << data.timeline.loop_mode << ",\n";
    os << "    \"loop_start\": " << data.timeline.loop_start << ",\n";
    os << "    \"loop_end\": " << data.timeline.loop_end << ",\n";
    os << "    \"playing\": " << (data.timeline.playing ? "true" : "false") << "\n";
    os << "  },\n";

    // v3: Plugin state
    os << R"(  "plugin_state": ")" << escape_json(data.plugin_state) << "\",\n";

    // v3: Data palette name
    os << R"(  "data_palette_name": ")" << escape_json(data.data_palette_name) << "\",\n";

    // v4: Mode transition state
    os << R"(  "mode_transition_state": ")" << escape_json(data.mode_transition_state) << "\",\n";

    // Dock / split-pane arrangement, with figure positions as ids (optional
    // key; brace-escaped so the minimal reader's object scanning never sees
    // its JSON structure).  Layouts and workspaces both store it, so Save,
    // autosave and crash recovery bring the panes back.
    if (!data.dock_state.empty())
        os << R"(  "dock_state": ")" << escape_json_text(data.dock_state) << "\",\n";

    // Add-on settings (optional key, brace-escaped like dock_state).
    if (!data.addon_settings.empty())
    {
        os << "  \"addon_settings\": [\n";
        size_t n = 0;
        for (const auto& [addon, text] : data.addon_settings)
            os << R"(    {"addon": ")" << escape_json_text(addon) << R"(", "text": ")"
               << escape_json_text(text) << "\"}"
               << (++n < data.addon_settings.size() ? ",\n" : "\n");
        os << "  ],\n";
    }

    // Last export directory
    os << R"(  "last_export_dir": ")" << escape_json(data.last_export_dir) << "\"\n";
    os << "}\n";

    return os.str();
}

// ─── JSON reader ─────────────────────────────────────────────────────────────

// The numbers of a list, up to the first item that is none.
static std::vector<float> read_floats(const JsonValue& json, std::string_view key)
{
    std::vector<float> out;
    for (const JsonValue& item : json.find(key).items())
    {
        const std::optional<double> v = item.number();
        if (!v)
            break;
        out.push_back(static_cast<float>(*v));
    }
    return out;
}

bool Workspace::deserialize_json(const std::string& text, WorkspaceData& data)
{
    // A file that was cut off is refused.
    bool            complete = false;
    const JsonValue json     = read_json(text, {.keep_unknown_escapes = true}, &complete);
    if (!json || !complete)
        return false;
    data.version = static_cast<uint32_t>(json.number("version", 1));
    if (data.version > WorkspaceData::FORMAT_VERSION)
        return false;
    // Layout extension (optional keys, written right after "version").
    data.layout_only = json.flag("layout_only", false);
    data.layout_version =
        data.layout_only ? static_cast<uint32_t>(json.number("layout_version", 1)) : 0;
    if (data.layout_only)
    {
        data.data_dirs     = json.texts("data_dirs");
        data.data_dirs_rel = json.texts("data_dirs_rel");
        data.data_logs     = json.texts("data_logs");
    }
    else
    {
        data.source_files = json.texts("source_files");
    }
    data.followed_files = json.texts("followed_files");

    data.theme_name = json.text("theme_name");
    if (data.theme_name.empty())
        data.theme_name = "night";
    data.active_figure_index = static_cast<size_t>(json.number("active_figure_index", 0));

    // Panels
    data.panels.inspector_visible = json.find("inspector_visible").boolean();
    data.panels.nav_rail_expanded = json.find("nav_rail_expanded").boolean();
    data.panels.inspector_width   = static_cast<float>(json.number("inspector_width", 320.0));

    // Figures
    auto fig_objects = json.objects("figures");
    for (const auto& fig_json : fig_objects)
    {
        WorkspaceData::FigureState fig;
        fig.title     = fig_json.text("title");
        fig.width     = static_cast<uint32_t>(fig_json.number("width", 1280));
        fig.height    = static_cast<uint32_t>(fig_json.number("height", 720));
        fig.grid_rows = static_cast<int>(fig_json.number("grid_rows", 1));
        fig.grid_cols = static_cast<int>(fig_json.number("grid_cols", 1));

        // v2 fields (graceful defaults for v1 files)
        if (data.version >= 2)
        {
            fig.is_modified      = fig_json.flag("is_modified", false);
            fig.custom_tab_title = fig_json.text("custom_tab_title");
        }

        // Optional key (any version); -1 = absent
        fig.legend_position = static_cast<int>(fig_json.number("legend_position", -1));
        fig.plot_style      = fig_json.text("plot_style");
        fig.time_zone       = fig_json.text("time_zone");

        // Optional figure layout keys (any version)
        if (fig_json.number("subplot_hgap", -1.0) >= 0.0)
        {
            auto num = [&](const char* key, float def)
            { return static_cast<float>(fig_json.number(key, def)); };
            fig.has_layout         = true;
            fig.margin_top         = num("margin_top", fig.margin_top);
            fig.margin_bottom      = num("margin_bottom", fig.margin_bottom);
            fig.margin_left        = num("margin_left", fig.margin_left);
            fig.margin_right       = num("margin_right", fig.margin_right);
            fig.subplot_hgap       = num("subplot_hgap", fig.subplot_hgap);
            fig.subplot_vgap       = num("subplot_vgap", fig.subplot_vgap);
            fig.min_subplot_height = num("min_subplot_height", fig.min_subplot_height);
            fig.constrained_layout = fig_json.flag("constrained_layout", true);
            fig.share_x            = static_cast<int>(fig_json.number("share_x", 0));
            fig.share_y            = static_cast<int>(fig_json.number("share_y", 0));
            fig.suptitle           = fig_json.text("suptitle");
        }

        // Axes
        auto ax_objects = fig_json.objects("axes");
        for (const auto& ax_json : ax_objects)
        {
            WorkspaceData::AxisState ax;
            ax.x_min        = ax_json.number("x_min", 0);
            ax.x_max        = ax_json.number("x_max", 1);
            ax.y_min        = ax_json.number("y_min", 0);
            ax.y_max        = ax_json.number("y_max", 1);
            ax.auto_fit     = ax_json.flag("auto_fit", true);
            ax.grid_visible = ax_json.flag("grid_visible", true);
            ax.x_label      = ax_json.text("x_label");
            ax.y_label      = ax_json.text("y_label");
            ax.title        = ax_json.text("title");
            // v4 field
            if (data.version >= 4)
            {
                ax.is_3d = ax_json.flag("is_3d", false);
            }
            // Optional keys (any version)
            ax.x_scale     = static_cast<int>(ax_json.number("x_scale", 0));
            ax.y_scale     = static_cast<int>(ax_json.number("y_scale", 0));
            ax.x_datetime  = ax_json.flag("x_datetime", false);
            ax.y_datetime  = ax_json.flag("y_datetime", false);
            ax.keep_y      = ax_json.flag("keep_y_fitted", false);
            ax.minor_grid  = ax_json.flag("minor_grid", true);
            ax.minor_ticks = ax_json.flag("minor_ticks", false);
            ax.despine     = ax_json.flag("despine", false);
            ax.axes_shown  = ax_json.flag("axes_shown", true);
            ax.ticks_in    = ax_json.flag("ticks_in", false);
            ax.bar_mode    = static_cast<int>(ax_json.number("bar_mode", 0));
            fig.axes.push_back(std::move(ax));
        }

        // Series
        auto ser_objects = fig_json.objects("series");
        for (const auto& ser_json : ser_objects)
        {
            WorkspaceData::SeriesState s;
            s.name         = ser_json.text("name");
            s.type         = ser_json.text("type");
            s.color_r      = static_cast<float>(ser_json.number("color_r", 1));
            s.color_g      = static_cast<float>(ser_json.number("color_g", 1));
            s.color_b      = static_cast<float>(ser_json.number("color_b", 1));
            s.color_a      = static_cast<float>(ser_json.number("color_a", 1));
            s.color_source = ser_json.text("color_source");
            s.color_index  = static_cast<int>(ser_json.number("color_index", -1));
            s.color_letter = ser_json.text("color_letter");
            s.line_width   = static_cast<float>(ser_json.number("line_width", 2));
            s.marker_size  = static_cast<float>(ser_json.number("marker_size", 6));
            s.visible      = ser_json.flag("visible", true);
            s.point_count  = static_cast<size_t>(ser_json.number("point_count", 0));
            s.categories   = ser_json.texts("categories");
            s.axes_index   = static_cast<int>(ser_json.number("axes_index", -1));
            s.binding      = ser_json.text("binding");
            s.draw_style   = static_cast<int>(ser_json.number("draw_style", 0));
            s.dense_mode   = static_cast<int>(ser_json.number("dense_mode", 0));
            for (const auto& [key, level] : limit_keys(s.limits))
                if (const double v = ser_json.number(key, NAN); std::isfinite(v))
                    *level = v;
            s.time_shift = ser_json.number("time_shift", 0.0);
            // v2 field
            s.opacity = static_cast<float>(ser_json.number("opacity", 1.0));
            // v3 fields
            if (data.version >= 3)
            {
                s.line_style   = static_cast<int>(ser_json.number("line_style", 1));
                s.marker_style = static_cast<int>(ser_json.number("marker_style", 0));
                s.dash_pattern = read_floats(ser_json, "dash_pattern");
            }
            // v4: 3D series fields
            if (data.version >= 4)
            {
                s.colormap_type = static_cast<int>(ser_json.number("colormap_type", 0));
                s.ambient       = static_cast<float>(ser_json.number("ambient", 0));
                s.specular      = static_cast<float>(ser_json.number("specular", 0));
                s.shininess     = static_cast<float>(ser_json.number("shininess", 0));
            }
            fig.series.push_back(std::move(s));
        }

        // v4: 3D axes state
        if (data.version >= 4)
        {
            auto a3_objects = fig_json.objects("axes_3d");
            for (const auto& a3_json : a3_objects)
            {
                WorkspaceData::Axes3DState a3;
                a3.axes_index        = static_cast<size_t>(a3_json.number("axes_index", 0));
                a3.z_min             = static_cast<float>(a3_json.number("z_min", 0));
                a3.z_max             = static_cast<float>(a3_json.number("z_max", 1));
                a3.z_label           = a3_json.text("z_label");
                a3.camera_state      = a3_json.text("camera_state");
                a3.grid_planes       = static_cast<int>(a3_json.number("grid_planes", 1));
                a3.show_bounding_box = a3_json.flag("show_bounding_box", true);
                a3.lighting_enabled  = a3_json.flag("lighting_enabled", true);
                a3.equal_aspect      = a3_json.flag("equal_aspect", false);
                a3.light_dir_x       = static_cast<float>(a3_json.number("light_dir_x", 1));
                a3.light_dir_y       = static_cast<float>(a3_json.number("light_dir_y", 1));
                a3.light_dir_z       = static_cast<float>(a3_json.number("light_dir_z", 1));
                a3.light_mode        = static_cast<int>(a3_json.number("light_mode", 0));
                a3.fog               = static_cast<float>(a3_json.number("fog", 0));
                fig.axes_3d.push_back(std::move(a3));
            }
        }

        // 2D text annotations (optional key, any version)
        fig.has_text_annotations = static_cast<bool>(fig_json.find("text_annotations"));
        for (const auto& t_json : fig_json.objects("text_annotations"))
        {
            WorkspaceData::TextAnnotationState t;
            t.axes_index = static_cast<size_t>(t_json.number("axes_index", 0));
            t.x          = t_json.number("x", 0);
            t.y          = t_json.number("y", 0);
            t.text       = t_json.text("text");
            t.has_color  = t_json.flag("has_color", false);
            t.color_r    = static_cast<float>(t_json.number("color_r", 0));
            t.color_g    = static_cast<float>(t_json.number("color_g", 0));
            t.color_b    = static_cast<float>(t_json.number("color_b", 0));
            t.color_a    = static_cast<float>(t_json.number("color_a", 1));
            t.font_size  = static_cast<float>(t_json.number("font_size", 0));
            t.halign     = static_cast<int>(t_json.number("halign", 0));
            t.valign     = static_cast<int>(t_json.number("valign", 2));
            t.has_arrow  = t_json.flag("has_arrow", false);
            t.arrow_x    = t_json.number("arrow_x", 0);
            t.arrow_y    = t_json.number("arrow_y", 0);
            t.visible    = t_json.flag("visible", true);
            t.style      = read_floats(t_json, "style");
            fig.text_annotations.push_back(std::move(t));
        }

        // Marked ranges (optional key)
        fig.has_marked_ranges = static_cast<bool>(fig_json.find("marked_ranges"));
        for (const auto& r_json : fig_json.objects("marked_ranges"))
        {
            WorkspaceData::MarkedRangeState r;
            r.axes_index  = static_cast<size_t>(r_json.number("axes_index", 0));
            r.range.id    = static_cast<uint32_t>(r_json.number("id", 0));
            r.range.start = r_json.number("start", 0);
            r.range.end   = r_json.number("end", 0);
            r.range.name  = r_json.text("name");
            r.range.note  = r_json.text("note");
            if (const auto c = read_floats(r_json, "color"); c.size() == 4)
                r.range.color = Color{static_cast<float>(c[0]),
                                      static_cast<float>(c[1]),
                                      static_cast<float>(c[2]),
                                      static_cast<float>(c[3])};
            fig.marked_ranges.push_back(std::move(r));
        }

        data.figures.push_back(std::move(fig));
    }

    // v2: Interaction state
    if (data.version >= 2)
    {
        data.interaction.crosshair_enabled = json.flag("crosshair_enabled", false);
        data.interaction.tooltip_enabled   = json.flag("tooltip_enabled", true);
        data.interaction.spikes3d_enabled  = json.flag("spikes3d_enabled", true);

        const JsonValue interaction = json.find("interaction");
        for (const auto& m_json : interaction.objects("markers"))
        {
            OverlaySnapshot::MarkerEntry m;
            m.data_x       = m_json.number("data_x", 0);
            m.data_y       = m_json.number("data_y", 0);
            m.series_label = m_json.text("series_label");
            m.point_index  = static_cast<size_t>(m_json.number("point_index", 0));
            m.axes_index   = static_cast<size_t>(m_json.number("axes_index", 0));
            data.interaction.markers.push_back(std::move(m));
        }

        for (const auto& a_json : interaction.objects("annotations"))
        {
            OverlaySnapshot::AnnotationEntry a;
            a.data_x     = static_cast<float>(a_json.number("data_x", 0));
            a.data_y     = static_cast<float>(a_json.number("data_y", 0));
            a.text       = a_json.text("text");
            a.color.r    = static_cast<float>(a_json.number("color_r", 1));
            a.color.g    = static_cast<float>(a_json.number("color_g", 1));
            a.color.b    = static_cast<float>(a_json.number("color_b", 1));
            a.color.a    = static_cast<float>(a_json.number("color_a", 1));
            a.offset_x   = static_cast<float>(a_json.number("offset_x", 0));
            a.offset_y   = static_cast<float>(a_json.number("offset_y", -40));
            a.axes_index = static_cast<size_t>(a_json.number("axes_index", 0));
            data.interaction.annotations.push_back(std::move(a));
        }

        data.undo_count = static_cast<size_t>(json.number("undo_count", 0));
        data.redo_count = static_cast<size_t>(json.number("redo_count", 0));
    }

    // v3 fields
    if (data.version >= 3)
    {
        data.axis_link_state   = json.text("axis_link_state");
        data.data_palette_name = json.text("data_palette_name");
        data.plugin_state      = json.text("plugin_state");

        // Parse transforms array
        auto transform_objects = json.objects("transforms");
        for (const auto& t_json : transform_objects)
        {
            WorkspaceData::TransformState ts;
            ts.figure_index   = static_cast<size_t>(t_json.number("figure_index", 0));
            ts.axes_index     = static_cast<size_t>(t_json.number("axes_index", 0));
            auto step_objects = t_json.objects("steps");
            for (const auto& s_json : step_objects)
            {
                WorkspaceData::TransformState::Step step;
                step.type    = static_cast<int>(s_json.number("type", 0));
                step.param   = s_json.number("param", 0);
                step.enabled = s_json.flag("enabled", true);
                ts.steps.push_back(step);
            }
            data.transforms.push_back(std::move(ts));
        }

        // Parse shortcut overrides
        auto override_objects = json.objects("shortcut_overrides");
        for (const auto& o_json : override_objects)
        {
            WorkspaceData::ShortcutOverride so;
            so.command_id   = o_json.text("command");
            so.shortcut_str = o_json.text("shortcut");
            so.removed      = o_json.flag("removed", false);
            if (!so.command_id.empty())
            {
                data.shortcut_overrides.push_back(std::move(so));
            }
        }

        if (const JsonValue timeline = json.find("timeline"); timeline.is_object())
        {
            auto& tl      = data.timeline;
            tl.playhead   = static_cast<float>(timeline.number("playhead", 0));
            tl.duration   = static_cast<float>(timeline.number("duration", 10));
            tl.fps        = static_cast<float>(timeline.number("fps", 30));
            tl.loop_mode  = static_cast<int>(timeline.number("loop_mode", 0));
            tl.loop_start = static_cast<float>(timeline.number("loop_start", 0));
            tl.loop_end   = static_cast<float>(timeline.number("loop_end", 0));
            tl.playing    = timeline.flag("playing", false);
        }
    }

    // v4 fields
    if (data.version >= 4)
    {
        data.mode_transition_state = json.text("mode_transition_state");
    }

    // Dock arrangement (absent in files written before workspaces stored it)
    data.dock_state = json.text("dock_state");

    data.addon_settings.clear();
    for (const auto& entry : json.objects("addon_settings"))
    {
        if (std::string addon = entry.text("addon"); !addon.empty())
            data.addon_settings[std::move(addon)] = entry.text("text");
    }

    // Last export directory (versionless — graceful default for old files)
    data.last_export_dir = json.text("last_export_dir");

    return true;
}

// ─── Save / Load ─────────────────────────────────────────────────────────────

bool Workspace::save(const std::string& path, const WorkspaceData& data)
{
    return WorkspaceDocument::write_file(path, serialize_json(data));
}

bool Workspace::load(const std::string& path, WorkspaceData& data)
{
    std::ifstream file(path);
    if (!file.is_open())
        return false;

    std::ostringstream ss;
    ss << file.rdbuf();
    std::string json = ss.str();

    if (json.empty())
        return false;
    return deserialize_json(json, data);
}

// ─── Capture / Apply ─────────────────────────────────────────────────────────

WorkspaceData Workspace::capture(const std::vector<Figure*>& figures,
                                 size_t                      active_index,
                                 const std::string&          theme_name,
                                 std::optional<bool>         inspector_visible,
                                 float                       inspector_width,
                                 std::optional<bool>         nav_rail_expanded)
{
    WorkspaceData data;
    data.theme_name               = theme_name;
    data.active_figure_index      = active_index;
    data.panels.inspector_visible = inspector_visible;
    data.panels.inspector_width   = inspector_width;
    data.panels.nav_rail_expanded = nav_rail_expanded;

    for (const auto* fig : figures)
    {
        if (!fig)
            continue;

        WorkspaceData::FigureState fs;
        fs.has_text_annotations = true;   // captured from live axes (possibly none)
        fs.has_marked_ranges    = true;
        fs.title                = "";   // Figure has no title accessor yet
        fs.width                = fig->width();
        fs.height               = fig->height();
        fs.grid_rows            = fig->grid_rows();
        fs.grid_cols            = fig->grid_cols();
        fs.legend_position      = static_cast<int>(fig->legend().position);
        fs.plot_style           = fig->style_name();
        fs.time_zone            = fig->time_zone();
        {
            const auto& st        = fig->style();
            fs.has_layout         = true;
            fs.margin_top         = st.margin_top;
            fs.margin_bottom      = st.margin_bottom;
            fs.margin_left        = st.margin_left;
            fs.margin_right       = st.margin_right;
            fs.subplot_hgap       = st.subplot_hgap;
            fs.subplot_vgap       = st.subplot_vgap;
            fs.min_subplot_height = st.min_subplot_height;
            fs.constrained_layout = st.constrained_layout;
            fs.share_x            = static_cast<int>(fig->share_x());
            fs.share_y            = static_cast<int>(fig->share_y());
            fs.suptitle           = fig->suptitle();
        }

        const std::vector<AxesBase*> cells = axes_by_cell(*fig);

        // Helper lambda to capture a single AxesBase
        auto capture_axes_base = [&](const AxesBase* ax_base, size_t axes_idx)
        {
            if (!ax_base)
                return;
            WorkspaceData::AxisState as;
            as.minor_grid  = ax_base->minor_grid_enabled();
            as.minor_ticks = ax_base->minor_ticks_enabled();
            as.despine     = ax_base->despined();
            as.axes_shown  = ax_base->axes_visible();
            as.ticks_in    = ax_base->tick_direction() == TickDirection::In;

            if (auto* ax3d = dynamic_cast<const Axes3D*>(ax_base))
            {
                as.is_3d        = true;
                auto xlim       = ax3d->x_limits();
                auto ylim       = ax3d->y_limits();
                auto zlim       = ax3d->z_limits();
                as.x_min        = xlim.min;
                as.x_max        = xlim.max;
                as.y_min        = ylim.min;
                as.y_max        = ylim.max;
                as.auto_fit     = false;
                as.grid_visible = ax3d->grid_enabled();
                as.x_label      = ax3d->get_xlabel();
                as.y_label      = ax3d->get_ylabel();
                as.title        = ax3d->get_title();

                WorkspaceData::Axes3DState a3;
                a3.axes_index        = axes_idx;
                a3.z_min             = zlim.min;
                a3.z_max             = zlim.max;
                a3.z_label           = ax3d->get_zlabel();
                a3.camera_state      = ax3d->camera().serialize();
                a3.grid_planes       = static_cast<int>(ax3d->grid_planes());
                a3.show_bounding_box = ax3d->show_bounding_box();
                a3.lighting_enabled  = ax3d->lighting_enabled();
                a3.equal_aspect      = ax3d->equal_aspect();
                auto ld              = ax3d->light_dir();
                a3.light_dir_x       = ld.x;
                a3.light_dir_y       = ld.y;
                a3.light_dir_z       = ld.z;
                a3.light_mode        = static_cast<int>(ax3d->light_mode());
                a3.fog               = ax3d->fog();
                fs.axes_3d.push_back(std::move(a3));
            }
            else if (auto* ax2d = dynamic_cast<const Axes*>(ax_base))
            {
                as.is_3d        = false;
                auto xlim       = ax2d->x_limits();
                auto ylim       = ax2d->y_limits();
                as.x_min        = xlim.min;
                as.x_max        = xlim.max;
                as.y_min        = ylim.min;
                as.y_max        = ylim.max;
                as.auto_fit     = !view_differs_from_fit(*ax2d);
                as.grid_visible = ax2d->grid_enabled();
                as.x_label      = ax2d->get_xlabel();
                as.y_label      = ax2d->get_ylabel();
                as.title        = ax2d->get_title();
                as.x_scale      = static_cast<int>(ax2d->xscale());
                as.y_scale      = static_cast<int>(ax2d->yscale());
                as.x_datetime   = ax2d->xaxis_datetime();
                as.y_datetime   = ax2d->yaxis_datetime();
                as.keep_y       = ax2d->keep_y_fitted();
                as.bar_mode     = static_cast<int>(ax2d->bar_mode());

                for (const MarkedRange& r : ax2d->marked_ranges())
                    fs.marked_ranges.push_back({axes_idx, r});
                for (const auto& ann : ax2d->annotations())
                {
                    if (!ann)
                        continue;
                    WorkspaceData::TextAnnotationState t;
                    t.axes_index = axes_idx;
                    t.x          = ann->x();
                    t.y          = ann->y();
                    t.text       = ann->text();
                    if (ann->color())
                    {
                        t.has_color = true;
                        t.color_r   = ann->color()->r;
                        t.color_g   = ann->color()->g;
                        t.color_b   = ann->color()->b;
                        t.color_a   = ann->color()->a;
                    }
                    t.font_size   = ann->font_size();
                    t.halign      = static_cast<int>(ann->halign());
                    t.valign      = static_cast<int>(ann->valign());
                    t.has_arrow   = ann->has_arrow();
                    t.arrow_x     = ann->arrow_x();
                    t.arrow_y     = ann->arrow_y();
                    t.visible     = ann->visible();
                    const auto st = ipc::annotation_to_state(*ann);
                    if (ipc::has_annotation_style(st))
                        t.style = ipc::pack_annotation_style(st);
                    fs.text_annotations.push_back(std::move(t));
                }
            }

            fs.axes.push_back(std::move(as));
        };

        for (size_t ai = 0; ai < cells.size(); ++ai)
            capture_axes_base(cells[ai], ai);

        // Capture series: iterate the same axes list used above
        auto capture_series_from = [&](const AxesBase* ax_base, size_t axes_idx)
        {
            if (!ax_base)
                return;
            for (const auto& s : ax_base->series())
            {
                if (!s)
                    continue;
                WorkspaceData::SeriesState ss;
                ss.name    = s->label();
                ss.visible = s->visible();
                ss.color_r = s->color().r;
                ss.color_g = s->color().g;
                ss.color_b = s->color().b;
                ss.color_a = s->color().a;
                switch (const SeriesColorSource src = color_source_of(*s); src.kind)
                {
                    case SeriesColorSource::Kind::Palette:
                        ss.color_source = "auto";
                        ss.color_index  = src.value;
                        break;
                    case SeriesColorSource::Kind::Letter:
                        ss.color_source = "letter";
                        ss.color_letter = std::string(1, static_cast<char>(src.value));
                        break;
                    case SeriesColorSource::Kind::Explicit:
                        ss.color_source = "rgb";
                        break;
                }
                ss.opacity      = s->opacity();
                ss.axes_index   = static_cast<int>(axes_idx);
                ss.binding      = s->data_binding();
                ss.reference    = s->is_reference_line();
                ss.limits       = s->value_limits();
                ss.time_shift   = s->time_shift();
                ss.line_style   = static_cast<int>(s->line_style());
                ss.marker_style = static_cast<int>(s->marker_style());

                if (auto* ls = dynamic_cast<LineSeries*>(s.get()))
                {
                    ss.type        = "line";
                    ss.draw_style  = static_cast<int>(ls->draw_style());
                    ss.dense_mode  = static_cast<int>(ls->dense_mode());
                    ss.line_width  = ls->width();
                    ss.marker_size = ls->marker_size();
                    ss.point_count = ls->point_count();
                }
                else if (auto* sc = dynamic_cast<ScatterSeries*>(s.get()))
                {
                    ss.type        = "scatter";
                    ss.marker_size = sc->size();
                    ss.point_count = sc->point_count();
                }
                else if (auto* states = dynamic_cast<StateSeries*>(s.get()))
                {
                    ss.type        = "states";
                    ss.point_count = states->point_count();
                }
                else if (auto* ls3 = dynamic_cast<LineSeries3D*>(s.get()))
                {
                    ss.type        = "line3d";
                    ss.line_width  = ls3->width();
                    ss.point_count = ls3->point_count();
                }
                else if (auto* sc3 = dynamic_cast<ScatterSeries3D*>(s.get()))
                {
                    ss.type        = "scatter3d";
                    ss.marker_size = sc3->size();
                    ss.point_count = sc3->point_count();
                }
                else if (auto* sf = dynamic_cast<SurfaceSeries*>(s.get()))
                {
                    ss.type          = "surface";
                    ss.point_count   = sf->z_values().size();
                    ss.colormap_type = static_cast<int>(sf->colormap_type());
                    ss.ambient       = sf->ambient();
                    ss.specular      = sf->specular();
                    ss.shininess     = sf->shininess();
                }
                else if (auto* bar = dynamic_cast<BarSeries*>(s.get()))
                {
                    ss.type        = "bar";
                    ss.point_count = bar->bar_positions().size();
                    ss.categories  = bar->categories();
                }
                else if (auto* ms = dynamic_cast<MeshSeries*>(s.get()))
                {
                    ss.type        = "mesh";
                    ss.point_count = ms->vertex_count();
                    ss.ambient     = ms->ambient();
                    ss.specular    = ms->specular();
                    ss.shininess   = ms->shininess();
                }

                fs.series.push_back(std::move(ss));
            }
        };

        for (size_t ai = 0; ai < cells.size(); ++ai)
            capture_series_from(cells[ai], ai);

        data.figures.push_back(std::move(fs));
    }

    return data;
}

std::unique_ptr<Figure> Workspace::build_figure(const WorkspaceData::FigureState& state)
{
    FigureConfig cfg;
    cfg.width  = state.width > 0 ? state.width : 1280;
    cfg.height = state.height > 0 ? state.height : 720;
    auto fig   = std::make_unique<Figure>(cfg);

    const size_t n_axes = std::max<size_t>(state.axes.size(), 1);
    int          rows   = std::max(state.grid_rows, 1);
    int          cols   = std::max(state.grid_cols, 1);
    // A grid too small for the saved axes (hand-edited or older files) grows
    // by rows so every axes gets a slot.
    while (static_cast<size_t>(rows) * static_cast<size_t>(cols) < n_axes)
        ++rows;

    for (size_t ai = 0; ai < n_axes; ++ai)
    {
        const int  index = static_cast<int>(ai) + 1;
        const bool is_3d = ai < state.axes.size() && state.axes[ai].is_3d;
        if (is_3d)
            fig->subplot3d(rows, cols, index);
        else
            fig->subplot(rows, cols, index);
    }
    return fig;
}

std::string Workspace::find_source_file(const std::string& saved, const std::string& workspace_path)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::exists(saved, ec))
        return saved;
    const fs::path folder = fs::absolute(workspace_path, ec).parent_path();
    // /old/project/data/a.csv: project/data/a.csv, data/a.csv, a.csv.
    const fs::path relative = fs::path(saved).relative_path();
    for (auto from = relative.begin(); from != relative.end(); ++from)
    {
        fs::path candidate = folder;
        for (auto part = from; part != relative.end(); ++part)
            candidate /= *part;
        if (fs::is_regular_file(candidate, ec))
            return candidate.string();
    }
    return saved;
}

void Workspace::set_layout_data_dirs(WorkspaceData&                  data,
                                     const std::vector<std::string>& abs_dirs,
                                     const std::string&              layout_path)
{
    namespace fs = std::filesystem;
    data.data_dirs.clear();
    data.data_dirs_rel.clear();
    std::error_code ec;
    const fs::path  base = fs::absolute(fs::path(layout_path), ec).parent_path().lexically_normal();
    for (const std::string& dir : abs_dirs)
    {
        if (dir.empty())
            continue;
        // The layout is shared: an absolute folder, which often holds the user's
        // name, is written only when there is no relative one (another drive).
        const fs::path abs  = fs::absolute(fs::path(dir), ec).lexically_normal();
        const fs::path rel  = abs.lexically_relative(base);
        auto&          dirs = rel.empty() ? data.data_dirs : data.data_dirs_rel;
        std::string    text = rel.empty() ? abs.string() : rel.generic_string();
        if (std::find(dirs.begin(), dirs.end(), text) == dirs.end())
            dirs.push_back(std::move(text));
    }
}

void Workspace::set_layout_logs(WorkspaceData&                  data,
                                const std::vector<std::string>& logs,
                                const std::string&              layout_path)
{
    namespace fs = std::filesystem;
    data.data_logs.clear();
    std::error_code ec;
    const fs::path  base = fs::absolute(fs::path(layout_path), ec).parent_path().lexically_normal();
    for (const std::string& log : logs)
    {
        const fs::path abs  = fs::absolute(fs::path(log), ec).lexically_normal();
        const fs::path rel  = abs.lexically_relative(base);
        std::string    text = (rel.empty() ? abs : rel).generic_string();
        if (std::find(data.data_logs.begin(), data.data_logs.end(), text) == data.data_logs.end())
            data.data_logs.push_back(std::move(text));
    }
}

std::vector<std::string> Workspace::layout_logs(const WorkspaceData& data,
                                                const std::string&   layout_path)
{
    namespace fs = std::filesystem;
    std::error_code          ec;
    const fs::path           base = fs::absolute(fs::path(layout_path), ec).parent_path();
    std::vector<std::string> out;
    for (const std::string& log : data.data_logs)
        out.push_back((base / log).lexically_normal().string());
    return out;
}

std::vector<std::string> Workspace::layout_search_dirs(const WorkspaceData&            data,
                                                       const std::string&              layout_path,
                                                       const std::vector<std::string>& extra_dirs)
{
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    auto                     add = [&out](const fs::path& p)
    {
        const std::string s = p.lexically_normal().string();
        if (!s.empty() && s != "." && std::find(out.begin(), out.end(), s) == out.end())
            out.push_back(s);
    };
    std::error_code ec;
    const fs::path  base = fs::absolute(fs::path(layout_path), ec).parent_path();
    add(base);
    for (const std::string& rel : data.data_dirs_rel)
        if (!rel.empty() && fs::path(rel).is_relative())
            add(base / rel);
    for (const std::string& abs : data.data_dirs)
        if (fs::path(abs).is_absolute())
            add(abs);
    for (const std::string& dir : extra_dirs)
        if (!dir.empty())
            add(dir);
    return out;
}

void Workspace::make_layout(WorkspaceData& data)
{
    data.layout_only    = true;
    data.layout_version = WorkspaceData::LAYOUT_VERSION;
    for (auto& fig : data.figures)
    {
        fig.is_modified = false;
        std::erase_if(fig.series, [](const auto& s) { return s.reference && s.binding.empty(); });
        for (auto& s : fig.series)
            s.point_count = 0;   // no data in a layout
    }
    // Data tips point at samples of this session's data.
    data.interaction.markers.clear();
    data.undo_count = 0;
    data.redo_count = 0;
    // Per-user preferences, not part of the dashboard.
    data.shortcut_overrides.clear();
    data.plugin_state.clear();
    data.last_export_dir.clear();
}

std::unique_ptr<Figure> Workspace::build_layout_figure(const WorkspaceData::FigureState& state)
{
    auto fig = build_figure(state);

    for (size_t ai = 0; ai < state.axes.size(); ++ai)
    {
        const auto& as = state.axes[ai];
        if (as.is_3d)
        {
            // apply() sets the label of z.
            if (ai < fig->all_axes().size())
                if (auto* solid = dynamic_cast<Axes3D*>(fig->all_axes()[ai].get()))
                {
                    solid->xlabel(as.x_label);
                    solid->ylabel(as.y_label);
                    solid->title(as.title);
                }
        }
        else if (Axes* ax = fig->get_axes(ai))
        {
            ax->xlabel(as.x_label);
            ax->ylabel(as.y_label);
            ax->title(as.title);
        }
    }

    for (const auto& ss : state.series)
    {
        // Files without axes indices put everything on the first axes.
        const size_t ai = ss.axes_index >= 0 ? static_cast<size_t>(ss.axes_index) : 0;
        if (ai < state.axes.size() && state.axes[ai].is_3d)
            continue;
        Axes* ax = fig->get_axes(ai);
        if (!ax)
            continue;

        Series* s = nullptr;
        if (ss.type == "line")
        {
            auto& line = ax->line();
            line.width(ss.line_width);
            line.marker_size(ss.marker_size);
            s = &line;
        }
        else if (ss.type == "scatter")
        {
            auto& sc = ax->scatter();
            sc.size(ss.marker_size);
            s = &sc;
        }
        else if (ss.type == "states")
        {
            s = &ax->states();
        }
        else
        {
            continue;
        }

        s->label(ss.name);
        s->visible(ss.visible);
        s->opacity(ss.opacity);
        if (ss.line_style >= 0 && ss.line_style <= static_cast<int>(LineStyle::DashDotDot))
            s->line_style(static_cast<LineStyle>(ss.line_style));
        if (ss.marker_style >= 0 && ss.marker_style < MARKER_STYLE_COUNT)
            s->marker_style(static_cast<MarkerStyle>(ss.marker_style));
        if (auto* ls = dynamic_cast<LineSeries*>(s))
        {
            ls->draw_style(ipc::draw_style_from_wire(ss.draw_style));
            ls->dense_mode(ipc::dense_mode_from_wire(ss.dense_mode));
        }
        const Color rgb{ss.color_r, ss.color_g, ss.color_b, ss.color_a};
        if (ss.color_source.empty())
        {
            s->color(rgb);
        }
        else
        {
            SeriesColorSource src;
            if (ss.color_source == "auto")
                src = {SeriesColorSource::Kind::Palette, ss.color_index};
            else if (ss.color_source == "letter" && ss.color_letter.size() == 1)
                src = {SeriesColorSource::Kind::Letter, static_cast<int32_t>(ss.color_letter[0])};
            apply_color_source(*s, src, rgb);
        }
        s->set_data_binding(ss.binding);
        s->value_limits(ss.limits);
        s->time_shift(ss.time_shift);
    }
    return fig;
}

bool Workspace::apply(const WorkspaceData& data, std::vector<Figure*>& figures)
{
    // Apply axis limits and grid state from workspace data to matching figures
    for (size_t fi = 0; fi < data.figures.size() && fi < figures.size(); ++fi)
    {
        const auto& fs  = data.figures[fi];
        auto*       fig = figures[fi];
        if (!fig)
            continue;

        // Files without the key keep the figure's legend position.
        if (fs.legend_position >= 0
            && fs.legend_position <= static_cast<int>(LegendPosition::OutsideRight))
            fig->legend().position = static_cast<LegendPosition>(fs.legend_position);

        // Plot style first; the per-axes state below then applies on top.
        if (!fs.plot_style.empty() && fs.plot_style != fig->style_name())
            fig->apply_style(fs.plot_style);
        fig->time_zone(fs.time_zone);
        // Files without layout keys keep the figure's layout.
        if (fs.has_layout)
        {
            auto  len = [](float v, float def) { return std::isfinite(v) && v >= 0.0f ? v : def; };
            auto& st  = fig->style();
            const FigureStyle def;
            st.margin_top         = len(fs.margin_top, def.margin_top);
            st.margin_bottom      = len(fs.margin_bottom, def.margin_bottom);
            st.margin_left        = len(fs.margin_left, def.margin_left);
            st.margin_right       = len(fs.margin_right, def.margin_right);
            st.subplot_hgap       = len(fs.subplot_hgap, def.subplot_hgap);
            st.subplot_vgap       = len(fs.subplot_vgap, def.subplot_vgap);
            st.min_subplot_height = len(fs.min_subplot_height, def.min_subplot_height);
            st.constrained_layout = fs.constrained_layout;
            fig->suptitle(fs.suptitle);
        }

        // Detach the figure's current share groups first: with them active,
        // restoring one axes' limits would overwrite its peers.  The target
        // modes (the file's, else the figure's own) are linked again below.
        auto share = [](int v)
        {
            return v >= 0 && v <= static_cast<int>(ShareAxes::Col) ? static_cast<ShareAxes>(v)
                                                                   : ShareAxes::None;
        };
        const ShareAxes target_share_x = fs.has_layout ? share(fs.share_x) : fig->share_x();
        const ShareAxes target_share_y = fs.has_layout ? share(fs.share_y) : fig->share_y();
        fig->share_x(ShareAxes::None);
        fig->share_y(ShareAxes::None);

        const std::vector<AxesBase*> cells = axes_by_cell(*fig);

        auto apply_to_axes_base = [&](AxesBase* ax_base, size_t ai)
        {
            if (!ax_base || ai >= fs.axes.size())
                return;
            const auto& as = fs.axes[ai];
            ax_base->minor_grid(as.minor_grid);
            ax_base->minor_ticks(as.minor_ticks);
            ax_base->despine(as.despine);
            ax_base->show_axes(as.axes_shown);
            ax_base->tick_direction(as.ticks_in ? TickDirection::In : TickDirection::Out);

            if (as.is_3d)
            {
                auto* ax3d = dynamic_cast<Axes3D*>(ax_base);
                if (!ax3d)
                    return;
                ax3d->xlim(as.x_min, as.x_max);
                ax3d->ylim(as.y_min, as.y_max);
                ax3d->set_grid_enabled(as.grid_visible);

                for (const auto& a3 : fs.axes_3d)
                {
                    if (a3.axes_index == ai)
                    {
                        ax3d->zlim(a3.z_min, a3.z_max);
                        ax3d->zlabel(a3.z_label);
                        if (!a3.camera_state.empty())
                            ax3d->camera().deserialize(a3.camera_state);
                        ax3d->set_grid_planes(a3.grid_planes);
                        ax3d->show_bounding_box(a3.show_bounding_box);
                        ax3d->set_lighting_enabled(a3.lighting_enabled);
                        ax3d->equal_aspect(a3.equal_aspect);
                        ax3d->set_light_dir(a3.light_dir_x, a3.light_dir_y, a3.light_dir_z);
                        ax3d->light_mode(a3.light_mode == 1 ? LightMode::Headlight
                                                            : LightMode::Fixed);
                        ax3d->fog(std::isfinite(a3.fog) ? a3.fog : 0.0f);
                        break;
                    }
                }
            }
            else
            {
                auto* ax2d = dynamic_cast<Axes*>(ax_base);
                if (!ax2d)
                    return;
                ax2d->xlim(as.x_min, as.x_max);
                ax2d->ylim(as.y_min, as.y_max);
                if (as.keep_y)   // and runs the way those limits do
                    ax2d->keep_y_fitted(true);
                ax2d->set_grid_enabled(as.grid_visible);
                auto to_scale = [](int v)
                { return v >= 0 && v <= 3 ? static_cast<ScaleType>(v) : ScaleType::Linear; };
                ax2d->xscale(to_scale(as.x_scale));
                ax2d->yscale(to_scale(as.y_scale));
                ax2d->xaxis_datetime(as.x_datetime);
                ax2d->yaxis_datetime(as.y_datetime);
                ax2d->bar_mode(as.bar_mode >= 0 && as.bar_mode <= static_cast<int>(BarMode::Overlay)
                                   ? static_cast<BarMode>(as.bar_mode)
                                   : BarMode::Grouped);

                if (fs.has_marked_ranges)
                {
                    std::vector<MarkedRange> ranges;
                    for (const auto& r : fs.marked_ranges)
                        if (r.axes_index == ai)
                            ranges.push_back(r.range);
                    ax2d->marked_ranges(std::move(ranges));
                }

                // Files without the key (older formats) keep the current ones.
                if (fs.has_text_annotations)
                {
                    ax2d->clear_annotations();
                    for (const auto& t : fs.text_annotations)
                    {
                        if (t.axes_index != ai)
                            continue;
                        auto& ann = ax2d->text(t.x, t.y, t.text);
                        ann.font_size(t.font_size)
                            .halign(static_cast<TextAnnotation::HAlign>(
                                t.halign >= 0 && t.halign <= 2 ? t.halign : 0))
                            .valign(static_cast<TextAnnotation::VAlign>(
                                t.valign >= 0 && t.valign <= 2 ? t.valign : 2))
                            .visible(t.visible);
                        if (t.has_color)
                            ann.color(Color(t.color_r, t.color_g, t.color_b, t.color_a));
                        if (t.has_arrow)
                            ann.arrow_to(t.arrow_x, t.arrow_y);
                        if (t.style.size() >= ipc::ANNOTATION_STYLE_FLOATS)
                        {
                            auto st = ipc::annotation_to_state(ann);
                            ipc::unpack_annotation_style(t.style, st);
                            ipc::apply_annotation_state(ann, st);
                        }
                    }
                }
            }
        };

        for (size_t ai = 0; ai < cells.size(); ++ai)
            apply_to_axes_base(cells[ai], ai);

        // Shared axes, once the axes and their limits are in place.
        fig->share_x(target_share_x);
        fig->share_y(target_share_y);

        // Layout series were created and styled by build_layout_figure().
        if (data.layout_only)
            continue;

        // Apply series visibility
        size_t si               = 0;
        auto   apply_series_vis = [&](AxesBase* ax_base)
        {
            if (!ax_base)
                return;
            for (auto& s : ax_base->series_mut())
            {
                if (!s || si >= fs.series.size())
                    return;
                const auto& ss = fs.series[si];
                s->visible(ss.visible);
                if (auto* bar = dynamic_cast<BarSeries*>(s.get()); bar && !ss.categories.empty())
                    bar->categories(ss.categories);
                // Restore the colour with its source (palette / letter colours
                // keep following the theme).  Older files have no source.
                if (!ss.color_source.empty())
                {
                    SeriesColorSource src;
                    if (ss.color_source == "auto")
                        src = {SeriesColorSource::Kind::Palette, ss.color_index};
                    else if (ss.color_source == "letter" && ss.color_letter.size() == 1)
                        src = {SeriesColorSource::Kind::Letter,
                               static_cast<int32_t>(ss.color_letter[0])};
                    apply_color_source(*s,
                                       src,
                                       Color{ss.color_r, ss.color_g, ss.color_b, ss.color_a});
                }
                ++si;
            }
        };

        for (AxesBase* ax : cells)
            apply_series_vis(ax);
    }
    return true;
}

// ─── Paths ───────────────────────────────────────────────────────────────────

std::string Workspace::default_path()
{
    const std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        return "workspace.spectra";

    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return (dir / "workspace.spectra").string();
}

std::string Workspace::autosave_path()
{
    try
    {
        auto tmp = std::filesystem::temp_directory_path() / "spectra_autosave.spectra";
        return tmp.string();
    }
    catch (...)
    {
        return "spectra_autosave.spectra";
    }
}

// ─── Autosave ─────────────────────────────────────────────────────────────────

bool Workspace::maybe_autosave(const WorkspaceData& data, float interval_seconds)
{
    static auto last_autosave = std::chrono::steady_clock::now();
    auto        now           = std::chrono::steady_clock::now();
    float       elapsed       = std::chrono::duration<float>(now - last_autosave).count();
    if (elapsed < interval_seconds)
        return false;

    last_autosave = now;
    return save(autosave_path(), data);
}

bool Workspace::has_autosave()
{
    try
    {
        return std::filesystem::exists(autosave_path());
    }
    catch (...)
    {
        return false;
    }
}

void Workspace::clear_autosave()
{
    try
    {
        std::filesystem::remove(autosave_path());
    }
    catch (...)
    {
        // Ignore errors
    }
}

WorkspaceValidationResult validate_workspace_data(WorkspaceData& data)
{
    WorkspaceValidationResult result;

    // Version check
    if (data.version == 0 || data.version > WorkspaceData::FORMAT_VERSION)
    {
        result.errors.push_back("Unknown or future workspace version: "
                                + std::to_string(data.version));
        result.valid = false;
        return result;
    }

    // Validate each figure
    for (auto& fig : data.figures)
    {
        // Clamp dimensions to sensible range
        if (fig.width < 100 || fig.width > 16384)
        {
            result.warnings.push_back("Figure width " + std::to_string(fig.width)
                                      + " out of range, clamping to 1280");
            fig.width       = 1280;
            result.repaired = true;
        }
        if (fig.height < 100 || fig.height > 16384)
        {
            result.warnings.push_back("Figure height " + std::to_string(fig.height)
                                      + " out of range, clamping to 720");
            fig.height      = 720;
            result.repaired = true;
        }

        // Validate axes
        for (auto& ax : fig.axes)
        {
            // x range sanity
            if (ax.x_min >= ax.x_max && !ax.auto_fit)
            {
                result.warnings.push_back("Axis has invalid x range [" + std::to_string(ax.x_min)
                                          + ", " + std::to_string(ax.x_max)
                                          + "], resetting to auto-fit");
                ax.auto_fit     = true;
                result.repaired = true;
            }
            // y range sanity
            if (ax.y_min >= ax.y_max && !ax.auto_fit)
            {
                result.warnings.push_back("Axis has invalid y range [" + std::to_string(ax.y_min)
                                          + ", " + std::to_string(ax.y_max)
                                          + "], resetting to auto-fit");
                ax.auto_fit     = true;
                result.repaired = true;
            }
        }

        // Validate series types
        static const std::unordered_set<std::string> kValidTypes = {"line",
                                                                    "scatter",
                                                                    "states",
                                                                    "line3d",
                                                                    "scatter3d",
                                                                    "surface",
                                                                    "mesh",
                                                                    "boxplot",
                                                                    "violin",
                                                                    "histogram",
                                                                    "bar",
                                                                    "band",
                                                                    "stem"};
        for (auto& ser : fig.series)
        {
            bool valid_type = ser.type.empty() || kValidTypes.contains(ser.type);
            if (!valid_type)
            {
                result.warnings.push_back("Unknown series type '" + ser.type
                                          + "', treating as 'line'");
                ser.type        = "line";
                result.repaired = true;
            }

            // Color channels must be [0, 1]
            auto  clamp01 = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
            float cr      = clamp01(ser.color_r);
            float cg      = clamp01(ser.color_g);
            float cb      = clamp01(ser.color_b);
            float ca      = clamp01(ser.color_a);
            if (cr != ser.color_r || cg != ser.color_g || cb != ser.color_b || ca != ser.color_a)
            {
                result.warnings.push_back("Series '" + ser.name
                                          + "' has color channel out of [0,1], clamping");
                ser.color_r     = cr;
                ser.color_g     = cg;
                ser.color_b     = cb;
                ser.color_a     = ca;
                result.repaired = true;
            }
        }
    }

    return result;
}

}   // namespace spectra
