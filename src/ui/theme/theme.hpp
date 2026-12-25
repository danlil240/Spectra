#pragma once

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <spectra/theme_api.hpp>
#include <string_view>

#include "design_tokens.hpp"
#include "draw/data_palette.hpp"
#include "draw/plot_colors.hpp"
#include "draw/plot_theme.hpp"

struct ImVec4;   // Forward declarations for ImGui
struct ImGuiContext;

namespace spectra::ui
{
struct ThemeGlassSettings;
enum class GlassSurface;
}   // namespace spectra::ui

namespace spectra
{
class EventSystem;
class Figure;

namespace detail
{
// Invokes the registered public theme-change callback (if any) with `snap`.
// Holds the registration lock for the whole call, so it is synchronized with
// register_theme_change_callback().  Implemented in theme_api.cpp.
void invoke_theme_change_callback(const ThemeSnapshot& snap);

// Test-only: called inside invoke_theme_change_callback() after the registered
// pointer is loaded and before it is called (nullptr disables).
void set_theme_callback_dispatch_hook_for_testing(void (*hook)());
}   // namespace detail
}   // namespace spectra

namespace spectra::ui
{

enum class ThemeKind
{
    Dark,
    Light,
    HighContrast,
};

struct ThemeGlassSettings
{
    float master_intensity = 0.65f;
    float panel_alpha      = 0.62f;
    float plot_alpha       = 0.28f;
    float toolbar_alpha    = 0.58f;
    float glow_strength    = 0.45f;
    bool  blur_enabled     = false;

    static ThemeGlassSettings night_defaults();
    static ThemeGlassSettings dark_defaults();
    static ThemeGlassSettings light_defaults();

    void clamp();

    bool operator==(const ThemeGlassSettings&) const = default;
};

enum class GlassSurface
{
    Panel,
    Toolbar,
    Plot,
};

struct Theme
{
    std::string        name;
    std::string        display_name;   // Human-readable name for UI ("High Contrast")
    ThemeColors        colors;
    DataPalette        data_palette;   // Theme's default palette (used when "default" is selected)
    ThemeGlassSettings glass_defaults;

    // Visual properties
    float opacity_panel    = 0.95f;   // Panel background opacity (for blur effect)
    float opacity_tooltip  = 0.98f;   // Tooltip background opacity
    float shadow_intensity = 1.0f;    // Shadow alpha multiplier
    float border_width     = tokens::BORDER_WIDTH_NORMAL;   // Default border width
    bool  use_blur         = true;                          // Enable backdrop blur effects

    // Animation settings
    float animation_speed   = 1.0f;   // Global animation speed multiplier
    bool  enable_animations = true;   // Master animation toggle

    // Color space: when true, theme color values are in sRGB and must be
    // converted to linear before passing to the VK_FORMAT_B8G8R8A8_SRGB
    // framebuffer.  Night theme sets this to true; Dark/Light do not.
    bool linearize_colors = false;
};

class ThemeManager : public PlotTheme
{
   public:
    // Returns the ThemeManager registered via set_current().
    // Asserts if no instance has been set — every entry point must own
    // a ThemeManager and call set_current() before any access.
    static ThemeManager& instance();

    // Theme registration and switching
    void               register_theme(const std::string& name, Theme theme);
    void               set_theme(const std::string& name);
    const Theme&       current() const;
    const ThemeColors& colors() const override;
    bool               linear_colors() const override { return current().linearize_colors; }
    const std::string& current_theme_name() const;
    // Human-readable name of a theme id for UI labels ("high_contrast" -> "High Contrast").
    // Uses the registered theme's display_name, falling back to theme_display_name(id).
    std::string display_name(std::string_view theme_id) const;
    // Registered theme `theme_id`, or nullptr (theme pickers draw previews from it).
    const Theme* find_theme(std::string_view theme_id) const;

    // Registered theme ids: the built-ins first (night, dark, light,
    // high_contrast), then any other registered theme in name order.
    std::vector<std::string> available_themes() const;

    // Dark / light classification for the "Toggle Dark/Light Theme" command:
    // "high_contrast" is its own kind, any other theme is Light when its plot
    // canvas is light and Dark otherwise (unknown ids count as Dark).
    ThemeKind theme_kind(std::string_view theme_id) const;

