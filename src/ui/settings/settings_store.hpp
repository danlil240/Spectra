#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/settings/export_settings.hpp"
#include "ui/settings/remembered_window.hpp"
#include "ui/theme/theme.hpp"

namespace spectra
{
class Figure;
enum class SeriesTransformMode : uint8_t;   // ui/commands/series_transform.hpp
}   // namespace spectra

namespace spectra::ui::settings
{

// Settings -> Plot defaults: how a plot created in the app starts out.  The
// built-in values are the library defaults, so an untouched section changes
// nothing.
struct PlotDefaults
{
    float line_width      = 2.0f;    // px
    float marker_size     = 6.0f;    // px
    float text_size       = 14.0f;   // axis label px; ticks are 1 px smaller, titles 4 px larger
    bool  grid            = true;
    int   legend_position = 5;   // spectra::LegendPosition (5 = Best)
    // Tick numbers of every plot (an app preference, applied at once):
    // spectra::TickNumberFormat (0 Auto, 1 Plain, 2 Scientific) and "1,5" vs "1.5".
    int  tick_number_format = 0;
    bool decimal_comma      = false;
    // Of date axes made from Unix times (spectra::set_default_time_zone): "UTC",
    // "local" (this computer's) or a name like "Europe/Berlin".
    std::string time_zone = "UTC";

    bool operator==(const PlotDefaults&) const = default;
};

// Clamp to what the plot text / line code accepts.
PlotDefaults sanitize_plot_defaults(PlotDefaults p);

// Makes the tick number format / decimal separator the process-wide tick
// label style (spectra::set_tick_label_style), and the time zone the default.
void apply_tick_label_settings(const PlotDefaults& p);

// A Custom Formula saved with Save Preset: listed in the Transforms menu.
struct FormulaPreset
{
    std::string name;
    std::string formula;
    bool        to_x = false;   // the formula computes x (default: y)

    bool operator==(const FormulaPreset&) const = default;
};

// Motion of views and panels: as the system asks for, always, or none.
enum class Motion
{
    System,
    Full,
    Reduced,
};
const char* motion_key(Motion m);   // as saved: "system", "full", "reduced"
Motion      motion_from_key(const std::string& key);

struct SettingsData
{
    PlotDefaults plot;

    std::string default_theme        = "night";
    std::string default_data_palette = "default";
    // Last dark / light theme used, for "Toggle Dark/Light Theme".
    std::string last_dark_theme  = "night";
    std::string last_light_theme = "light";
    // Saved as "startup_inspector_visible".  The older "inspector_visible" key
    // was written as true for everyone and never applied, so it is not read:
    // the inspector opens at startup only for users who ticked the box since.
    bool inspector_visible = false;
    bool nav_rail_visible  = true;
    bool timeline_visible  = false;
    // The Spectra app opens as it was left (AppConfig::remember_window): its
    // window, and the panels instead of the startup panels above.
    bool             remember_window = true;
    RememberedWindow window;
    // The same for Spectra started for an add-on (spectra-px4, spectra-ros), whose
    // panels are not those of Spectra itself.  See remembered_window().
    std::map<std::string, RememberedWindow> addon_windows;
    // The Spectra app asks GitHub once a day whether there is a newer version
    // (AppConfig::check_for_updates), last at this time (Unix seconds, 0 = never).
    bool    check_for_updates  = true;
    int64_t updates_checked_at = 0;
    // App UI scale (1.0 = 100%); clamped to ThemeManager::UI_SCALE_MIN..MAX.
    float ui_scale = 1.0f;
    // Views, panels and the wheel zoom glide, or go to their end at once.
    Motion motion = Motion::System;
    // Where the Transforms menu and the Custom Formula dialog put the result
    // (default Copy: next to the source).  Older files have the bool
    // "transform_overwrite" instead, read as Overwrite when true.
    SeriesTransformMode transform_output{};
    // Data files (CSV, ULog, MCAP, ...) opened or dropped most recently, newest
    // first, absolute paths; shown on the start page.  See push_recent_file().
    std::vector<std::string> recent_files;
    // Folder of the last export (figure image, CSV, window screenshot).
    std::string last_export_dir;

