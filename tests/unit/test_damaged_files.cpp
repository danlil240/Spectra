// Files that an older Spectra wrote, that were edited by hand, or that were cut
// off: what can still be read is read, and nothing throws or hangs.

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

#include "math/expression_engine.hpp"
#include "ui/camera/camera.hpp"
#include "ui/commands/shortcut_config.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/docking/split_view.hpp"
#include "ui/settings/settings_store.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/plugin_manifest.hpp"
#include "ui/workspace/workspace.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

using namespace spectra;
using spectra::ui::settings::SettingsStore;

namespace
{

std::string replaced(std::string text, const std::string& from, const std::string& to)
{
    const size_t at = text.find(from);
    EXPECT_NE(at, std::string::npos) << from << " in " << text;
    return at == std::string::npos ? text : text.replace(at, from.size(), to);
}

// A file with @p text for the time of the test.
class TempFile
{
   public:
    TempFile(const std::string& name, const std::string& text)
        : path_(std::filesystem::temp_directory_path() / ("spectra_damaged_" + name))
    {
        std::ofstream(path_, std::ios::binary) << text;
    }
    ~TempFile()
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }
    TempFile(const TempFile&)            = delete;
    TempFile& operator=(const TempFile&) = delete;

    std::string path() const { return path_.string(); }

   private:
    std::filesystem::path path_;
};

}   // namespace

// ─── Shortcuts ───────────────────────────────────────────────────────────────

namespace
{
const std::string SHORTCUTS = R"({
  "version": 1,
  "bindings": [
    {
      "command": "view.reset",
      "shortcut": "Ctrl+R",
      "removed": false
    },
    {
      "command": "edit.undo",
      "shortcut": "",
      "removed": true
    }
  ]
}
)";

std::string shortcuts_of(const std::string& json)
{
    ShortcutConfig config;
    if (!config.deserialize(json))
        return "refused";
    std::string out;
    for (const auto& o : config.overrides())
        out += o.command_id + "=" + o.shortcut_str + (o.removed ? "-" : "") + ";";
    return out;
}
}   // namespace

TEST(DamagedShortcuts, WhatCanBeReadIsRead)
{
    EXPECT_EQ(shortcuts_of(SHORTCUTS), "view.reset=Ctrl+R;edit.undo=-;");
    // Without a version, and with what only a newer one knows.
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "  \"version\": 1,\n", "")),
              "view.reset=Ctrl+R;edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "\"removed\": false", "\"when\": {\"a\": [1]}")),
              "view.reset=Ctrl+R;edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "\"version\": 1", "\"version\": 2")), "refused");
    // Edited by hand: a comma too many, one too few, a comment.
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "\"removed\": false", "\"removed\": false,")),
              "view.reset=Ctrl+R;edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "Ctrl+R\",", "Ctrl+R\"")),
              "view.reset=Ctrl+R;edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "    },", "    }, // mine")),
              "view.reset=Ctrl+R;edit.undo=-;");
    // A quote too few costs one shortcut and not the rest of the file.
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "\"view.reset\"", "\"view.reset")),
              "view.reset=Ctrl+R;edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "\"view.reset\"", "view.reset\"")), "edit.undo=-;");
    // Cut off in the second one: the first one stays.
    EXPECT_EQ(shortcuts_of(SHORTCUTS.substr(0, SHORTCUTS.find("edit.undo") + 20)),
              "view.reset=Ctrl+R;");
    EXPECT_EQ(shortcuts_of("no json at all"), "");
}

// The brackets in a shortcut are no brackets of the file.
TEST(DamagedShortcuts, BracketsInATextAreText)
{
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "Ctrl+R", "Ctrl+{")),
              "view.reset=Ctrl+{;edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "Ctrl+R", "Ctrl+}")),
              "view.reset=Ctrl+};edit.undo=-;");
    EXPECT_EQ(shortcuts_of(replaced(SHORTCUTS, "view.reset", "a]{b")), "a]{b=Ctrl+R;edit.undo=-;");
}