    // Last dark and last light theme made active.  set_theme() records them
    // (high contrast is never recorded); set_last_themes() restores them from
    // settings and ignores ids that are unregistered or of the wrong kind.
    const std::string& last_dark_theme() const { return last_dark_theme_; }
    const std::string& last_light_theme() const { return last_light_theme_; }
    void               set_last_themes(const std::string& dark, const std::string& light);

    // Theme the toggle switches to: the last light theme from a dark or high
    // contrast theme, the last dark theme from a light one.
    const std::string& toggle_theme_target() const;

    // Data palette management.  The selected palette name is global across
    // themes; "default" resolves to the active theme's own default palette
    // (Theme::data_palette), so it suits the theme's background.
    void               set_data_palette(const std::string& palette_name);
    void               register_data_palette(const std::string& name, DataPalette palette);
    const DataPalette& current_data_palette() const;
    const DataPalette& get_data_palette(const std::string& name) const;
    const std::vector<std::string>& available_data_palettes() const;
    const std::string& current_data_palette_name() const { return current_data_palette_name_; }

    // Plot surface of a figure (S10).  A figure whose FigureStyle::background_override
    // is set is drawn on that colour instead of the theme canvas, so every
    // background-dependent choice (format-letter shades, 'k'/'w' remapping, the
    // "default" palette, axis/tick/title/legend ink) must follow that surface.
    // plot_surface_colors() returns the active colours with bg_canvas replaced by
    // the override; when the override's lightness is opposite to the theme
    // canvas, the plot ink tokens come from the built-in theme of that lightness
    // ("light" or "dark").  Without an override — or with one equal to the theme
    // canvas — the result equals colors().
    ThemeColors        plot_surface_colors(const FigureStyle& style) const override;
    const DataPalette& plot_surface_data_palette(const FigureStyle& style) const override;

    // Palette swatches as the plot actually draws them: palette `name` ("" =
    // the current palette, "default" = the theme's own) passed through
    // visible_data_palette() against the theme canvas, then through the final
    // adapt_series_color_to_theme() ink step (pure black / white slots become
    // the theme foreground), exactly as auto-coloured series reach the screen.
    // Settings and colour-picker swatches draw (and the picker assigns) these
    // final colours.  The raw palette definition stays available through
    // get_data_palette() / current_data_palette(), and the pre-ink auto slot
    // values (what Series::color() holds) through visible_data_palette().
    DataPalette displayed_data_palette(const std::string& name = {}) const;

    // Animated palette transition
    void transition_palette(const std::string& palette_name,
                            float              duration_sec = tokens::DURATION_SLOW);
    bool is_palette_transitioning() const;

    // App UI scale setting (1.0 = 100%), clamped to [UI_SCALE_MIN, UI_SCALE_MAX].
    // apply_to_imgui() scales ImGui sizes and fonts by it; overlays receive it
    // through ImGui's FontScaleMain.  set_ui_scale() re-applies to the current
    // ImGui context.
    static constexpr float UI_SCALE_MIN = 0.75f;
    static constexpr float UI_SCALE_MAX = 2.0f;
    static float           clamp_ui_scale(float scale);
    void                   set_ui_scale(float scale);
    // The scale to draw at: the setting times the one of the display that the
    // window of the current ImGui context is on.
    float ui_scale() const;
    float user_ui_scale() const { return ui_scale_; }   // the setting alone

    // Displays of different scale can show windows at the same time, so the
    // scale of a display is kept with the ImGui context of each window.  `scale`
    // belongs to the caller and must outlive the context.
    static void set_display_scale(ImGuiContext& context, const float* scale);

    // False: never touches the current ImGui context.  For the headless App that
    // renders an export on a worker thread while a window builds its UI.
    void set_styles_imgui(bool on) { styles_imgui_ = on; }

    // Theme application
    void apply_to_imgui();   // Updates all ImGui style colors

    // Animated theme transition
    void transition_to(const std::string& name, float duration_sec = tokens::DURATION_SLOW);
    void update(float dt);   // Update ongoing transitions
    bool is_transitioning() const;

    // Per-export theme (Figure::save_png / save_svg with ExportOptions::theme).
    // push_export_theme() makes colors(), current() and the "default" data palette
    // follow the registered theme `name` until pop_export_theme(), without
    // touching ImGui, theme listeners or the persisted selection; any running
    // theme or palette transition is suspended and resumed afterwards.  Returns
    // false (and changes nothing) for an unknown name or while another export
    // theme is active.  Prefer ScopedExportTheme.
    bool push_export_theme(const std::string& name);
    void pop_export_theme();
    bool export_theme_active() const { return export_override_.active; }