    // Last choices of the Export options dialog (file.export_dialog).
    ExportDialogSettings export_dialog;

    // Glass / transparency set in Settings -> Appearance for theme
    // `glass_theme`.  Unset: every theme starts with its own glass defaults.
    // Saved only when it differs from that theme's defaults, so built-in
    // default changes still reach users who never touched the sliders.
    std::optional<ui::ThemeGlassSettings> glass;
    std::string                           glass_theme;
    // Native plugins switched off in the Plugins panel (manifest names): not
    // loaded at start.
    std::vector<std::string> disabled_native_plugins;
    // Those switched on there: opt-in ones (NativePluginManifest::opt_in) load only then.
    std::vector<std::string> enabled_native_plugins;
    // Plugins panel: custom folders scanned for plugins, also at start.
    std::vector<std::string> plugin_scan_dirs;
    // Plugin files (paths) switched off in the Plugins panel: a scan leaves them out.
    std::vector<std::string> disabled_plugins;
    // Custom Formula presets (Save Preset), in the order they were saved.
    std::vector<FormulaPreset> formula_presets;
    // Own formulas of the Fit dialog with which a curve was added, newest first.
    // See push_fit_formula().
    std::vector<std::string> fit_formulas;
};

// The window that Spectra started for @p addon ("" for none) opens as, and is saved to.
RememberedWindow&       remembered_window(SettingsData& d, std::string_view addon);
const RememberedWindow& remembered_window(const SettingsData& d, std::string_view addon);

// The Plugins panel's switch of a native plugin, for the next start.
void set_native_plugin_enabled(SettingsData& d, const std::string& name, bool enabled);

// Longest SettingsData::recent_files list.
inline constexpr size_t MAX_RECENT_FILES = 8;

// Moves @p path (made absolute and lexically normal) to the front of @p list,
// dropping duplicates and anything beyond @p max_entries.  Empty paths are ignored.
void push_recent_file(std::vector<std::string>& list,
                      const std::string&        path,
                      size_t                    max_entries = MAX_RECENT_FILES);
// Removes @p path (as given or normalized) from @p list.
void remove_recent_file(std::vector<std::string>& list, const std::string& path);

// Longest SettingsData::fit_formulas list.
inline constexpr size_t MAX_FIT_FORMULAS = 8;

// Moves @p formula to the front of @p list, as push_recent_file() does.
void push_fit_formula(std::vector<std::string>& list, const std::string& formula);

// Theme and data palette an App starts with.
struct StartupTheme
{
    std::string theme;
    std::string data_palette;
};

// Resolve the startup theme/palette.  Precedence: explicit (non-empty)
// @p theme / @p data_palette, then @p user settings when non-null, then the
// built-in defaults (SettingsData{}).  Pure; does not touch the filesystem.
StartupTheme resolve_startup_theme(const SettingsData* user,
                                   const std::string&  theme,
                                   const std::string&  data_palette);

// Whether an App should read the user's settings file: windowed apps always
// do; headless apps only when explicitly asked, so exports are reproducible.
inline bool reads_user_settings(bool headless, bool use_user_settings)
{
    return !headless || use_user_settings;
}

class SettingsStore;

// Apply the plot defaults to a figure created in the app (before it gets
// axes): later axes and series start with them.  No-op for built-in values.
void apply_plot_defaults(spectra::Figure& fig, const PlotDefaults& p);

// What Settings -> Appearance shows.  The combos display the *active* theme
// and data palette (ThemeManager), which commands, undo/redo and automation
// may change without touching the saved startup default.  When the two
// differ the panel shows a secondary "Startup default: ..." hint.
struct AppearanceState
{
    std::string active_theme;
    std::string startup_theme;
    std::string active_data_palette;
    std::string startup_data_palette;