// ─── Settings ────────────────────────────────────────────────────────────────

namespace
{
const std::string SETTINGS = R"({
  "version": 1,
  "ui": {
    "default_theme": "dark",
    "nav_rail_visible": false,
    "ui_scale": 1.25
  },
  "plot_defaults": {
    "plot_line_width": 3.5,
    "plot_grid": false
  },
  "last_export_dir": "C:\\data\\out",
  "recent_files": ["C:\\a.csv", "/b \"two\".csv"]
}
)";

void expect_settings(const std::string& json, const char* what)
{
    SCOPED_TRACE(what);
    const TempFile file("settings.json", json);
    SettingsStore  s;
    ASSERT_TRUE(s.load(file.path()));
    EXPECT_EQ(s.data().default_theme, "dark");
    EXPECT_FALSE(s.data().nav_rail_visible);
    EXPECT_FLOAT_EQ(s.data().ui_scale, 1.25f);
    EXPECT_FLOAT_EQ(s.data().plot.line_width, 3.5f);
    EXPECT_FALSE(s.data().plot.grid);
    EXPECT_EQ(s.data().last_export_dir, "C:\\data\\out");
    EXPECT_EQ(s.data().recent_files, (std::vector<std::string>{"C:\\a.csv", "/b \"two\".csv"}));
}
}   // namespace

TEST(DamagedSettings, WhatCanBeReadIsRead)
{
    expect_settings(SETTINGS, "as written");
    expect_settings("\xEF\xBB\xBF" + SETTINGS, "saved by Notepad");
    expect_settings(replaced(SETTINGS, "1.25\n", "1.25,\n"), "a comma too many");
    expect_settings(replaced(SETTINGS, "\"dark\",", "\"dark\""), "a comma too few");
    expect_settings(replaced(SETTINGS, "3.5", "+3.50"), "a number with a plus");
    expect_settings(replaced(SETTINGS, "  \"ui\"", "  // my settings\n  \"ui\""), "a comment");
    expect_settings(replaced(SETTINGS, "\"version\": 1", "\"version\": nan"), "not a number");
    expect_settings(SETTINGS.substr(0, SETTINGS.rfind(']')), "cut off after the last text");
    expect_settings(SETTINGS + "}}", "brackets too many");
}

TEST(DamagedSettings, ACutOffFileKeepsItsBeginning)
{
    const TempFile file("settings_cut.json", SETTINGS.substr(0, SETTINGS.find("\"ui_scale\"")));
    SettingsStore  s;
    ASSERT_TRUE(s.load(file.path()));
    EXPECT_EQ(s.data().default_theme, "dark");
    EXPECT_FALSE(s.data().nav_rail_visible);
    EXPECT_FLOAT_EQ(s.data().ui_scale, 1.0f);
    EXPECT_TRUE(s.data().recent_files.empty());
    for (size_t size = 0; size < SETTINGS.size(); ++size)
    {
        const TempFile part("settings_part.json", SETTINGS.substr(0, size));
        SettingsStore  other;
        EXPECT_TRUE(other.load(part.path())) << size;
    }
}

TEST(DamagedSettings, TextsThatJsonDoesNotAllow)
{
    // A name that is not UTF-8, a line break in a text, a backslash that was not
    // doubled.
    const TempFile file("settings_texts.json",
                        "{\"last_export_dir\": \"/data/Temp\xE9rature\",\n"
                        "\"default_theme\": \"two\nlines\",\n"
                        "\"default_data_palette\": \"a\\cb\",\n"
                        "\"recent_files\": [\"\xB0.csv\", \"\xC3\xA9.csv\"]}");
    SettingsStore  s;
    ASSERT_TRUE(s.load(file.path()));
    EXPECT_EQ(s.data().last_export_dir, "/data/Temp\xE9rature");
    EXPECT_EQ(s.data().default_theme, "two\nlines");
    EXPECT_EQ(s.data().default_data_palette, "acb");
    EXPECT_EQ(s.data().recent_files, (std::vector<std::string>{"\xB0.csv", "\xC3\xA9.csv"}));
}