    // Theme persistence.  export_theme() writes the active theme (colours,
    // display name, its own data palette and the current glass settings);
    // import_theme() registers the theme in such a file, including its data
    // palette, and applies its glass settings.
    bool export_theme(const std::string& path) const;
    bool import_theme(const std::string& path);
    // <config dir>/default_theme.json: a snapshot of the active theme (colours
    // and glass).  Legacy: the app no longer writes or reads it at startup;
    // settings.json (ui::settings::SettingsStore) holds the startup theme and
    // the user's glass settings.  read_default_glass() returns the glass block
    // of that file (falling back to ~/.spectra/default_theme.json) and the theme
    // it was saved with, so startup can migrate it once; false when there is
    // no such file or it has no glass block.
    void save_current_as_default();
    void load_default();
    bool read_default_glass(std::string& theme_name, ThemeGlassSettings& out) const;

    // ── Theme / palette registry ──────────────────────────────────────────
    // Built-in ids in picker order.  User themes and palettes (files in the
    // config dir, or imported from Settings) come after them, by id.
    static const std::vector<std::string>& builtin_theme_ids();
    static const std::vector<std::string>& builtin_data_palette_ids();
    static bool                            is_builtin_theme(std::string_view id);
    static bool                            is_builtin_data_palette(std::string_view id);

    // Registered palette ids in picker order: the built-ins as listed by
    // builtin_data_palette_ids(), then the others by id.  (available_data_palettes()
    // stays sorted by id.)
    std::vector<std::string> ordered_data_palettes() const;
    // Readable palette name for labels ("colorblind" -> "Okabe-Ito (Colorblind)").
    std::string data_palette_label(const std::string& id) const;

    // Theme / palette files.  load_theme_file() registers the theme of a file
    // written by export_theme() (or export_theme_file()) without making it
    // active or touching the glass settings; the file's glass block becomes the
    // theme's glass defaults.  Built-in ids are refused unless
    // allow_builtin_override.  Returns the registered id, or "" (and *error)
    // on failure.  Palette files hold one palette object
    // ({"name", "description", "colorblind_safe", "sequential", "colors"}),
    // colours as [r, g, b, a] floats or "#rrggbb[aa]" strings.
    // Colours a theme file lacks are those of Night, or of Light when its canvas is light;
    // *warning names keys that are unknown or no colour.  Exports of a built-in get the id
    // "<id>_custom", which can be loaded.
    std::string load_theme_file(const std::string& path,
                                std::string*       error                  = nullptr,
                                bool               allow_builtin_override = false,
                                std::string*       warning                = nullptr);
    std::string load_data_palette_file(const std::string& path, std::string* error = nullptr);
    bool        export_theme_file(const std::string& theme_id, const std::string& path) const;
    bool export_data_palette_file(const std::string& palette_id, const std::string& path) const;

    // User files: <config dir>/themes/*.json and <config dir>/palettes/*.json.
    // load_user_files() registers every valid file (built-in ids are skipped);
    // problems are reported in `errors`, never thrown.
    struct UserFilesResult
    {
        std::vector<std::string> themes;     // registered theme ids
        std::vector<std::string> palettes;   // registered palette ids
        std::vector<std::string> errors;     // "<file>: <reason>"
        std::vector<std::string> warnings;   // of themes that were loaded
        // Entries of an earlier load whose file is gone (or now invalid),
        // unregistered; an active one falls back to a built-in.
        std::vector<std::string> removed_themes;
        std::vector<std::string> removed_palettes;
    };
    static std::filesystem::path user_themes_dir(const std::filesystem::path& config_dir);
    static std::filesystem::path user_palettes_dir(const std::filesystem::path& config_dir);
    UserFilesResult              load_user_files(const std::filesystem::path& config_dir);
    bool                         is_user_theme(std::string_view id) const;
    bool                         is_user_data_palette(std::string_view id) const;

    // Import a theme or palette file (detected from its "colors" entry: an
    // object for a theme, an array for a palette) into the user dir under
    // `config_dir`, so it is loaded again on the next start, and register it.
    // A built-in id is renamed to "<id>_custom".
    struct ImportResult
    {
        bool        ok         = false;
        bool        is_palette = false;
        std::string id;
        std::string error;
        std::string warning;   // colours that were not read
    };
    ImportResult import_user_file(const std::string& path, const std::filesystem::path& config_dir);