    bool theme_matches_startup() const { return active_theme == startup_theme; }
    bool data_palette_matches_startup() const
    {
        return active_data_palette == startup_data_palette;
    }
};

AppearanceState appearance_state(const ui::ThemeManager& tm, const SettingsData& d);

// A choice in Settings or by a command: makes @p theme active, with the glass values it
// has after a restart, and saves it as the startup default (notifies @p store).  Returns false when
// the theme is not registered, in which case nothing changes.
bool select_theme(ui::ThemeManager& tm, SettingsStore& store, const std::string& theme);
bool select_data_palette(ui::ThemeManager& tm, SettingsStore& store, const std::string& palette);

// Save the currently active theme / data palette as the startup default.
void make_active_theme_default(const ui::ThemeManager& tm, SettingsStore& store);
void make_active_data_palette_default(const ui::ThemeManager& tm, SettingsStore& store);

// Startup appearance of an App or window process.  The theme and data palette
// come from resolve_startup_theme(@p user, @p theme, @p data_palette).  With
// @p user (the app reads settings.json) it also restores the toggle pair,
// the UI scale and the glass settings: @p user's custom glass when it was
// saved for the startup theme, else that theme's glass defaults.  Without
// @p user only theme and palette change, so headless exports stay
// reproducible.  settings.json is the only source: default_theme.json is not
// read here (see migrate_legacy_glass()).
void apply_startup_appearance(ui::ThemeManager&   tm,
                              const SettingsData* user,
                              const std::string&  theme        = {},
                              const std::string&  data_palette = {});

// Record the active glass settings in @p store for the active theme: kept as
// custom glass when they differ from the theme's defaults, cleared otherwise
// (custom glass of another theme stays).
// Notifies (saves) only when the stored value changed; returns true then.
bool remember_glass(const ui::ThemeManager& tm, SettingsStore& store);

class SettingsStore
{
   public:
    SettingsStore()  = default;
    ~SettingsStore() = default;

    SettingsStore(const SettingsStore&)            = delete;
    SettingsStore& operator=(const SettingsStore&) = delete;

    bool load();
    bool load(const std::string& path);

    // Writes what changed since the last load() or save(); settings that
    // another running Spectra saved meanwhile stay in the file.
    bool save();
    // Writes everything to @p path.
    bool save(const std::string& path, std::string* error = nullptr) const;
    // Why the last save() failed, once; empty when there is nothing to report.
    std::string take_save_error() { return std::exchange(save_error_, {}); }

    const SettingsData& data() const { return data_; }
    SettingsData&       data_mut() { return data_; }

    // Whether views and panels go to their end at once: SettingsData::motion,
    // and what the system asks for (looked up once, on the first call).
    bool reduces_motion() const;

    // apply_startup_appearance(tm, &data()).
    void apply_to(ui::ThemeManager& tm) const;

    // One-time migration of glass customised by earlier versions, which saved
    // it only to default_theme.json (ThemeManager::read_default_glass()): when
    // the loaded file had no glass entry, copy that file's glass (when it
    // differs from its theme's defaults) and notify.  Returns true when
    // anything was migrated.
    bool migrate_legacy_glass(const ui::ThemeManager& tm);

    // Whether the loaded file had a glass entry (custom or not); false for a
    // file written before glass moved into settings.json.
    bool has_saved_glass() const { return has_saved_glass_; }

    // Recent data files (start page).  Each change notifies listeners, which
    // save the file in windowed apps.
    void add_recent_file(const std::string& path);
    void forget_recent_file(const std::string& path);
    void clear_recent_files();

    static std::string default_path();

    using ChangeCallback = std::function<void()>;
    void set_on_change(ChangeCallback cb) { on_change_ = std::move(cb); }
    void notify_change();

    // Reports a failed save of another per-user file (take_save_error()).
    void report_save_error(std::string why) { save_error_ = std::move(why); }
    // Counts saves of the key bindings, so that every window of the process
    // reads them again.
    uint64_t shortcuts_revision() const { return shortcuts_revision_; }
    void     shortcuts_saved() { ++shortcuts_revision_; }

   private:
    SettingsData   data_;
    SettingsData   saved_;   // data_ at the last load() or save()
    std::string    save_error_;
    uint64_t       shortcuts_revision_ = 0;
    ChangeCallback on_change_;
    std::string    loaded_path_;
    bool           has_saved_glass_ = false;

    mutable std::optional<bool> system_reduces_motion_;
};

}   // namespace spectra::ui::settings