TEST(DamagedSettings, ValuesOfAnotherTypeAreTheDefaults)
{
    const TempFile      file("settings_types.json",
                        R"({"default_theme": 5, "nav_rail_visible": "no", "ui_scale": "big",
                            "plot_line_width": 1e999, "recent_files": "a.csv",
                            "plugin_scan_dirs": ["/one", 2, "/three"], "window_width": []})");
    SettingsStore       s;
    const SettingsStore fresh;
    ASSERT_TRUE(s.load(file.path()));
    EXPECT_EQ(s.data().default_theme, fresh.data().default_theme);
    EXPECT_EQ(s.data().nav_rail_visible, fresh.data().nav_rail_visible);
    EXPECT_FLOAT_EQ(s.data().ui_scale, fresh.data().ui_scale);
    EXPECT_FLOAT_EQ(s.data().plot.line_width, fresh.data().plot.line_width);
    EXPECT_TRUE(s.data().recent_files.empty());
    EXPECT_EQ(s.data().plugin_scan_dirs, std::vector<std::string>{"/one"});
    EXPECT_EQ(s.data().window.at.rect.w, 0);
}

// Of two settings with the same name the first one counts.
TEST(DamagedSettings, TheFirstOfTwoCounts)
{
    const TempFile file("settings_twice.json",
                        R"({"default_theme": "dark", "default_theme": "light"})");
    SettingsStore  s;
    ASSERT_TRUE(s.load(file.path()));
    EXPECT_EQ(s.data().default_theme, "dark");
}

// ─── Themes ──────────────────────────────────────────────────────────────────

namespace
{
const std::string THEME = R"({
  "name": "mine",
  "display_name": "My \"own\" theme",
  "colors": {
    "bg_primary": [0.1, 0.2, 0.3, 1.0],
    "accent": "#ff8000",
    "glow_intensity": 0.5
  },
  "opacity_panel": 0.75,
  "use_blur": true,
  "data_palette": {
    "name": "two",
    "colors": [[1, 0, 0], "#00f"]
  }
}
)";

// The theme as text, or why it was refused.
std::string theme_of(const std::string& json)
{
    const TempFile   file("theme.json", json);
    ui::ThemeManager tm;
    std::string      error;
    std::string      warning;
    const auto       id = tm.load_theme_file(file.path(), &error, false, &warning);
    if (id.empty())
        return "refused: " + error;
    tm.set_theme(id);
    const ui::Theme& t   = tm.current();
    std::string      out = id + "|" + t.display_name + "|"
                      + std::to_string(std::lround(t.colors.bg_primary.b * 10)) + "|"
                      + std::to_string(std::lround(t.colors.accent.r * 255)) + "|"
                      + std::to_string(std::lround(t.colors.glow_intensity * 10)) + "|"
                      + std::to_string(std::lround(t.opacity_panel * 100)) + "|"
                      + t.data_palette.name + "|" + std::to_string(t.data_palette.colors.size());
    return warning.empty() ? out : out + "|" + warning;
}
const std::string THEME_READ = "mine|My \"own\" theme|3|255|5|75|two|2";
}   // namespace

TEST(DamagedThemes, WhatCanBeReadIsRead)
{
    EXPECT_EQ(theme_of(THEME), THEME_READ);
    EXPECT_EQ(theme_of(replaced(THEME, "0.5\n", "0.5,\n")), THEME_READ) << "a comma too many";
    EXPECT_EQ(theme_of(replaced(THEME, "0.2", ".2")), THEME_READ) << "a number without its zero";
    EXPECT_EQ(theme_of(replaced(THEME, "  \"opacity", "  // glass\n  \"opacity")), THEME_READ);
    EXPECT_EQ(theme_of(THEME.substr(0, THEME.rfind('}'))), THEME_READ) << "the last } is missing";
    EXPECT_EQ(theme_of(replaced(THEME, "0.75", "nan")),
              replaced(THEME_READ,
                       "|75|",
                       "|" + std::to_string(std::lround(ui::Theme{}.opacity_panel * 100)) + "|"));
}