    // ── Colour vision deficiency preview (view only) ──────────────────────
    // While set, on-screen plots are drawn as seen with that deficiency (see
    // simulate_cvd()).  It is never persisted and never applies to exports:
    // ScopedExportTheme suspends it for the export's duration.
    void    set_cvd_preview(CVDType type);
    CVDType cvd_preview() const override { return cvd_preview_; }
    // `c` as the current preview shows it (unchanged when no preview is set).
    Color          cvd_view_color(const Color& c) const;
    spectra::Color cvd_view_color(const spectra::Color& c) const;

    // Glass / transparency (user-adjustable; persisted with default theme export)
    const ThemeGlassSettings& glass() const { return glass_settings_; }
    ThemeGlassSettings&       glass_mut() { return glass_settings_; }
    void  set_glass_settings(const ThemeGlassSettings& settings, bool apply = true);
    void  reset_glass_defaults();
    float glass_surface_alpha(GlassSurface surface) const;
    Color glass_resolved_surface(Color base, GlassSurface surface) const;
    Color glass_resolved_plot_background() const;
    float effective_glow_intensity() const;

    // Version counter — incremented on every theme color change.
    // Renderers can compare against their cached version to skip redundant uploads.
    uint32_t theme_version() const { return theme_version_; }

    // Fill a public ThemeSnapshot from this instance's current (display) colors.
    void fill_snapshot(ThemeSnapshot& out) const;

    // Utility
    Color get_color(const std::string& color_name) const;
    Color lerp_color(const std::string& color_name, const Color& target, float t) const;

    // Redirect ThemeManager::instance() to a specific instance.
    // Call with a non-null pointer to make instance() return that object;
    // call with nullptr to clear.  Every entry point (App, agent, embed,
    // Qt runtime) must own a ThemeManager and call set_current() before
    // any subsystem accesses instance().  Calling instance() without a
    // prior set_current() triggers an assertion failure.
    static void set_current(ThemeManager* tm);

    // For an App that may run inside another App's process (the Export
    // dialog renders through a headless App on a worker thread): becomes the
    // process-wide instance when there is none, otherwise only this thread's
    // instance, so the other App's UI keeps its own theme.  Pair with
    // release_current().
    static void claim_current(ThemeManager* tm);
    // Undo claim_current(tm): clears whichever slot @p tm holds.
    static void release_current(ThemeManager* tm);

    // Publicly constructible so owners (App, agent, embed, Qt) can create
    // their own instances.
    ThemeManager() = default;

    // Set the event system for cross-subsystem notifications.
    void set_event_system(spectra::EventSystem* es) { event_system_ = es; }

    // Ensure themes and palettes are initialized. Safe to call multiple times.
    // ImGuiIntegration calls this before apply_to_imgui() so the injected
    // instance is ready without going through instance().
    void ensure_initialized();

   private:
    // Unregister a user theme / palette (load_user_files() reconciliation).
    bool unregister_user_theme(const std::string& id);
    bool unregister_user_data_palette(const std::string& id);

    bool                                   styles_imgui_ = true;
    std::unordered_map<std::string, Theme> themes_;
    std::string                            current_theme_name_ = "night";
    Theme*                                 current_theme_      = nullptr;
    std::string                            last_dark_theme_    = "night";
    std::string                            last_light_theme_   = "light";

    std::unordered_map<std::string, DataPalette> data_palettes_;
    mutable std::vector<std::string>             palette_names_cache_;
    mutable bool                                 palette_names_dirty_       = true;
    std::string                                  current_data_palette_name_ = "default";

    // Theme transition state (does NOT mutate stored themes)
    bool        transitioning_       = false;
    float       transition_time_     = 0.0f;
    float       transition_duration_ = 0.0f;
    ThemeColors transition_start_colors_;
    ThemeColors transition_target_colors_;
    std::string transition_target_name_;
    ThemeColors display_colors_;   // Current colors for rendering (may be mid-transition)
    bool        display_colors_valid_ = false;

    // Palette transition state
    bool               palette_transitioning_       = false;
    float              palette_transition_time_     = 0.0f;
    float              palette_transition_duration_ = 0.0f;
    std::vector<Color> palette_start_colors_;
    std::vector<Color> palette_target_colors_;
    std::string        palette_transition_target_name_;
    DataPalette        display_palette_;   // Current palette for rendering
    bool               display_palette_valid_ = false;