TEST(DamagedThemes, ColorsThatAreNoneAreNamed)
{
    EXPECT_EQ(theme_of(replaced(THEME, "\"accent\"", "\"acent\"")).substr(0, 22),
              THEME_READ.substr(0, 22));
    EXPECT_TRUE(
        theme_of(replaced(THEME, "\"accent\"", "\"acent\"")).ends_with("|\"acent\" is unknown"));
    EXPECT_TRUE(
        theme_of(replaced(THEME, "#ff8000", "orange")).ends_with("|\"accent\" is not a color"));
    EXPECT_TRUE(theme_of(replaced(THEME, "[0.1, 0.2, 0.3, 1.0]", "[0.1, 0.2]"))
                    .ends_with("|\"bg_primary\" is not a color"));
    EXPECT_TRUE(theme_of(replaced(THEME, "0.5\n", "\"strong\"\n"))
                    .ends_with("|\"glow_intensity\" is not a number"));
}

TEST(DamagedThemes, ThemesWithoutColorsAreRefused)
{
    EXPECT_EQ(theme_of(replaced(THEME, "\"name\"", "\"nam\"")).substr(0, 4), "two|")
        << "the name of its palette";
    EXPECT_EQ(theme_of("{}"), "refused: no \"name\"");
    EXPECT_EQ(theme_of(R"({"name": "a"})"), "refused: no \"colors\" object");
    EXPECT_EQ(theme_of(THEME.substr(0, THEME.find("\"glow_intensity\""))),
              "refused: no \"colors\" object")
        << "cut off in the colors";
}

// ─── Workspaces ──────────────────────────────────────────────────────────────

TEST(DamagedWorkspaces, FilesOfOldVersions)
{
    // Version 1: no scales, no interaction, and the numbers of that time.
    const std::string json = R"({
  "version": 1,
  "theme_name": "dark",
  "active_figure_index": 1,
  "figures": [
    {"title": "First", "width": 800, "height": 600, "grid_rows": 1, "grid_cols": 2,
     "axes": [
       {"x_min": -1.5, "x_max": 1e3, "y_min": 0, "y_max": 1, "x_label": "t [s]"},
       {"x_min": 0, "x_max": 1, "y_min": nan, "y_max": inf, "auto_fit": false}
     ],
     "series": [{"name": "a \"b\" \\ c", "type": "line", "color_r": 0.25, "visible": false}]},
    {"title": "Second"}
  ]
})";
    WorkspaceData     data;
    ASSERT_TRUE(Workspace::deserialize_json(json, data));
    EXPECT_EQ(data.version, 1u);
    EXPECT_EQ(data.theme_name, "dark");
    EXPECT_EQ(data.active_figure_index, 1u);
    ASSERT_EQ(data.figures.size(), 2u);
    const auto& fig = data.figures[0];
    EXPECT_EQ(fig.width, 800u);
    EXPECT_EQ(fig.grid_cols, 2);
    ASSERT_EQ(fig.axes.size(), 2u);
    EXPECT_DOUBLE_EQ(fig.axes[0].x_min, -1.5);
    EXPECT_DOUBLE_EQ(fig.axes[0].x_max, 1000.0);
    EXPECT_EQ(fig.axes[0].x_label, "t [s]");
    EXPECT_DOUBLE_EQ(fig.axes[1].y_min, 0.0) << "the default: nan is no limit";
    EXPECT_DOUBLE_EQ(fig.axes[1].y_max, 1.0);
    EXPECT_FALSE(fig.axes[1].auto_fit);
    ASSERT_EQ(fig.series.size(), 1u);
    EXPECT_EQ(fig.series[0].name, "a \"b\" \\ c");
    EXPECT_FLOAT_EQ(fig.series[0].color_r, 0.25f);
    EXPECT_FALSE(fig.series[0].visible);
    EXPECT_EQ(data.figures[1].title, "Second");
    EXPECT_EQ(data.figures[1].width, 1280u);
}

TEST(DamagedWorkspaces, TextsComeBackByteForByte)
{
    // 0.7 wrote the bytes of a label as they were, and a path with backslashes.
    WorkspaceData data;
    ASSERT_TRUE(
        Workspace::deserialize_json("{\"version\": 3, \"figures\": [{\"title\": \"Temp \xB0"
                                    "C\", \"series\": "
                                    "[{\"name\": \"tab\there\", \"dash_pattern\": [1, 2.5, .5]}]}],"
                                    "\"source_files\": [\"C:\\data\\x.csv\", \"[a] {b}\"],"
                                    "\"axis_link_state\": \"{\\\"groups\\\":[{\\\"id\\\":1}]}\"}",
                                    data));
    ASSERT_EQ(data.figures.size(), 1u);
    EXPECT_EQ(data.figures[0].title,
              "Temp \xB0"
              "C");
    ASSERT_EQ(data.figures[0].series.size(), 1u);
    EXPECT_EQ(data.figures[0].series[0].name, "tab\there");
    EXPECT_EQ(data.figures[0].series[0].dash_pattern, (std::vector<float>{1.0f, 2.5f, 0.5f}));
    EXPECT_EQ(data.source_files, (std::vector<std::string>{"C:\\data\\x.csv", "[a] {b}"}));
    EXPECT_EQ(data.axis_link_state, "{\"groups\":[{\"id\":1}]}");
}

TEST(DamagedWorkspaces, BracketsInATextAreText)
{
    WorkspaceData data;
    ASSERT_TRUE(Workspace::deserialize_json(
        R"({"version": 4, "figures": [{"title": "}]", "axes": [{"title": "[{"}]}, {"title": "b"}]})",
        data));
    ASSERT_EQ(data.figures.size(), 2u);
    EXPECT_EQ(data.figures[0].title, "}]");
    ASSERT_EQ(data.figures[0].axes.size(), 1u);
    EXPECT_EQ(data.figures[0].axes[0].title, "[{");
}

TEST(DamagedWorkspaces, CutOffAndNewerFilesAreRefused)
{
    const std::string whole = R"({"version": 4, "figures": [{"title": "a"}]})";
    WorkspaceData     data;
    EXPECT_TRUE(Workspace::deserialize_json(whole, data));
    EXPECT_TRUE(Workspace::deserialize_json(replaced(whole, "\"a\"}", "\"a\",}"), data));
    for (size_t size = 0; size < whole.size(); ++size)
        EXPECT_FALSE(Workspace::deserialize_json(whole.substr(0, size), data)) << size;
    EXPECT_FALSE(Workspace::deserialize_json(whole + "x", data));
    EXPECT_FALSE(Workspace::deserialize_json(replaced(whole, "a\"}]", "a\"]}"), data));
    EXPECT_FALSE(Workspace::deserialize_json(replaced(whole, "4", "5"), data));
}

// ─── Layouts inside of a workspace ───────────────────────────────────────────