    // Theme version counter (monotonically increasing)
    uint32_t theme_version_ = 0;

    // Default theme persistence
    std::string default_theme_path_;

    // Event system for cross-subsystem notifications
    spectra::EventSystem* event_system_ = nullptr;

    // Public ThemeChangeCallback bridge (see include/spectra/theme_api.hpp).
    // Invokes the registered callback when the snapshot colors differ from the
    // last snapshot this instance reported; identical snapshots are dropped.
    void          notify_public_theme_change();
    ThemeSnapshot last_notified_snapshot_{};
    bool          last_notified_valid_ = false;

    ThemeGlassSettings glass_settings_;
    ThemeGlassSettings glass_defaults_for(const std::string& theme_name) const;

    // State saved by push_export_theme(), restored by pop_export_theme().
    struct ExportOverride
    {
        bool        active = false;
        std::string theme_name;
        Theme*      theme                 = nullptr;
        bool        transitioning         = false;
        bool        display_colors_valid  = false;
        bool        palette_transitioning = false;
        bool        display_palette_valid = false;
    } export_override_;

    // displayed_data_palette() cache: recomputed only when the source colours,
    // the ramp flag, the canvas or the theme ink change.
    struct DisplayedPaletteCache
    {
        std::vector<Color> src;
        bool               sequential = false;
        Color              canvas;
        Color              ink;   // text_primary used for the final ink step
        DataPalette        result;
        bool               valid = false;
    };
    mutable DisplayedPaletteCache displayed_palette_cache_;

    float ui_scale_ = 1.0f;

    CVDType                         cvd_preview_ = CVDType::None;
    std::unordered_set<std::string> user_themes_;     // ids loaded from user files
    std::unordered_set<std::string> user_palettes_;   // ids loaded from user files

    void               initialize_default_themes();
    void               initialize_data_palettes();
    const DataPalette& resolve_data_palette(const std::string& name) const;
    ThemeColors interpolate_colors(const ThemeColors& start, const ThemeColors& end, float t) const;
    // Built-in theme whose ink suits @p style's override surface when that
    // surface's lightness is opposite to the theme canvas; nullptr otherwise.
    const Theme* plot_surface_ink_theme(const FigureStyle& style) const;
};

// RAII guard for ThemeManager::push_export_theme(): renders with theme `name`
// for the guard's lifetime.  An empty name keeps the active theme; an unknown
// name logs a warning and keeps the active theme.  Either way the CVD preview
// (a view-only setting) is suspended while the guard lives.  A null manager
// does nothing.
class ScopedExportTheme
{
   public:
    ScopedExportTheme(ThemeManager* tm, const std::string& name);
    ~ScopedExportTheme();
    ScopedExportTheme(const ScopedExportTheme&)            = delete;
    ScopedExportTheme& operator=(const ScopedExportTheme&) = delete;

    bool active() const { return active_; }

    // True when a capture with export theme `name` must be drawn under a
    // ScopedExportTheme: it has its own theme, or the CVD preview is on and
    // must be suspended so the file gets the real colours.
    static bool needed_for(const ThemeManager* tm, const std::string& name);