TEST(DamagedLayouts, ACameraKeepsWhatCannotBeRead)
{
    Camera camera;
    camera.fov       = 30.0f;
    camera.near_clip = 0.5f;
    camera.deserialize(R"({"position":[1,2.5,-3],"target":[1,2],"fov":nan,"near_clip":"x",
                           "far_clip":1e99,"projection_mode":1,"up":[0,1,0]})");
    EXPECT_FLOAT_EQ(camera.position.y, 2.5f);
    EXPECT_FLOAT_EQ(camera.target.x, Camera{}.target.x);
    EXPECT_FLOAT_EQ(camera.fov, 30.0f);
    EXPECT_FLOAT_EQ(camera.near_clip, 0.5f);
    EXPECT_FLOAT_EQ(camera.far_clip, Camera{}.far_clip);
    EXPECT_EQ(camera.projection_mode, Camera::ProjectionMode::Orthographic);
    EXPECT_EQ(camera.up_axis, Camera::UpAxis::Y) << "from before up_axis was saved";

    camera.deserialize(R"({"up_axis":1,"distance":7)");
    EXPECT_EQ(camera.up_axis, Camera::UpAxis::Z);
    EXPECT_FLOAT_EQ(camera.distance, 7.0f);
    camera.deserialize("");
    camera.deserialize("[[[");
    EXPECT_FLOAT_EQ(camera.distance, 7.0f);
}

TEST(DamagedLayouts, PanesOfOldVersions)
{
    // Up to 0.5 a pane had one figure and no list.
    SplitViewManager panes;
    ASSERT_TRUE(panes.deserialize(
        R"({"active":2,"root":{"id":1,"leaf":false,"dir":"v","ratio":0.25,)"
        R"("first":{"id":2,"leaf":true,"figure":1},"second":{"id":3,"leaf":true,"figure":2}}})"));
    EXPECT_EQ(panes.pane_count(), 2u);
    EXPECT_EQ(panes.active_figure_index(), 2u);
    EXPECT_EQ(panes.root()->split_direction(), SplitDirection::Vertical);
    EXPECT_FLOAT_EQ(panes.root()->split_ratio(), 0.25f);

    const std::string whole = panes.serialize();
    for (size_t size = 0; size < whole.size(); ++size)
    {
        SplitViewManager other;
        EXPECT_EQ(other.deserialize(whole.substr(0, size)), size + 1 == whole.size()) << size;
    }
}

TEST(DamagedLayouts, AxisLinks)
{
    Figure fig;
    for (int i = 1; i <= 3; ++i)
        fig.subplot(3, 1, i);
    const auto links_of = [&fig](const std::string& json)
    {
        AxisLinkManager links;
        links.deserialize(
            json,
            [&fig](int i) -> Axes*
            { return i >= 0 && i < 3 ? fig.axes_mut()[static_cast<size_t>(i)].get() : nullptr; });
        std::string out;
        for (const auto& [id, group] : links.groups())
            out += group.name + ":" + std::to_string(group.members.size()) + ";";
        return out;
    };
    const std::string whole = R"({"groups":[{"id":1,"name":"X Link","axis":1,"members":[0,1]},)"
                              R"({"id":2,"name":"Y Link","axis":2,"members":[0, 1, 2]}]})";
    const std::string both  = links_of(whole);
    EXPECT_NE(both.find("X Link:2;"), std::string::npos);
    EXPECT_NE(both.find("Y Link:3;"), std::string::npos);
    EXPECT_EQ(links_of(replaced(whole, "\"id\":2", "\"id\":\"b\"")), "X Link:2;");
    EXPECT_EQ(links_of(replaced(whole, "[0,1]", "[0,9]")), "Y Link:3;");
    EXPECT_EQ(links_of(R"({"groups":5})"), "");
    EXPECT_EQ(links_of("{"), "");
}

// A name with a bracket was the end of its group.
TEST(DamagedLayouts, BracketsInTheNameOfALink)
{
    Figure fig;
    fig.subplot(2, 1, 1);
    fig.subplot(2, 1, 2);
    AxisLinkManager links;
    links.deserialize(R"({"groups":[{"id":1,"name":"a]}","axis":1,"members":[0,1]}]})",
                      [&fig](int i) { return fig.axes_mut()[static_cast<size_t>(i)].get(); });
    ASSERT_EQ(links.groups().size(), 1u);
    EXPECT_EQ(links.groups().begin()->second.name, "a]}");
}

// ─── Formulas and plugins ────────────────────────────────────────────────────

TEST(DamagedFormulas, WhatCanBeReadIsRead)
{
    const auto presets_of = [](const std::string& json)
    {
        ExpressionEngine engine;
        engine.deserialize_presets(json);
        std::string out;
        for (const ExpressionPreset& p : engine.presets())
            out += p.name + "=" + p.expression + "(" + std::to_string(p.variables.size()) + ");";
        return out;
    };
    const std::string whole = R"([{"name":"sum","expression":"$a + $b","variables":["$a","$b"]},)"
                              R"({"name":"half","expression":"$a / 2","variables":["$a"]}])";
    EXPECT_EQ(presets_of(whole), "sum=$a + $b(2);half=$a / 2(1);");
    EXPECT_EQ(presets_of(replaced(whole, "},{", "} {")), "sum=$a + $b(2);half=$a / 2(1);");
    EXPECT_EQ(presets_of(replaced(whole, "\"variables\":[\"$a\",\"$b\"]", "\"variables\":7")),
              "sum=$a + $b(0);half=$a / 2(1);");
    EXPECT_EQ(presets_of(replaced(whole, "\"variables\":[\"$a\",", "\"variables\"[\"$a\",")),
              "sum=$a + $b(2);half=$a / 2(1);");
    EXPECT_EQ(presets_of("{}"), "");
    EXPECT_EQ(presets_of(""), "");
}

TEST(DamagedFormulas, BracketsInATextAreText)
{
    ExpressionEngine engine;
    engine.deserialize_presets(
        R"([{"name":"a}","expression":"1","variables":[]},{"name":"b","expression":"2","variables":[]}])");
    ASSERT_EQ(engine.presets().size(), 2u);
    EXPECT_EQ(engine.presets()[0].name, "a}");
    EXPECT_EQ(engine.presets()[0].expression, "1");
}

TEST(DamagedManifests, WhatCanBeReadIsRead)
{
    const auto manifest_of = [](const std::string& json)
    {
        const TempFile file("plugin.json", json);
        PluginManifest m = load_plugin_manifest(file.path());
        std::string    out =
            m.name + "|" + m.version + "|" + m.api_version + "|" + m.author + "|" + m.description;
        for (const std::string& c : m.capabilities)
            out += "|" + c;
        return out;
    };
    const std::string whole = R"({
  "name": "demo", "version": "1.2", "api_version": "1.3", "author": "A \"B\"",
  "description": "one\ntwo", "size": 5, "capabilities": ["panel", "series"]
})";
    const std::string read  = "demo|1.2|1.3|A \"B\"|one\ntwo|panel|series";
    EXPECT_EQ(manifest_of(whole), read);
    EXPECT_EQ(manifest_of(replaced(whole, "\"series\"]", "\"series\",]")), read);
    EXPECT_EQ(manifest_of(replaced(whole, "\"1.2\",", "\"1.2\"")), read);
    EXPECT_EQ(manifest_of(whole.substr(0, whole.find(", \"size\""))),
              "demo|1.2|1.3|A \"B\"|one\ntwo");
    EXPECT_EQ(manifest_of("[1]"), "||||");
}

// The names of a nested object are not those of the plugin.
TEST(DamagedManifests, OnlyTheTopLevelCounts)
{
    const TempFile       file("plugin_nested.json",
                        R"({"links": {"name": "wrong", "version": "9"}, "name": "demo",
                            "version": "1.0", "api_version": "1.0"})");
    const PluginManifest m = load_plugin_manifest(file.path());
    EXPECT_EQ(m.name, "demo");
    EXPECT_EQ(m.version, "1.0");
}

// A number in the list made the reader go round for ever.
TEST(DamagedManifests, AListWithANumberIsRead)
{
    const TempFile file("plugin_number.json",
                        R"({"name": "demo", "version": "1.0", "api_version": "1.0",
                            "capabilities": ["panel", 5, "series"]})");
    EXPECT_EQ(load_plugin_manifest(file.path()).capabilities,
              (std::vector<std::string>{"panel", "series"}));
}