   private:
    ThemeManager* tm_        = nullptr;
    bool          active_    = false;
    CVDType       saved_cvd_ = CVDType::None;   // CVD preview, restored afterwards
};

// Fallback display name for a theme id without a registered display_name:
// underscores become spaces and each word is capitalised ("my_theme" -> "My Theme").
std::string theme_display_name(std::string_view theme_id);

// Convenience accessors
inline const ThemeColors& theme()
{
    return ThemeManager::instance().colors();
}
inline const DataPalette& data_palette()
{
    return ThemeManager::instance().current_data_palette();
}

// ─── Icon Alpha System ──────────────────────────────────────────────────────
// Returns the appropriate alpha for an icon given its interaction state.
// Active icons use accent color at full alpha; inactive icons are readable
// but deliberately quieter than labels.
inline float icon_alpha(bool active, bool hovered, bool disabled)
{
    if (disabled)
        return 0.34f;
    if (active)
        return 1.0f;
    if (hovered)
        return 0.92f;
    return 0.82f;
}

// ─── Hover Transition Helper ────────────────────────────────────────────────
// Smoothly interpolates a hover state float (0..1) each frame.
// Call once per widget per frame with dt and current is_hovered.
inline float smooth_hover_state(float current_t, float dt, bool is_hovered)
{
    float target = is_hovered ? 1.0f : 0.0f;
    float speed = is_hovered ? (1.0f / tokens::DURATION_HOVER) : (1.0f / 0.12f);   // 120ms fade-out
    float step  = speed * dt;
    if (current_t < target)
        return std::min(current_t + step, target);
    if (current_t > target)
        return std::max(current_t - step, target);
    return current_t;
}

// ─── Shell Semantic Helpers ─────────────────────────────────────────────────
// These helpers centralize the visual language for the app shell so header,
// tab bar, rail, and status bar share one set of rules instead of magic values.

// Readability-preserving alpha floor for shell surfaces.
inline float shell_surface_alpha(float requested)
{
    return std::max(requested, 0.55f);
}

// Common shell interaction-state colors derived from the current theme.
inline Color control_surface_color(const ThemeColors& c, bool active, bool hovered, float t = 1.0f)
{
    if (active)
        return c.bg_tertiary.lerp(c.accent, 0.12f * t);
    if (hovered)
        return c.bg_tertiary.lerp(c.accent, 0.08f * t);
    return c.bg_secondary.lerp(c.bg_tertiary, 0.55f * t);
}

inline Color control_border_color(const ThemeColors& c, bool active, bool hovered, float t = 1.0f)
{
    if (active)
        return c.accent.lerp(c.border_strong, 0.25f * (1.0f - t));
    if (hovered)
        return c.border_default.lerp(c.accent, 0.35f * t);
    return c.border_subtle;
}

inline Color control_text_color(const ThemeColors& c, bool active, bool hovered)
{
    if (active)
        return c.accent_hover;
    if (hovered)
        return c.text_primary;
    return c.text_secondary;
}

// Soft glow color for active/selected shell controls. Intensity is controlled
// by the caller via alpha; this just returns the hue.
inline Color control_glow_color(const ThemeColors& c)
{
    if (c.accent_glow.a > 0.0f)
        return c.accent_glow;
    // Themes without a dedicated glow hue use their normal accent.
    return c.accent;
}

// ─── Contrast-checked UI colours ────────────────────────────────────────────

// True when the theme's app chrome (bg_primary) is light.
inline bool is_light_chrome(const ThemeColors& c)
{
    return c.bg_primary.luminance() > 0.4f;
}

// Scrim ImGui draws behind modal dialogs (ImGuiCol_ModalWindowDimBg). Light
// chrome gets a stronger, slate-tinted scrim so the dialog stands apart.
Color modal_dim_color(const ThemeColors& c);

// Status-bar frame rate badge. Its text reaches 4.5:1 against the pill.
struct StatusPerfColors
{
    Color fps_fill;
    Color fps_border;
    Color fps_text;
};
StatusPerfColors status_perf_colors(const ThemeColors& c, bool fps_live, float glow_intensity);

// Empty-state / welcome action buttons, resolved against the opaque `backdrop`
// they are drawn on. Fills are opaque. Contract (per fill / hover / active
// state, guarded by UiShellButtons.ActionButtonsReachContrastTargets):
//  * text reaches 4.5:1 (WCAG text) against every fill state;
//  * primary: the filled shape itself is the button edge, a graphical object,
//    so each fill state reaches 3:1 (WCAG 1.4.11 non-text) against the
//    backdrop — not 4.5:1 (Light's accent fill is ~4.15:1 on bg_primary);
//  * secondary: the fill barely differs from the backdrop, so the outline
//    carries the edge and is held to 4.5:1 against the backdrop.
struct ActionButtonColors
{
    Color fill;
    Color hover;
    Color active;
    Color text;
    Color border;   // alpha 0 = no border
};
ActionButtonColors action_button_colors(const ThemeColors& c, bool primary, const Color& backdrop);

// Opaque outline of a checkbox's box.  The box fill (bg_tertiary) barely
// differs from the panels it sits on, so the outline carries the edge: it
// reaches 3:1 (WCAG 1.4.11 non-text) against bg_secondary (Inspector),
// bg_elevated (Settings, dialogs) and the box fill itself.
Color checkbox_border_color(const ThemeColors& c);

}   // namespace spectra::ui
