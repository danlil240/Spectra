#include "theme.hpp"
#include "core/config_paths.hpp"
#include "core/json_key.hpp"

#include "design_tokens.hpp"
#include "glass_tokens.hpp"

#include <cmath>

#include <algorithm>
#include <format>
#include <limits>
#include <cassert>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/event_bus.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <sstream>
#include <vector>

#include "imgui.h"

namespace spectra::ui
{

void ThemeGlassSettings::clamp()
{
    master_intensity = std::clamp(master_intensity, 0.0f, 1.0f);
    panel_alpha      = std::clamp(panel_alpha, 0.0f, 1.0f);
    plot_alpha       = std::clamp(plot_alpha, 0.0f, 1.0f);
    toolbar_alpha    = std::clamp(toolbar_alpha, 0.0f, 1.0f);
    glow_strength    = std::clamp(glow_strength, 0.0f, 1.0f);

    // Preserve readability: panel/toolbar surfaces must stay sufficiently opaque
    // so text and borders remain visible at high transparency settings.
    panel_alpha   = std::max(panel_alpha, 0.35f);
    toolbar_alpha = std::max(toolbar_alpha, 0.30f);
    plot_alpha    = std::max(plot_alpha, 0.25f);
}

ThemeGlassSettings ThemeGlassSettings::night_defaults()
{
    ThemeGlassSettings s;
    s.master_intensity = 0.62f;
    s.panel_alpha      = 0.38f;
    s.plot_alpha       = 0.30f;
    s.toolbar_alpha    = 0.34f;
    s.glow_strength    = 0.68f;
    s.blur_enabled     = false;
    return s;
}

ThemeGlassSettings ThemeGlassSettings::dark_defaults()
{
    ThemeGlassSettings s;
    s.master_intensity = 0.42f;
    s.panel_alpha      = 0.66f;
    s.plot_alpha       = 0.82f;
    s.toolbar_alpha    = 0.60f;
    s.glow_strength    = 0.34f;
    s.blur_enabled     = false;
    return s;
}

ThemeGlassSettings ThemeGlassSettings::light_defaults()
{
    ThemeGlassSettings s;
    s.master_intensity = 0.56f;
    s.panel_alpha      = 0.62f;
    s.plot_alpha       = 0.88f;
    s.toolbar_alpha    = 0.58f;
    s.glow_strength    = 0.38f;
    s.blur_enabled     = false;
    return s;
}

// Redirectable singleton pointer.  When non-null, instance() returns this
// instead of the process-wide static fallback.  App sets/clears this pointer
// in init_runtime() / shutdown_runtime().
static ThemeManager* s_current_instance = nullptr;

// Per-thread override, set by claim_current() for an App created while
// another App already owns s_current_instance; instance() prefers it.
static thread_local ThemeManager* t_thread_instance = nullptr;

void ThemeManager::set_current(ThemeManager* tm)
{
    s_current_instance = tm;
}

void ThemeManager::claim_current(ThemeManager* tm)
{
    if (s_current_instance == nullptr || s_current_instance == tm)
        s_current_instance = tm;
    else
        t_thread_instance = tm;
}

void ThemeManager::release_current(ThemeManager* tm)
{
    if (t_thread_instance == tm)
        t_thread_instance = nullptr;
    else if (s_current_instance == tm)
        s_current_instance = nullptr;
}

void ThemeManager::ensure_initialized()
{
    if (themes_.empty())
    {
        initialize_default_themes();
        initialize_data_palettes();
        glass_settings_ = ThemeGlassSettings::night_defaults();
        set_theme("night");
    }
}

ThemeManager& ThemeManager::instance()
{
    if (t_thread_instance)
        return *t_thread_instance;   // initialised by its owning App
    assert(s_current_instance
           && "ThemeManager::instance() called before set_current(). "
              "Every entry point (App, agent, embed, Qt) must create a ThemeManager "
              "and call ThemeManager::set_current() before use.");

    // Lazily initialize the injected instance on first access.
    if (s_current_instance->themes_.empty())
    {
        s_current_instance->initialize_default_themes();
        s_current_instance->initialize_data_palettes();
        s_current_instance->glass_settings_ = ThemeGlassSettings::night_defaults();
        s_current_instance->set_theme("night");
    }
    return *s_current_instance;
}

void ThemeManager::register_theme(const std::string& name, Theme theme)
{
    theme.name    = name;
    themes_[name] = std::move(theme);
    if (!current_theme_)
    {
        set_theme(name);
    }
}

void ThemeManager::set_theme(const std::string& name)
{
    // A freshly constructed manager has no themes yet; register the built-ins first so a
    // startup request such as set_theme("dark") is honoured instead of silently ignored
    // (and later overridden by ensure_initialized()'s "night" fallback).
    ensure_initialized();
    auto it = themes_.find(name);
    if (it != themes_.end())
    {
        // A direct theme choice wins over any in-flight transition_to(): cancel it and drop
        // the interpolated display colours *before* anything is applied or notified, so
        // colors(), ImGui and listeners all see the new theme immediately and a later
        // update() cannot overwrite it with the old transition target.
        transitioning_        = false;
        display_colors_valid_ = false;

        SPECTRA_LOG_TRACE("theme", "Theme changed to '{}'", name);
        current_theme_name_ = name;
        current_theme_      = &it->second;
        switch (theme_kind(name))
        {
            case ThemeKind::Dark:
                last_dark_theme_ = name;
                break;
            case ThemeKind::Light:
                last_light_theme_ = name;
                break;
            case ThemeKind::HighContrast:
                break;
        }
        if (current_theme_)
            current_theme_->use_blur = glass_settings_.blur_enabled;
        ++theme_version_;
        apply_to_imgui();
        if (event_system_)
            event_system_->theme_changed().emit(spectra::ThemeChangedEvent{name});
        notify_public_theme_change();
    }
}

bool ThemeManager::push_export_theme(const std::string& name)
{
    ensure_initialized();
    if (export_override_.active)
        return false;
    auto it = themes_.find(name);
    if (it == themes_.end())
    {
        std::string lower(name);
        for (auto& ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        it = themes_.find(lower);
        if (it == themes_.end())
            return false;
    }
    export_override_       = {true,
                              current_theme_name_,
                              current_theme_,
                              transitioning_,
                              display_colors_valid_,
                              palette_transitioning_,
                              display_palette_valid_};
    current_theme_name_    = it->first;
    current_theme_         = &it->second;
    transitioning_         = false;
    display_colors_valid_  = false;
    palette_transitioning_ = false;
    display_palette_valid_ = false;
    ++theme_version_;
    return true;
}

void ThemeManager::pop_export_theme()
{
    if (!export_override_.active)
        return;
    current_theme_name_     = export_override_.theme_name;
    current_theme_          = export_override_.theme;
    transitioning_          = export_override_.transitioning;
    display_colors_valid_   = export_override_.display_colors_valid;
    palette_transitioning_  = export_override_.palette_transitioning;
    display_palette_valid_  = export_override_.display_palette_valid;
    export_override_.active = false;
    ++theme_version_;
}

ScopedExportTheme::ScopedExportTheme(ThemeManager* tm, const std::string& name) : tm_(tm)
{
    if (!tm_)
        return;
    // The CVD preview is a view setting: exports always use the real colours.
    saved_cvd_ = tm_->cvd_preview();
    tm_->set_cvd_preview(CVDType::None);
    if (name.empty())
        return;
    active_ = tm_->push_export_theme(name);
    if (!active_)
        SPECTRA_LOG_WARN("export",
                         "Unknown export theme '{}', using the active theme '{}'",
                         name,
                         tm_->current_theme_name());
}

bool ScopedExportTheme::needed_for(const ThemeManager* tm, const std::string& name)
{
    return tm && (!name.empty() || tm->cvd_preview() != CVDType::None);
}

ScopedExportTheme::~ScopedExportTheme()
{
    if (!tm_)
        return;
    if (active_)
        tm_->pop_export_theme();
    tm_->set_cvd_preview(saved_cvd_);
}

void ThemeManager::set_cvd_preview(CVDType type)
{
    cvd_preview_ = type;
}

Color ThemeManager::cvd_view_color(const Color& c) const
{
    return cvd_preview_ == CVDType::None ? c : simulate_cvd(c, cvd_preview_);
}

spectra::Color ThemeManager::cvd_view_color(const spectra::Color& c) const
{
    if (cvd_preview_ == CVDType::None)
        return c;
    const Color s = simulate_cvd(Color(c.r, c.g, c.b, c.a), cvd_preview_);
    return spectra::Color{s.r, s.g, s.b, s.a};
}

void ThemeManager::notify_public_theme_change()
{
    ThemeSnapshot snap{};
    fill_snapshot(snap);
    // Compare colors only: the trailing version counter bumps on every change,
    // including no-op re-applies of the same theme.
    constexpr size_t COLOR_BYTES = offsetof(ThemeSnapshot, version);
    if (last_notified_valid_ && std::memcmp(&snap, &last_notified_snapshot_, COLOR_BYTES) == 0)
        return;
    // Record before invoking so a callback that re-enters set_theme() with the
    // same theme terminates.
    last_notified_snapshot_ = snap;
    last_notified_valid_    = true;
    spectra::detail::invoke_theme_change_callback(snap);
}

ThemeGlassSettings ThemeManager::glass_defaults_for(const std::string& theme_name) const
{
    auto it = themes_.find(theme_name);
    if (it != themes_.end())
        return it->second.glass_defaults;
    return ThemeGlassSettings::night_defaults();
}

void ThemeManager::set_glass_settings(const ThemeGlassSettings& settings, bool apply)
{
    glass_settings_ = settings;
    glass_settings_.clamp();
    if (current_theme_)
        current_theme_->use_blur = glass_settings_.blur_enabled;
    if (apply)
    {
        ++theme_version_;
        apply_to_imgui();
        if (event_system_)
            event_system_->theme_changed().emit(spectra::ThemeChangedEvent{current_theme_name_});
    }
}

void ThemeManager::reset_glass_defaults()
{
    set_glass_settings(glass_defaults_for(current_theme_name_), true);
}

float ThemeManager::glass_surface_alpha(GlassSurface surface) const
{
    return glass_surface_alpha_value(glass_settings_, surface);
}

Color ThemeManager::glass_resolved_surface(Color base, GlassSurface surface) const
{
    return glass_resolved_surface_color(base, glass_settings_, surface);
}

Color ThemeManager::glass_resolved_plot_background() const
{
    const auto& c = colors();
    return ::spectra::ui::glass_resolved_plot_background(c.bg_canvas,
                                                         c.bg_primary,
                                                         glass_settings_);
}

float ThemeManager::effective_glow_intensity() const
{
    if (!current_theme_)
        return 0.0f;
    return glass_effective_glow_strength(glass_settings_, current_theme_->colors.glow_intensity);
}

const Theme& ThemeManager::current() const
{
    static Theme fallback;
    return current_theme_ ? *current_theme_ : fallback;
}

const ThemeColors& ThemeManager::colors() const
{
    if (display_colors_valid_)
        return display_colors_;
    return current().colors;
}

const std::string& ThemeManager::current_theme_name() const
{
    return current_theme_name_;
}

std::string ThemeManager::display_name(std::string_view theme_id) const
{
    auto it = themes_.find(std::string(theme_id));
    if (it != themes_.end() && !it->second.display_name.empty())
        return it->second.display_name;
    return theme_display_name(theme_id);
}

const Theme* ThemeManager::find_theme(std::string_view theme_id) const
{
    auto it = themes_.find(std::string(theme_id));
    return it != themes_.end() ? &it->second : nullptr;
}

std::vector<std::string> ThemeManager::available_themes() const
{
    std::vector<std::string> out;
    for (const std::string& id : builtin_theme_ids())
        if (themes_.count(id))
            out.push_back(id);
    std::vector<std::string> others;
    for (const auto& [id, theme] : themes_)
        if (std::find(out.begin(), out.end(), id) == out.end())
            others.push_back(id);
    std::sort(others.begin(), others.end());
    out.insert(out.end(), others.begin(), others.end());
    return out;
}

ThemeKind ThemeManager::theme_kind(std::string_view theme_id) const
{
    if (theme_id == "high_contrast")
        return ThemeKind::HighContrast;
    auto it = themes_.find(std::string(theme_id));
    if (it != themes_.end() && is_light_plot_background(it->second.colors))
        return ThemeKind::Light;
    return ThemeKind::Dark;
}

void ThemeManager::set_last_themes(const std::string& dark, const std::string& light)
{
    if (themes_.count(dark) && theme_kind(dark) == ThemeKind::Dark)
        last_dark_theme_ = dark;
    if (themes_.count(light) && theme_kind(light) == ThemeKind::Light)
        last_light_theme_ = light;
}

const std::string& ThemeManager::toggle_theme_target() const
{
    return theme_kind(current_theme_name_) == ThemeKind::Light ? last_dark_theme_
                                                               : last_light_theme_;
}

std::string theme_display_name(std::string_view theme_id)
{
    std::string out;
    out.reserve(theme_id.size());
    bool word_start = true;
    for (char ch : theme_id)
    {
        if (ch == '_' || ch == '-' || ch == ' ')
        {
            if (!out.empty() && out.back() != ' ')
                out.push_back(' ');
            word_start = true;
            continue;
        }
        const auto uch = static_cast<unsigned char>(ch);
        out.push_back(word_start ? static_cast<char>(std::toupper(uch)) : ch);
        word_start = false;
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

const Theme* ThemeManager::plot_surface_ink_theme(const FigureStyle& style) const
{
    if (!style.background_override)
        return nullptr;
    const ThemeColors& active  = colors();
    ThemeColors        surface = active;
    surface.bg_canvas = Color(style.background.r, style.background.g, style.background.b, 1.0f);
    const bool light  = is_light_plot_background(surface);
    if (light == is_light_plot_background(active))
        return nullptr;
    auto it = themes_.find(light ? "light" : "dark");
    return it != themes_.end() ? &it->second : nullptr;
}

ThemeColors ThemeManager::plot_surface_colors(const FigureStyle& style) const
{
    ThemeColors out = colors();
    if (!style.background_override)
        return out;
    out.bg_canvas =
        Color(style.background.r, style.background.g, style.background.b, style.background.a);
    if (const Theme* ink = plot_surface_ink_theme(style))
    {
        // Everything drawn on (or floating over) the plot surface.
        const ThemeColors& src = ink->colors;
        out.text_primary       = src.text_primary;
        out.text_secondary     = src.text_secondary;
        out.text_tertiary      = src.text_tertiary;
        out.border_default     = src.border_default;
        out.border_subtle      = src.border_subtle;
        out.border_strong      = src.border_strong;
        out.grid_major         = src.grid_major;
        out.grid_minor         = src.grid_minor;
        out.grid_line          = src.grid_line;
        out.axis_line          = src.axis_line;
        out.tick_label         = src.tick_label;
        out.crosshair          = src.crosshair;
        out.tooltip_bg         = src.tooltip_bg;
        out.tooltip_border     = src.tooltip_border;
        out.bg_elevated        = src.bg_elevated;
        out.annotation_bg      = src.annotation_bg;
    }
    return out;
}

const DataPalette& ThemeManager::plot_surface_data_palette(const FigureStyle& style) const
{
    // A figure palette (FigureStyle::palette, e.g. from a plot style) wins over
    // the app selection; "default" is the same as empty.
    if (!style.palette.empty() && style.palette != "default")
    {
        auto it = data_palettes_.find(style.palette);
        if (it != data_palettes_.end() && !it->second.colors.empty())
            return it->second;
    }
    // Only "default" follows the theme; an explicitly chosen palette (and a
    // palette transition in progress) is kept as selected.
    if (current_data_palette_name_ == "default" && !display_palette_valid_)
        if (const Theme* ink = plot_surface_ink_theme(style);
            ink && !ink->data_palette.colors.empty())
            return ink->data_palette;
    return current_data_palette();
}

DataPalette ThemeManager::displayed_data_palette(const std::string& name) const
{
    const DataPalette& src    = name.empty() ? current_data_palette() : resolve_data_palette(name);
    const ThemeColors& tc     = colors();
    const Color&       canvas = tc.bg_canvas;
    auto&              cache  = displayed_palette_cache_;
    if (cache.valid && cache.canvas == canvas && cache.ink == tc.text_primary
        && cache.sequential == src.sequential && cache.src == src.colors
        && cache.result.name == src.name)
        return cache.result;
    cache.src        = src.colors;
    cache.sequential = src.sequential;
    cache.canvas     = canvas;
    cache.ink        = tc.text_primary;
    cache.result = visible_data_palette(src, spectra::Color(canvas.r, canvas.g, canvas.b, 1.0f));
    // Final draw step, as the renderer applies it to every series colour: pure
    // black / white ink slots left by visible_data_palette() are drawn in the
    // theme foreground, so the swatch shows that, not the raw ink value.
    for (auto& c : cache.result.colors)
        c = adapt_series_color_to_theme(c, tc);
    cache.valid = true;
    return cache.result;
}

void ThemeManager::set_data_palette(const std::string& palette_name)
{
    auto it = data_palettes_.find(palette_name);
    if (it != data_palettes_.end())
    {
        // The selection is global: it does not overwrite the theme's own
        // default palette, so "default" keeps following the active theme.
        current_data_palette_name_ = palette_name;
        display_palette_valid_     = false;
        palette_transitioning_     = false;
    }
}

const DataPalette& ThemeManager::resolve_data_palette(const std::string& name) const
{
    static const DataPalette fallback;
    // "default" means "the active theme's default palette" (dark themes use
    // the vivid palette, the light theme a darker Tableau-style one).
    if (name == "default" && current_theme_ && !current_theme_->data_palette.colors.empty())
        return current_theme_->data_palette;
    auto it = data_palettes_.find(name);
    if (it != data_palettes_.end())
        return it->second;
    if (current_theme_ && !current_theme_->data_palette.colors.empty())
        return current_theme_->data_palette;
    return fallback;
}

void ThemeManager::register_data_palette(const std::string& name, DataPalette palette)
{
    palette.name         = name;
    data_palettes_[name] = std::move(palette);
    palette_names_dirty_ = true;
}

const DataPalette& ThemeManager::current_data_palette() const
{
    if (display_palette_valid_)
        return display_palette_;
    return resolve_data_palette(current_data_palette_name_);
}

const DataPalette& ThemeManager::get_data_palette(const std::string& name) const
{
    static DataPalette fallback;
    auto               it = data_palettes_.find(name);
    if (it != data_palettes_.end())
        return it->second;
    return fallback;
}

const std::vector<std::string>& ThemeManager::available_data_palettes() const
{
    if (palette_names_dirty_)
    {
        palette_names_cache_.clear();
        for (const auto& pair : data_palettes_)
        {
            palette_names_cache_.push_back(pair.first);
        }
        std::sort(palette_names_cache_.begin(), palette_names_cache_.end());
        palette_names_dirty_ = false;
    }
    return palette_names_cache_;
}

void ThemeManager::transition_palette(const std::string& palette_name, float duration_sec)
{
    auto it = data_palettes_.find(palette_name);
    if (it == data_palettes_.end())
        return;
    if (duration_sec <= 0.0f)
    {
        set_data_palette(palette_name);
        return;
    }

    const auto& current_pal         = current_data_palette();
    const auto& target_pal          = resolve_data_palette(palette_name);
    palette_start_colors_           = current_pal.colors;
    palette_target_colors_          = target_pal.colors;
    palette_transition_target_name_ = palette_name;
    palette_transition_time_        = 0.0f;
    palette_transition_duration_    = duration_sec;
    palette_transitioning_          = true;

    // Initialize display palette from target metadata
    display_palette_        = target_pal;
    display_palette_.colors = palette_start_colors_;
    display_palette_valid_  = true;
}

bool ThemeManager::is_palette_transitioning() const
{
    return palette_transitioning_;
}

void ThemeManager::apply_to_imgui()
{
    if (!styles_imgui_ || !current_theme_ || ImGui::GetCurrentContext() == nullptr)
        return;

    auto& style = ImGui::GetStyle();
    // Start every application from ImGui's unscaled default sizes (colours are
    // all overwritten below) so the UI scale applied at the end never compounds.
    {
        ImGuiStyle fresh;
        std::memcpy(fresh.Colors, style.Colors, sizeof(style.Colors));
        style = fresh;
    }
    // Effective colours: mid-transition this is the interpolated palette, so ImGui chrome
    // animates in step with the plot colours instead of jumping at the end.
    const ThemeColors& colors = this->colors();

    // ── Modern 2026 styling ───────────────────────────────────────────────────────
    style.AntiAliasedLines       = true;
    style.AntiAliasedFill        = true;
    style.AntiAliasedLinesUseTex = true;

    const bool is_hc = (current_theme_->name == "high_contrast");

    // Window styling — r12 for panels/containers, generous padding
    style.WindowPadding    = ImVec2(tokens::SPACE_5, tokens::SPACE_4);
    style.WindowRounding   = tokens::RADIUS_LG;
    style.WindowBorderSize = is_hc ? 1.0f : 0.0f;
    style.WindowMinSize    = ImVec2(32, 32);
    style.WindowTitleAlign = ImVec2(0.5f, 0.5f);

    // Frame styling — visible 1px border so inputs/buttons/checkboxes meet WCAG 1.4.11
    style.FramePadding    = ImVec2(tokens::SPACE_3, tokens::SPACE_2 + 2.0f);
    style.FrameRounding   = tokens::RADIUS_MD;
    style.FrameBorderSize = 1.0f;

    // Item spacing — generous breathing room (non-ImGui-default)
    style.ItemSpacing      = ImVec2(tokens::SPACE_3, tokens::SPACE_3);
    style.ItemInnerSpacing = ImVec2(tokens::SPACE_2 + 2.0f, tokens::SPACE_2);
    style.CellPadding      = ImVec2(tokens::ROW_PADDING_H, tokens::ROW_PADDING_V + 2.0f);

    // Indent and separator
    style.IndentSpacing           = tokens::SPACE_6;
    style.SeparatorTextBorderSize = 0.5f;
    style.SeparatorTextAlign      = ImVec2(0.5f, 0.5f);
    style.SeparatorTextPadding    = ImVec2(tokens::SPACE_6, tokens::SPACE_2);

    // Scrollbar — accessible grab target width and visible contrast
    style.ScrollbarSize     = 10.0f;
    style.ScrollbarRounding = tokens::RADIUS_PILL;

    // Grab — rounded slider handles
    style.GrabMinSize  = tokens::SPACE_4;
    style.GrabRounding = tokens::RADIUS_PILL;

    // Tab — r8 for dock tabs; taller hit target and visible separators
    style.TabRounding                      = tokens::TAB_BAR_RADIUS;
    style.TabBorderSize                    = is_hc ? 1.0f : 0.0f;
    style.TabBarBorderSize                 = 1.0f;
    style.TabBarOverlineSize               = tokens::TAB_BAR_UNDERLINE_HEIGHT;
    style.TabCloseButtonMinWidthSelected   = tokens::TAB_BAR_CLOSE_BTN_SIZE + 4.0f;
    style.TabCloseButtonMinWidthUnselected = tokens::TAB_BAR_CLOSE_BTN_SIZE;
    style.DockingSeparatorSize             = 2.0f;
    style.DockingNodeHasCloseButton        = false;   // the tabs have their own
    style.WindowMenuButtonPosition         = ImGuiDir_None;

    // Popup / tooltip — r12 for premium floating surfaces
    style.PopupRounding   = tokens::RADIUS_LG;
    style.PopupBorderSize = 1.0f;

    // Child window
    style.ChildRounding   = tokens::RADIUS_MD;
    style.ChildBorderSize = 0.0f;

    // Button
    style.ButtonTextAlign     = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.0f);

    // Tooltip — modern, fast-appearing
    style.HoverStationaryDelay = 0.25f;
    style.HoverDelayShort      = 0.12f;
    style.HoverDelayNormal     = 0.35f;

    // Display safe area padding
    style.DisplaySafeAreaPadding = ImVec2(0.0f, 0.0f);

    // Apply colors
    ImVec4* imgui_colors = style.Colors;

    const bool do_lin = current_theme_->linearize_colors;
    auto       lin    = [do_lin](const Color& c, float alpha_override = -1.0f) -> ImVec4
    {
        float a = alpha_override >= 0.0f ? alpha_override : c.a;
        if (do_lin)
        {
            Color l = c.to_linear();
            return {l.r, l.g, l.b, a};
        }
        return {c.r, c.g, c.b, a};
    };

    Color menu_bar_bg   = colors.bg_primary.lerp(colors.bg_secondary, 0.28f);
    Color frame_hover   = colors.input_bg.lerp(colors.accent, 0.10f);
    Color frame_active  = colors.input_bg.lerp(colors.accent, 0.20f);
    Color button_hover  = colors.bg_tertiary.lerp(colors.accent, 0.16f);
    Color button_active = colors.bg_tertiary.lerp(colors.accent, 0.28f);
    Color header_bg     = colors.bg_secondary.lerp(colors.bg_tertiary, 0.72f);
    Color header_hover  = colors.bg_tertiary.lerp(colors.accent, 0.14f);
    Color header_active = colors.bg_tertiary.lerp(colors.accent, 0.24f);
    Color tab_idle      = colors.bg_secondary.lerp(colors.bg_tertiary, 0.50f);
    Color tab_hover    = is_hc ? colors.bg_elevated : colors.bg_tertiary.lerp(colors.accent, 0.22f);
    Color tab_selected = is_hc ? colors.bg_elevated : colors.bg_tertiary.lerp(colors.accent, 0.36f);

    const Color panel_resolved = glass_resolved_surface(colors.bg_secondary, GlassSurface::Panel);
    current_theme_->opacity_panel = std::max(panel_resolved.a, 0.5f);

    // Window and background.  ImGui windows (Topics, Log Browser, ROS panels,
    // dialogs, menus, popups) float over the plot canvas, so their backgrounds are
    // always fully opaque: a glass alpha here let the curves show through the
    // panel text.  The glass translucency applies only to the shell zones that
    // draw_glass_rect() paints behind the layout (rail, toolbar, sidebars).
    imgui_colors[ImGuiCol_WindowBg]     = lin(panel_resolved, 1.0f);
    imgui_colors[ImGuiCol_ChildBg]      = ImVec4(0, 0, 0, 0);   // Transparent — inherits parent
    imgui_colors[ImGuiCol_PopupBg]      = lin(colors.tooltip_bg, 1.0f);
    imgui_colors[ImGuiCol_Border]       = lin(colors.border_default);
    imgui_colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0.15f);   // Subtle depth shadow

    // Text
    imgui_colors[ImGuiCol_Text]            = lin(colors.text_primary, 1.0f);
    imgui_colors[ImGuiCol_TextDisabled]    = lin(colors.text_tertiary, 1.0f);
    imgui_colors[ImGuiCol_TextLink]        = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_TextSelectedBg]  = lin(colors.accent, 0.35f);
    imgui_colors[ImGuiCol_InputTextCursor] = lin(colors.text_primary, 1.0f);

    // Frame backgrounds — use input_bg token with visible hover lift
    imgui_colors[ImGuiCol_FrameBg]        = lin(colors.input_bg, 1.0f);
    imgui_colors[ImGuiCol_FrameBgHovered] = lin(frame_hover, 1.0f);
    imgui_colors[ImGuiCol_FrameBgActive]  = lin(frame_active, 1.0f);

    // Titles
    imgui_colors[ImGuiCol_TitleBg] = lin(colors.bg_secondary, 1.0f);
    imgui_colors[ImGuiCol_TitleBgActive] =
        lin(colors.bg_secondary.lerp(colors.bg_elevated, 0.55f), 1.0f);
    imgui_colors[ImGuiCol_TitleBgCollapsed] = lin(colors.bg_tertiary, 1.0f);

    // Menu
    imgui_colors[ImGuiCol_MenuBarBg] = lin(menu_bar_bg, 1.0f);

    // Scrollbar — themed track + thumb
    imgui_colors[ImGuiCol_ScrollbarBg]          = lin(colors.scrollbar_track);
    imgui_colors[ImGuiCol_ScrollbarGrab]        = lin(colors.scrollbar_thumb);
    imgui_colors[ImGuiCol_ScrollbarGrabHovered] = lin(colors.text_secondary, 1.0f);
    imgui_colors[ImGuiCol_ScrollbarGrabActive]  = lin(colors.accent, 1.0f);

    // Check mark and slider handles
    imgui_colors[ImGuiCol_CheckMark]        = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_SliderGrab]       = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_SliderGrabActive] = lin(colors.accent_hover, 1.0f);

    // Buttons — clear state progression: rest → hover → press
    imgui_colors[ImGuiCol_Button]        = lin(colors.bg_tertiary, 0.92f);
    imgui_colors[ImGuiCol_ButtonHovered] = lin(button_hover, 0.98f);
    imgui_colors[ImGuiCol_ButtonActive]  = lin(button_active, 1.0f);

    // Header — visible hover/active for interaction affordance
    imgui_colors[ImGuiCol_Header]        = lin(header_bg, 0.92f);
    imgui_colors[ImGuiCol_HeaderHovered] = lin(header_hover, 0.96f);
    imgui_colors[ImGuiCol_HeaderActive]  = lin(header_active, 1.0f);

    // Separator — hairline dividers
    imgui_colors[ImGuiCol_Separator]        = lin(colors.border_subtle);
    imgui_colors[ImGuiCol_SeparatorHovered] = lin(colors.border_default);
    imgui_colors[ImGuiCol_SeparatorActive]  = lin(colors.accent, 1.0f);

    // Resize grip: shown under the pointer.  The edges resize too.
    imgui_colors[ImGuiCol_ResizeGrip]        = lin(colors.border_default, 0.0f);
    imgui_colors[ImGuiCol_ResizeGripHovered] = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_ResizeGripActive]  = lin(colors.accent, 1.0f);

    // Tabs — clear active tab with strong contrast, visible hover lift
    imgui_colors[ImGuiCol_Tab]                       = lin(tab_idle, 0.90f);
    imgui_colors[ImGuiCol_TabHovered]                = lin(tab_hover, 0.95f);
    imgui_colors[ImGuiCol_TabSelected]               = lin(tab_selected, 1.0f);
    imgui_colors[ImGuiCol_TabDimmed]                 = lin(colors.bg_secondary, 0.55f);
    imgui_colors[ImGuiCol_TabDimmedSelected]         = lin(tab_selected, 0.82f);
    imgui_colors[ImGuiCol_TabSelectedOverline]       = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_TabDimmedSelectedOverline] = lin(colors.accent, 0.0f);
    imgui_colors[ImGuiCol_UnsavedMarker]             = lin(colors.text_primary, 1.0f);

    // Plot lines (for ImGui plot widgets)
    imgui_colors[ImGuiCol_PlotLines]            = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_PlotLinesHovered]     = lin(colors.accent_hover, 1.0f);
    imgui_colors[ImGuiCol_PlotHistogram]        = lin(colors.accent, 1.0f);
    imgui_colors[ImGuiCol_PlotHistogramHovered] = lin(colors.accent_hover, 1.0f);

    // Table headers
    imgui_colors[ImGuiCol_TableHeaderBg]     = lin(colors.bg_tertiary, 1.0f);
    imgui_colors[ImGuiCol_TableBorderStrong] = lin(colors.border_default, 1.0f);
    imgui_colors[ImGuiCol_TableBorderLight]  = lin(colors.border_subtle, 1.0f);
    imgui_colors[ImGuiCol_TableRowBg]        = ImVec4(0, 0, 0, 0);
    imgui_colors[ImGuiCol_TableRowBgAlt]     = lin(colors.bg_tertiary, 0.5f);
    imgui_colors[ImGuiCol_TreeLines]         = lin(colors.border_default);

    // Drag and drop — muted accent, not shouty
    imgui_colors[ImGuiCol_DragDropTarget]   = lin(colors.accent, 0.7f);
    imgui_colors[ImGuiCol_DragDropTargetBg] = ImVec4(0, 0, 0, 0);
    imgui_colors[ImGuiCol_DockingPreview]   = lin(colors.accent, 0.45f);
    imgui_colors[ImGuiCol_DockingEmptyBg]   = lin(colors.bg_primary, 1.0f);

    // Navigation — strong focus indicators for keyboard navigation
    imgui_colors[ImGuiCol_NavHighlight]          = lin(colors.focus_ring, 0.80f);
    imgui_colors[ImGuiCol_NavWindowingHighlight] = lin(colors.accent, 0.75f);
    imgui_colors[ImGuiCol_NavWindowingDimBg]     = ImVec4(0, 0, 0, 0.40f);

    // Modal
    imgui_colors[ImGuiCol_ModalWindowDimBg] = lin(modal_dim_color(colors));

    // App UI scale (Settings -> Appearance): paddings, roundings, spacings and
    // the font size; overlays read FontScaleMain as their ui_scale.
    const float scale = ui_scale();
    if (scale != 1.0f)
        style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
}

float ThemeManager::ui_scale() const
{
    // A headless export has no window, whatever context is current.
    if (!styles_imgui_ || ImGui::GetCurrentContext() == nullptr)
        return ui_scale_;
    const auto* display = static_cast<const float*>(ImGui::GetIO().UserData);
    return display ? ui_scale_ * *display : ui_scale_;
}

void ThemeManager::set_display_scale(ImGuiContext& context, const float* scale)
{
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(&context);
    ImGui::GetIO().UserData = const_cast<float*>(scale);
    ImGui::SetCurrentContext(previous);
}

float ThemeManager::clamp_ui_scale(float scale)
{
    if (!std::isfinite(scale))
        return 1.0f;
    return std::clamp(scale, UI_SCALE_MIN, UI_SCALE_MAX);
}

void ThemeManager::set_ui_scale(float scale)
{
    const float s = clamp_ui_scale(scale);
    if (s == ui_scale_)
        return;
    ui_scale_ = s;
    apply_to_imgui();   // current ImGui context; others resync in new_frame()
}

void ThemeManager::transition_to(const std::string& name, float duration_sec)
{
    auto it = themes_.find(name);
    if (it != themes_.end() && (current_theme_ != nullptr))
    {
        transitioning_           = true;
        transition_time_         = 0.0f;
        transition_duration_     = duration_sec;
        transition_start_colors_ = colors();   // Use display colors (may already be mid-transition)
        transition_target_colors_ = it->second.colors;
        transition_target_name_   = name;
        display_colors_valid_     = true;
        display_colors_           = transition_start_colors_;
    }
}

void ThemeManager::update(float dt)
{
    // Update theme transition
    if (transitioning_)
    {
        transition_time_ += dt;
        float t = std::min(transition_time_ / transition_duration_, 1.0f);

        // Use ease-in-out curve
        t = t < 0.5f ? 2.0f * t * t : -1.0f + (4.0f - 2.0f * t) * t;

        display_colors_ =
            interpolate_colors(transition_start_colors_, transition_target_colors_, t);
        display_colors_valid_ = true;
        ++theme_version_;
        apply_to_imgui();

        if (transition_time_ >= transition_duration_)
        {
            transitioning_        = false;
            display_colors_valid_ = false;
            // Switch to target theme (stored data is pristine)
            set_theme(transition_target_name_);
        }
    }

    // Update palette transition
    if (palette_transitioning_)
    {
        palette_transition_time_ += dt;
        float t = std::min(palette_transition_time_ / palette_transition_duration_, 1.0f);
        t       = t < 0.5f ? 2.0f * t * t : -1.0f + (4.0f - 2.0f * t) * t;

        // Interpolate palette colors
        size_t count = std::min(palette_start_colors_.size(), palette_target_colors_.size());
        display_palette_.colors.resize(
            std::max(palette_start_colors_.size(), palette_target_colors_.size()));
        for (size_t i = 0; i < count; ++i)
        {
            display_palette_.colors[i] =
                palette_start_colors_[i].lerp(palette_target_colors_[i], t);
        }
        // Colors beyond the shorter palette fade in/out
        for (size_t i = count; i < palette_target_colors_.size(); ++i)
        {
            display_palette_.colors[i] = palette_target_colors_[i].with_alpha(t);
        }
        display_palette_valid_ = true;

        if (palette_transition_time_ >= palette_transition_duration_)
        {
            palette_transitioning_ = false;
            display_palette_valid_ = false;
            set_data_palette(palette_transition_target_name_);
        }
    }
}

bool ThemeManager::is_transitioning() const
{
    return transitioning_;
}

Color ThemeManager::get_color(const std::string& color_name) const
{
    // Simple color name lookup for convenience
    if (!current_theme_)
        return {};

    const auto& c = current_theme_->colors;
    if (color_name == "accent")
        return c.accent;
    if (color_name == "accent_hover")
        return c.accent_hover;
    if (color_name == "text_primary")
        return c.text_primary;
    if (color_name == "text_secondary")
        return c.text_secondary;
    if (color_name == "bg_canvas")
        return c.bg_canvas;
    if (color_name == "bg_primary")
        return c.bg_primary;
    if (color_name == "bg_secondary")
        return c.bg_secondary;
    if (color_name == "bg_tertiary")
        return c.bg_tertiary;
    if (color_name == "border_default")
        return c.border_default;
    if (color_name == "border_subtle")
        return c.border_subtle;
    if (color_name == "success")
        return c.success;
    if (color_name == "warning")
        return c.warning;
    if (color_name == "error")
        return c.error;
    if (color_name == "info")
        return c.info;
    if (color_name == "critical")
        return c.critical;
    if (color_name == "grid_major")
        return c.grid_major;
    if (color_name == "grid_minor")
        return c.grid_minor;
    if (color_name == "grid_line")
        return c.grid_line;
    if (color_name == "focus_ring")
        return c.focus_ring;
    if (color_name == "accent_glow")
        return c.accent_glow;

    return {};   // Return transparent if not found
}

Color ThemeManager::lerp_color(const std::string& color_name, const Color& target, float t) const
{
    return get_color(color_name).lerp(target, t);
}

// ─── JSON helpers (minimal, no external deps) ────────────────────────────────

namespace
{

std::string color_to_json(const Color& c)
{
    return std::format("[{:.6f}, {:.6f}, {:.6f}, {:.6f}]", c.r, c.g, c.b, c.a);
}

std::string escape_json_string(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 2);
    out += '"';
    for (char ch : s)
    {
        if (ch == '"')
            out += "\\\"";
        else if (ch == '\\')
            out += "\\\\";
        else if (ch == '\n')
            out += "\\n";
        else
            out += ch;
    }
    out += '"';
    return out;
}

std::string theme_colors_to_json(const ThemeColors& c, int indent = 4)
{
    std::string        pad(indent, ' ');
    std::ostringstream os;
    os << "{\n";
#define TC_FIELD(name) \
    os << pad << "  " << escape_json_string(#name) << ": " << color_to_json(c.name)
    TC_FIELD(bg_canvas) << ",\n";
    TC_FIELD(bg_primary) << ",\n";
    TC_FIELD(bg_secondary) << ",\n";
    TC_FIELD(bg_tertiary) << ",\n";
    TC_FIELD(bg_elevated) << ",\n";
    TC_FIELD(bg_overlay) << ",\n";
    TC_FIELD(text_primary) << ",\n";
    TC_FIELD(text_secondary) << ",\n";
    TC_FIELD(text_tertiary) << ",\n";
    TC_FIELD(text_inverse) << ",\n";
    TC_FIELD(border_default) << ",\n";
    TC_FIELD(border_subtle) << ",\n";
    TC_FIELD(border_strong) << ",\n";
    TC_FIELD(accent) << ",\n";
    TC_FIELD(accent_hover) << ",\n";
    TC_FIELD(accent_muted) << ",\n";
    TC_FIELD(accent_subtle) << ",\n";
    TC_FIELD(success) << ",\n";
    TC_FIELD(warning) << ",\n";
    TC_FIELD(error) << ",\n";
    TC_FIELD(info) << ",\n";
    TC_FIELD(critical) << ",\n";
    TC_FIELD(grid_major) << ",\n";
    TC_FIELD(grid_minor) << ",\n";
    TC_FIELD(grid_line) << ",\n";
    TC_FIELD(axis_line) << ",\n";
    TC_FIELD(tick_label) << ",\n";
    TC_FIELD(crosshair) << ",\n";
    TC_FIELD(selection_fill) << ",\n";
    TC_FIELD(selection_border) << ",\n";
    TC_FIELD(tooltip_bg) << ",\n";
    TC_FIELD(tooltip_border) << ",\n";
    TC_FIELD(accent_glow) << ",\n";
    TC_FIELD(focus_ring) << ",\n";
    TC_FIELD(scrollbar_thumb) << ",\n";
    TC_FIELD(scrollbar_track) << ",\n";
    TC_FIELD(section_header_bg) << ",\n";
    TC_FIELD(input_bg) << ",\n";
    TC_FIELD(hover_highlight) << ",\n";
    TC_FIELD(annotation_bg) << ",\n";
    TC_FIELD(roi_fill) << ",\n";
    TC_FIELD(roi_border) << "\n";
#undef TC_FIELD
    os << pad << "  " << escape_json_string("glow_intensity") << ": " << c.glow_intensity << "\n";
    os << pad << "}";
    return os.str();
}

std::string extract_string_value(const std::string& s, size_t pos)
{
    size_t q1 = s.find('"', pos);
    if (q1 == std::string::npos)
        return "";
    size_t q2 = s.find('"', q1 + 1);
    if (q2 == std::string::npos)
        return "";
    return s.substr(q1 + 1, q2 - q1 - 1);
}

// Index one past the bracket that closes the '{' or '[' at `open`, skipping
// string literals; npos when unbalanced.
size_t json_block_end(const std::string& s, size_t open)
{
    if (open >= s.size())
        return std::string::npos;
    int  depth     = 0;
    bool in_string = false;
    for (size_t i = open; i < s.size(); ++i)
    {
        const char c = s[i];
        if (in_string)
        {
            if (c == '\\')
                ++i;
            else if (c == '"')
                in_string = false;
            continue;
        }
        if (c == '"')
            in_string = true;
        else if (c == '{' || c == '[')
            ++depth;
        else if (c == '}' || c == ']')
        {
            if (--depth == 0)
                return i + 1;
        }
    }
    return std::string::npos;
}

// The value of key token `key` (found with json_find_key) when it is an object
// or array: the bracketed text, or "" when absent or of another type.
std::string json_block_value(const std::string& json, const char* key, char open_ch)
{
    const size_t k = json_find_key(json, key);
    if (k == std::string::npos)
        return {};
    size_t p = json.find(':', k + std::strlen(key) + 2);
    if (p == std::string::npos)
        return {};
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p])))
        ++p;
    if (p >= json.size() || json[p] != open_ch)
        return {};
    const size_t end = json_block_end(json, p);
    if (end == std::string::npos)
        return {};
    return json.substr(p, end - p);
}

// String value of key token `key`, unescaping \" and \; "" when absent.
std::string json_string_value(const std::string& json, const char* key)
{
    const size_t k = json_find_key(json, key);
    if (k == std::string::npos)
        return {};
    size_t p = json.find(':', k + std::strlen(key) + 2);
    if (p == std::string::npos)
        return {};
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p])))
        ++p;
    if (p >= json.size() || json[p] != '"')
        return {};
    std::string out;
    for (++p; p < json.size() && json[p] != '"'; ++p)
    {
        if (json[p] == '\\' && p + 1 < json.size())
        {
            ++p;
            out += json[p] == 'n' ? '\n' : json[p];
            continue;
        }
        out += json[p];
    }
    return out;
}

// Boolean value of key token `key`; `fallback` when absent or not a bool.
bool json_bool_value(const std::string& json, const char* key, bool fallback)
{
    const size_t k = json_find_key(json, key);
    if (k == std::string::npos)
        return fallback;
    size_t p = json.find(':', k + std::strlen(key) + 2);
    if (p == std::string::npos)
        return fallback;
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p])))
        ++p;
    if (json.compare(p, 4, "true") == 0)
        return true;
    if (json.compare(p, 5, "false") == 0)
        return false;
    return fallback;
}

// "#rgb", "#rrggbb" or "#rrggbbaa" -> colour; false when malformed.
bool parse_hex_color(std::string_view text, Color& out)
{
    if (text.empty() || text[0] != '#')
        return false;
    text.remove_prefix(1);
    std::string digits(text);
    if (digits.size() == 3)
        digits = {digits[0], digits[0], digits[1], digits[1], digits[2], digits[2]};
    if (digits.size() != 6 && digits.size() != 8)
        return false;
    for (char ch : digits)
        if (!std::isxdigit(static_cast<unsigned char>(ch)))
            return false;
    auto byte = [&](size_t i)
    { return static_cast<float>(std::stoul(digits.substr(i, 2), nullptr, 16)) / 255.0f; };
    out = Color(byte(0), byte(2), byte(4), digits.size() == 8 ? byte(6) : 1.0f);
    return true;
}

// Colours of a JSON array of [r, g, b(, a)] float arrays and/or "#hex" strings.
// Returns false (with *error) on the first malformed entry.
bool parse_color_list(const std::string& arr, std::vector<Color>& out, std::string* error)
{
    out.clear();
    size_t p = 1;   // past '['
    while (p < arr.size())
    {
        const char c = arr[p];
        if (c == '[')
        {
            const size_t end = json_block_end(arr, p);
            if (end == std::string::npos)
                break;
            float       v[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            int         n    = 0;
            const char* cur  = arr.c_str() + p + 1;
            const char* stop = arr.c_str() + end - 1;
            while (cur < stop && n < 4)
            {
                while (cur < stop && (*cur == ' ' || *cur == ',' || *cur == '\n' || *cur == '\t'))
                    ++cur;
                if (cur >= stop)
                    break;
                char*       num_end = nullptr;
                const float value   = std::strtof(cur, &num_end);
                if (num_end == cur)
                    break;
                v[n++] = value;
                cur    = num_end;
            }
            if (n < 3)
            {
                if (error)
                    *error = "color " + std::to_string(out.size() + 1) + " needs 3 or 4 numbers";
                return false;
            }
            for (float& ch : v)
                ch = std::clamp(std::isfinite(ch) ? ch : 0.0f, 0.0f, 1.0f);
            out.emplace_back(v[0], v[1], v[2], v[3]);
            p = end;
            continue;
        }
        if (c == '"')
        {
            const size_t q = arr.find('"', p + 1);
            if (q == std::string::npos)
                break;
            Color col;
            if (!parse_hex_color(std::string_view(arr).substr(p + 1, q - p - 1), col))
            {
                if (error)
                    *error = "color " + std::to_string(out.size() + 1) + " is not #rrggbb";
                return false;
            }
            out.push_back(col);
            p = q + 1;
            continue;
        }
        ++p;
    }
    return true;
}

// The colours of a theme file by key.
struct ColorField
{
    std::string_view key;
    Color ThemeColors::*field;
};
constexpr ColorField k_color_fields[] = {
    {"bg_canvas", &ThemeColors::bg_canvas},
    {"bg_primary", &ThemeColors::bg_primary},
    {"bg_secondary", &ThemeColors::bg_secondary},
    {"bg_tertiary", &ThemeColors::bg_tertiary},
    {"bg_elevated", &ThemeColors::bg_elevated},
    {"bg_overlay", &ThemeColors::bg_overlay},
    {"text_primary", &ThemeColors::text_primary},
    {"text_secondary", &ThemeColors::text_secondary},
    {"text_tertiary", &ThemeColors::text_tertiary},
    {"text_inverse", &ThemeColors::text_inverse},
    {"border_default", &ThemeColors::border_default},
    {"border_subtle", &ThemeColors::border_subtle},
    {"border_strong", &ThemeColors::border_strong},
    {"accent", &ThemeColors::accent},
    {"accent_hover", &ThemeColors::accent_hover},
    {"accent_muted", &ThemeColors::accent_muted},
    {"accent_subtle", &ThemeColors::accent_subtle},
    {"success", &ThemeColors::success},
    {"warning", &ThemeColors::warning},
    {"error", &ThemeColors::error},
    {"info", &ThemeColors::info},
    {"critical", &ThemeColors::critical},
    {"grid_major", &ThemeColors::grid_major},
    {"grid_minor", &ThemeColors::grid_minor},
    {"grid_line", &ThemeColors::grid_line},
    {"axis_line", &ThemeColors::axis_line},
    {"tick_label", &ThemeColors::tick_label},
    {"crosshair", &ThemeColors::crosshair},
    {"selection_fill", &ThemeColors::selection_fill},
    {"selection_border", &ThemeColors::selection_border},
    {"tooltip_bg", &ThemeColors::tooltip_bg},
    {"tooltip_border", &ThemeColors::tooltip_border},
    {"accent_glow", &ThemeColors::accent_glow},
    {"focus_ring", &ThemeColors::focus_ring},
    {"scrollbar_thumb", &ThemeColors::scrollbar_thumb},
    {"scrollbar_track", &ThemeColors::scrollbar_track},
    {"section_header_bg", &ThemeColors::section_header_bg},
    {"input_bg", &ThemeColors::input_bg},
    {"hover_highlight", &ThemeColors::hover_highlight},
    {"annotation_bg", &ThemeColors::annotation_bg},
    {"roi_fill", &ThemeColors::roi_fill},
    {"roi_border", &ThemeColors::roi_border},
};

// Overwrites the colours that the "colors" object of a theme file has, each [r, g, b(, a)] or
// "#rrggbb".  Keys that are unknown or no colour are named in `problems`.
void parse_theme_colors_from_json(const std::string& json, ThemeColors& out, std::string& problems)
{
    const auto problem = [&problems](const std::string& key, const char* what)
    { problems += (problems.empty() ? "" : ", ") + ("\"" + key + "\" ") + what; };

    bool   has_error = false, has_critical = false;
    size_t p = 1;   // past '{'
    while ((p = json.find('"', p)) != std::string::npos)
    {
        const size_t key_end = json.find('"', p + 1);
        if (key_end == std::string::npos)
            break;
        const std::string key   = json.substr(p + 1, key_end - p - 1);
        size_t            value = json.find(':', key_end);
        if (value == std::string::npos)
            break;
        value = json.find_first_not_of(" \t\r\n", value + 1);
        if (value == std::string::npos)
            break;
        size_t end = std::string::npos;
        if (json[value] == '[' || json[value] == '{')
            end = json_block_end(json, value);
        else if (json[value] == '"')
            end = json.find('"', value + 1) + 1;   // npos + 1 is 0: caught below
        else
            end = json.find_first_of(",}", value);
        if (end == std::string::npos || end <= value)
        {
            problem(key, "has no end");
            break;
        }
        const std::string text = json.substr(value, end - value);
        p                      = end;

        if (key == "glow_intensity")
        {
            char*       num_end = nullptr;
            const float v       = std::strtof(text.c_str(), &num_end);
            if (num_end == text.c_str() || !std::isfinite(v))
                problem(key, "is not a number");
            else
                out.glow_intensity = v;
            continue;
        }
        const auto* const field = std::find_if(std::begin(k_color_fields),
                                               std::end(k_color_fields),
                                               [&](const ColorField& f) { return f.key == key; });
        if (field == std::end(k_color_fields))
        {
            problem(key, "is unknown");
            continue;
        }
        std::vector<Color> colors;
        if (!parse_color_list("[" + text + "]", colors, nullptr) || colors.size() != 1)
        {
            problem(key, "is not a color");
            continue;
        }
        out.*(field->field) = colors.front();
        has_error           = has_error || key == "error";
        has_critical        = has_critical || key == "critical";
    }
    if (has_error && !has_critical)
        out.critical = out.error;   // Themes exported before `critical` existed
}

// A palette object ({"name", "description", "colorblind_safe", "sequential",
// "colors"}).  The name may be empty (the caller decides).
bool parse_data_palette_json(const std::string& obj, DataPalette& out, std::string* error)
{
    const std::string colors = json_block_value(obj, "colors", '[');
    if (colors.empty())
    {
        if (error)
            *error = "no \"colors\" array";
        return false;
    }
    DataPalette pal;
    if (!parse_color_list(colors, pal.colors, error))
        return false;
    if (pal.colors.empty())
    {
        if (error)
            *error = "\"colors\" is empty";
        return false;
    }
    pal.name            = json_string_value(obj, "name");
    pal.description     = json_string_value(obj, "description");
    pal.colorblind_safe = json_bool_value(obj, "colorblind_safe", false);
    pal.sequential      = json_bool_value(obj, "sequential", false);
    out                 = std::move(pal);
    return true;
}

std::string data_palette_to_json(const DataPalette& p, int indent)
{
    const std::string  pad(indent, ' ');
    std::ostringstream os;
    os << "{\n";
    os << pad << "  \"name\": " << escape_json_string(p.name) << ",\n";
    if (!p.description.empty())
        os << pad << "  \"description\": " << escape_json_string(p.description) << ",\n";
    os << pad << "  \"colorblind_safe\": " << (p.colorblind_safe ? "true" : "false") << ",\n";
    os << pad << "  \"sequential\": " << (p.sequential ? "true" : "false") << ",\n";
    os << pad << "  \"colors\": [\n";
    for (size_t i = 0; i < p.colors.size(); ++i)
    {
        os << pad << "    " << color_to_json(p.colors[i]);
        if (i + 1 < p.colors.size())
            os << ",";
        os << "\n";
    }
    os << pad << "  ]\n";
    os << pad << "}";
    return os.str();
}

bool write_theme_json(const Theme& t, const ThemeGlassSettings& g, const std::string& path)
{
    std::ofstream f(path);
    if (!f.is_open())
        return false;

    f << "{\n";
    f << "  \"name\": " << escape_json_string(t.name) << ",\n";
    if (!t.display_name.empty())
        f << "  \"display_name\": " << escape_json_string(t.display_name) << ",\n";
    f << "  \"version\": 1,\n";
    f << "  \"colors\": " << theme_colors_to_json(t.colors, 2) << ",\n";
    f << "  \"opacity_panel\": " << t.opacity_panel << ",\n";
    f << "  \"opacity_tooltip\": " << t.opacity_tooltip << ",\n";
    f << "  \"shadow_intensity\": " << t.shadow_intensity << ",\n";
    f << "  \"border_width\": " << t.border_width << ",\n";
    f << "  \"animation_speed\": " << t.animation_speed << ",\n";
    f << "  \"enable_animations\": " << (t.enable_animations ? "true" : "false") << ",\n";
    f << "  \"use_blur\": " << (t.use_blur ? "true" : "false") << ",\n";
    f << "  \"linearize_colors\": " << (t.linearize_colors ? "true" : "false") << ",\n";
    f << "  \"glass\": {\n";
    f << "    \"master_intensity\": " << g.master_intensity << ",\n";
    f << "    \"panel_alpha\": " << g.panel_alpha << ",\n";
    f << "    \"plot_alpha\": " << g.plot_alpha << ",\n";
    f << "    \"toolbar_alpha\": " << g.toolbar_alpha << ",\n";
    f << "    \"glow_strength\": " << g.glow_strength << ",\n";
    f << "    \"blur_enabled\": " << (g.blur_enabled ? "true" : "false") << "\n";
    f << "  },\n";
    f << "  \"data_palette\": " << data_palette_to_json(t.data_palette, 2) << "\n";
    f << "}\n";

    return f.good();
}

bool read_text_file(const std::string& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open())
        return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// Parse a theme file's text.  Colours it lacks come from `night`, or from `light` when its
// canvas is light.  `has_glass` reports whether a "glass" block was present (its values are
// read into `glass`, starting from its prior value).  `warning` names colours that were not
// read; the theme is usable without them.
bool parse_theme_json(const std::string&  json,
                      const ThemeColors&  night,
                      const ThemeColors&  light,
                      Theme&              theme,
                      ThemeGlassSettings& glass,
                      bool&               has_glass,
                      std::string*        error,
                      std::string*        warning = nullptr)
{
    has_glass              = false;
    const std::string name = json_string_value(json, "name");
    if (name.empty())
    {
        if (error)
            *error = "no \"name\"";
        return false;
    }
    const std::string colors_json = json_block_value(json, "colors", '{');
    if (colors_json.empty())
    {
        if (error)
            *error = "no \"colors\" object";
        return false;
    }

    Theme t;
    t.name         = name;
    t.display_name = json_string_value(json, "display_name");
    std::string problems;
    t.colors = night;
    parse_theme_colors_from_json(colors_json, t.colors, problems);
    if (is_light_plot_background(t.colors))
    {
        problems.clear();
        t.colors = light;
        parse_theme_colors_from_json(colors_json, t.colors, problems);
    }
    if (warning)
        *warning = problems;

    auto parse_float = [&](const std::string& src, const char* key, float& out)
    {
        size_t p = json_find_key(src, key);
        if (p == std::string::npos)
            return;
        p = src.find(':', p);
        if (p == std::string::npos)
            return;
        char*       end = nullptr;
        const float v   = std::strtof(src.c_str() + p + 1, &end);
        if (end != src.c_str() + p + 1 && std::isfinite(v))
            out = v;
    };

    parse_float(json, "opacity_panel", t.opacity_panel);
    parse_float(json, "opacity_tooltip", t.opacity_tooltip);
    parse_float(json, "shadow_intensity", t.shadow_intensity);
    parse_float(json, "border_width", t.border_width);
    parse_float(json, "animation_speed", t.animation_speed);
    t.enable_animations = json_bool_value(json, "enable_animations", t.enable_animations);
    t.use_blur          = json_bool_value(json, "use_blur", t.use_blur);
    t.linearize_colors  = json_bool_value(json, "linearize_colors", t.linearize_colors);

    const std::string palette_json = json_block_value(json, "data_palette", '{');
    if (!palette_json.empty())
    {
        DataPalette pal;
        std::string pal_error;
        if (parse_data_palette_json(palette_json, pal, &pal_error))
        {
            if (pal.name.empty())
                pal.name = "default";
            t.data_palette = std::move(pal);
        }
        else
        {
            SPECTRA_LOG_WARN("theme",
                             "Theme '{}': ignoring its data palette ({})",
                             name,
                             pal_error);
        }
    }

    const std::string glass_json = json_block_value(json, "glass", '{');
    if (!glass_json.empty())
    {
        has_glass = true;
        parse_float(glass_json, "master_intensity", glass.master_intensity);
        parse_float(glass_json, "panel_alpha", glass.panel_alpha);
        parse_float(glass_json, "plot_alpha", glass.plot_alpha);
        parse_float(glass_json, "toolbar_alpha", glass.toolbar_alpha);
        parse_float(glass_json, "glow_strength", glass.glow_strength);
        glass.blur_enabled = json_bool_value(glass_json, "blur_enabled", glass.blur_enabled);
    }

    theme = std::move(t);
    return true;
}

// Ids are used as file names and command ids: keep [A-Za-z0-9_-], map the
// rest to '_'.
std::string sanitize_id(std::string_view id)
{
    std::string out;
    out.reserve(id.size());
    for (char ch : id)
    {
        const auto u = static_cast<unsigned char>(ch);
        out.push_back(std::isalnum(u) || ch == '_' || ch == '-' ? ch : '_');
    }
    return out;
}

}   // anonymous namespace

bool ThemeManager::export_theme(const std::string& path) const
{
    if (!current_theme_)
        return false;
    return write_theme_json(*current_theme_, glass_settings_, path);
}

bool ThemeManager::export_theme_file(const std::string& theme_id, const std::string& path) const
{
    auto it = themes_.find(theme_id);
    if (it == themes_.end())
        return false;
    // The active theme carries the user's current glass; others their defaults.
    const ThemeGlassSettings& g =
        (&it->second == current_theme_) ? glass_settings_ : it->second.glass_defaults;
    if (!is_builtin_theme(theme_id))
        return write_theme_json(it->second, g, path);
    // The file is a start for an own theme: it could not be loaded under a built-in id.
    Theme copy        = it->second;
    copy.name         = theme_id + "_custom";
    copy.display_name = display_name(theme_id) + " (Custom)";
    return write_theme_json(copy, g, path);
}

bool ThemeManager::export_data_palette_file(const std::string& palette_id,
                                            const std::string& path) const
{
    // "default" exports what it currently means: the active theme's palette.
    const DataPalette& src = resolve_data_palette(palette_id);
    if (src.colors.empty() || (palette_id != "default" && !data_palettes_.count(palette_id)))
        return false;
    DataPalette pal = src;
    pal.name        = palette_id;
    if (is_builtin_data_palette(palette_id))
        pal.name += "_custom";   // as for themes
    std::ofstream f(path);
    if (!f.is_open())
        return false;
    f << data_palette_to_json(pal, 0) << "\n";
    return f.good();
}

bool ThemeManager::import_theme(const std::string& path)
{
    ensure_initialized();
    std::string json;
    if (!read_text_file(path, json) || json.empty())
        return false;

    Theme              theme;
    ThemeGlassSettings g         = glass_settings_;
    bool               has_glass = false;
    if (!parse_theme_json(json,
                          themes_.at("night").colors,
                          themes_.at("light").colors,
                          theme,
                          g,
                          has_glass,
                          nullptr))
        return false;
    if (theme.data_palette.colors.empty())
        theme.data_palette = resolve_data_palette("default");
    const std::string name = theme.name;
    register_theme(name, std::move(theme));
    if (has_glass)
        set_glass_settings(g, true);
    return true;
}

std::string ThemeManager::load_theme_file(const std::string& path,
                                          std::string*       error,
                                          bool               allow_builtin_override,
                                          std::string*       warning)
{
    ensure_initialized();
    std::string json;
    if (!read_text_file(path, json) || json.empty())
    {
        if (error)
            *error = "cannot read file";
        return {};
    }
    Theme              theme;
    ThemeGlassSettings g;
    bool               has_glass = false;
    if (!parse_theme_json(json,
                          themes_.at("night").colors,
                          themes_.at("light").colors,
                          theme,
                          g,
                          has_glass,
                          error,
                          warning))
        return {};
    const std::string id = sanitize_id(theme.name);
    if (!allow_builtin_override && is_builtin_theme(id))
    {
        if (error)
            *error = "'" + id + "' is a built-in theme id, use another \"name\"";
        return {};
    }
    theme.name = id;
    if (!has_glass)
    {
        g = is_light_plot_background(theme.colors) ? ThemeGlassSettings::light_defaults()
                                                   : ThemeGlassSettings::dark_defaults();
    }
    g.clamp();
    theme.glass_defaults = g;
    if (theme.data_palette.colors.empty())
    {
        // Same rule as the built-ins: the light canvas gets the light default.
        auto light = themes_.find("light");
        auto dark  = themes_.find("dark");
        if (is_light_plot_background(theme.colors) && light != themes_.end())
            theme.data_palette = light->second.data_palette;
        else if (dark != themes_.end())
            theme.data_palette = dark->second.data_palette;
    }
    const bool active = (id == current_theme_name_);
    register_theme(id, std::move(theme));
    if (active)
        set_theme(id);   // re-apply the updated colours
    return id;
}

std::string ThemeManager::load_data_palette_file(const std::string& path, std::string* error)
{
    ensure_initialized();
    std::string json;
    if (!read_text_file(path, json) || json.empty())
    {
        if (error)
            *error = "cannot read file";
        return {};
    }
    DataPalette pal;
    if (!parse_data_palette_json(json, pal, error))
        return {};
    if (pal.name.empty())
        pal.name = std::filesystem::path(path).stem().string();
    const std::string id = sanitize_id(pal.name);
    if (id.empty() || is_builtin_data_palette(id))
    {
        if (error)
            *error = id.empty() ? "no \"name\"" : "'" + id + "' is a built-in palette id";
        return {};
    }
    register_data_palette(id, std::move(pal));
    if (id == current_data_palette_name_)
        display_palette_valid_ = false;
    return id;
}

const std::vector<std::string>& ThemeManager::builtin_theme_ids()
{
    static const std::vector<std::string> ids = {"night", "dark", "light", "high_contrast"};
    return ids;
}

const std::vector<std::string>& ThemeManager::builtin_data_palette_ids()
{
    static const std::vector<std::string> ids = {"default",
                                                 "colorblind",
                                                 "tol_bright",
                                                 "tol_muted",
                                                 "ibm",
                                                 "wong",
                                                 "viridis",
                                                 "monochrome"};
    return ids;
}

bool ThemeManager::is_builtin_theme(std::string_view id)
{
    const auto& ids = builtin_theme_ids();
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

bool ThemeManager::is_builtin_data_palette(std::string_view id)
{
    const auto& ids = builtin_data_palette_ids();
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

std::vector<std::string> ThemeManager::ordered_data_palettes() const
{
    std::vector<std::string> out;
    for (const std::string& id : builtin_data_palette_ids())
        if (data_palettes_.count(id))
            out.push_back(id);
    for (const std::string& id : available_data_palettes())   // sorted
        if (!is_builtin_data_palette(id))
            out.push_back(id);
    return out;
}

std::string ThemeManager::data_palette_label(const std::string& id) const
{
    if (id == "default")
        return "Theme Default";
    if (id == "colorblind")
        return "Okabe-Ito (Colorblind)";
    if (id == "ibm")
        return "IBM";
    if (id == "tol_bright")
        return "Tol Bright";
    if (id == "tol_muted")
        return "Tol Muted";
    return theme_display_name(id);
}

std::filesystem::path ThemeManager::user_themes_dir(const std::filesystem::path& config_dir)
{
    return config_dir.empty() ? std::filesystem::path{} : config_dir / "themes";
}

std::filesystem::path ThemeManager::user_palettes_dir(const std::filesystem::path& config_dir)
{
    return config_dir.empty() ? std::filesystem::path{} : config_dir / "palettes";
}

bool ThemeManager::is_user_theme(std::string_view id) const
{
    return user_themes_.count(std::string(id)) > 0;
}

bool ThemeManager::is_user_data_palette(std::string_view id) const
{
    return user_palettes_.count(std::string(id)) > 0;
}

bool ThemeManager::unregister_user_theme(const std::string& id)
{
    // Built-ins are never user entries; an active export override holds a
    // pointer into themes_ (exports finish within one frame, so a reload
    // never overlaps one).
    if (is_builtin_theme(id) || export_override_.active)
        return false;
    auto it = themes_.find(id);
    if (it == themes_.end())
        return false;
    const bool was_light   = is_light_plot_background(it->second.colors);
    const bool was_current = current_theme_ == &it->second || current_theme_name_ == id;
    if (transitioning_ && transition_target_name_ == id)
        transitioning_ = false;
    themes_.erase(it);
    if (last_dark_theme_ == id)
        last_dark_theme_ = "night";
    if (last_light_theme_ == id)
        last_light_theme_ = "light";
    if (was_current)
    {
        // Fall back to a built-in of the same kind (set_theme() notifies).
        current_theme_ = nullptr;
        set_theme(was_light ? last_light_theme_ : last_dark_theme_);
    }
    return true;
}

bool ThemeManager::unregister_user_data_palette(const std::string& id)
{
    if (is_builtin_data_palette(id))
        return false;
    auto it = data_palettes_.find(id);
    if (it == data_palettes_.end())
        return false;
    if (palette_transitioning_ && palette_transition_target_name_ == id)
        palette_transitioning_ = false;
    data_palettes_.erase(it);
    palette_names_dirty_ = true;
    if (current_data_palette_name_ == id)
    {
        current_data_palette_name_ = "default";
        display_palette_valid_     = false;
        palette_transitioning_     = false;
    }
    return true;
}

ThemeManager::UserFilesResult ThemeManager::load_user_files(const std::filesystem::path& config_dir)
{
    namespace fs = std::filesystem;
    UserFilesResult result;
    if (config_dir.empty())
        return result;

    // Sorted for a deterministic winner when two files use the same id.
    auto json_files = [](const fs::path& dir)
    {
        std::vector<fs::path> files;
        std::error_code       ec;
        if (!fs::is_directory(dir, ec))
            return files;
        for (const auto& e : fs::directory_iterator(dir, ec))
        {
            std::error_code fec;
            if (e.is_regular_file(fec) && e.path().extension() == ".json")
                files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
        return files;
    };

    // Entries from an earlier load: those whose file is gone (or no longer
    // valid) are unregistered below, so Reload also removes.
    const std::unordered_set<std::string> previous_themes   = std::move(user_themes_);
    const std::unordered_set<std::string> previous_palettes = std::move(user_palettes_);
    user_themes_.clear();
    user_palettes_.clear();

    for (const fs::path& file : json_files(user_themes_dir(config_dir)))
    {
        std::string       error, warning;
        const std::string id = load_theme_file(file.string(), &error, false, &warning);
        if (id.empty())
        {
            result.errors.push_back(file.filename().string() + ": " + error);
            continue;
        }
        if (!warning.empty())
            result.warnings.push_back(file.filename().string() + ": " + warning);
        user_themes_.insert(id);
        result.themes.push_back(id);
    }
    for (const fs::path& file : json_files(user_palettes_dir(config_dir)))
    {
        std::string       error;
        const std::string id = load_data_palette_file(file.string(), &error);
        if (id.empty())
        {
            result.errors.push_back(file.filename().string() + ": " + error);
            continue;
        }
        user_palettes_.insert(id);
        result.palettes.push_back(id);
    }

    for (const std::string& id : previous_themes)
        if (!user_themes_.count(id) && unregister_user_theme(id))
            result.removed_themes.push_back(id);
    for (const std::string& id : previous_palettes)
        if (!user_palettes_.count(id) && unregister_user_data_palette(id))
            result.removed_palettes.push_back(id);
    std::sort(result.removed_themes.begin(), result.removed_themes.end());
    std::sort(result.removed_palettes.begin(), result.removed_palettes.end());
    for (const std::string& e : result.errors)
        SPECTRA_LOG_WARN("theme", "Skipping user theme/palette file {}", e);
    for (const std::string& w : result.warnings)
        SPECTRA_LOG_WARN("theme", "User theme file {}", w);
    return result;
}

ThemeManager::ImportResult ThemeManager::import_user_file(const std::string&           path,
                                                          const std::filesystem::path& config_dir)
{
    namespace fs = std::filesystem;
    ImportResult res;
    std::string  json;
    if (!read_text_file(path, json) || json.empty())
    {
        res.error = "Cannot read " + path;
        return res;
    }
    if (config_dir.empty())
    {
        res.error = "No configuration directory";
        return res;
    }
    // A theme's "colors" is an object, a palette's an array.
    res.is_palette = json_block_value(json, "colors", '{').empty();

    std::error_code ec;
    if (res.is_palette)
    {
        DataPalette pal;
        if (!parse_data_palette_json(json, pal, &res.error))
            return res;
        if (pal.name.empty())
            pal.name = fs::path(path).stem().string();
        std::string id = sanitize_id(pal.name);
        if (is_builtin_data_palette(id))
            id += "_custom";
        pal.name           = id;
        const fs::path dir = user_palettes_dir(config_dir);
        fs::create_directories(dir, ec);
        const fs::path dest = dir / (id + ".json");
        {
            std::ofstream f(dest);
            if (!f.is_open() || !(f << data_palette_to_json(pal, 0) << "\n"))
            {
                res.error = "Cannot write " + dest.string();
                return res;
            }
        }
        register_data_palette(id, std::move(pal));
        if (id == current_data_palette_name_)
            display_palette_valid_ = false;
        user_palettes_.insert(id);
        res.id = id;
        res.ok = true;
        return res;
    }

    Theme              theme;
    ThemeGlassSettings g;
    bool               has_glass = false;
    ensure_initialized();
    if (!parse_theme_json(json,
                          themes_.at("night").colors,
                          themes_.at("light").colors,
                          theme,
                          g,
                          has_glass,
                          &res.error,
                          &res.warning))
        return res;
    std::string id = sanitize_id(theme.name);
    if (is_builtin_theme(id))
    {
        id += "_custom";
        if (theme.display_name.empty() || theme.display_name == display_name(theme.name))
            theme.display_name = theme_display_name(theme.name) + " (Custom)";
    }
    theme.name = id;
    if (!has_glass)
    {
        g = is_light_plot_background(theme.colors) ? ThemeGlassSettings::light_defaults()
                                                   : ThemeGlassSettings::dark_defaults();
    }
    const fs::path dir = user_themes_dir(config_dir);
    fs::create_directories(dir, ec);
    const fs::path dest = dir / (id + ".json");
    if (!write_theme_json(theme, g, dest.string()))
    {
        res.error = "Cannot write " + dest.string();
        return res;
    }
    std::string       load_error;
    const std::string loaded = load_theme_file(dest.string(), &load_error);
    if (loaded.empty())
    {
        res.error = load_error;
        return res;
    }
    user_themes_.insert(loaded);
    res.id = loaded;
    res.ok = true;
    return res;
}

namespace
{

// <config dir>/default_theme.json (see core/config_paths.hpp).
std::string default_theme_file()
{
    const std::filesystem::path dir = user_config_dir();
    if (dir.empty())
        return {};
    return (dir / "default_theme.json").string();
}

// Pre-config-dir location (~/.spectra/default_theme.json).  Only consulted when
// the config dir is not redirected, so SPECTRA_CONFIG_DIR / XDG_CONFIG_HOME
// fully isolate the theme too.
std::string legacy_default_theme_file()
{
    if (user_config_dir_overridden())
        return {};
    const char* home = std::getenv("HOME");
    if (!home || home[0] == '\0')
        home = std::getenv("USERPROFILE");
    if (!home || home[0] == '\0')
        return {};
    return (std::filesystem::path(home) / ".spectra" / "default_theme.json").string();
}

// The file load_default() reads: `primary` (default_theme.json in the config
// dir), else the legacy one when only that exists; "" when neither exists.
std::string existing_default_theme_file(const std::string& primary)
{
    std::error_code ec;
    if (!primary.empty() && std::filesystem::exists(primary, ec))
        return primary;
    const std::string legacy = legacy_default_theme_file();
    if (!legacy.empty() && std::filesystem::exists(legacy, ec))
        return legacy;
    return {};
}

}   // namespace

void ThemeManager::save_current_as_default()
{
    if (default_theme_path_.empty())
        default_theme_path_ = default_theme_file();
    if (!default_theme_path_.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(
            std::filesystem::path(default_theme_path_).parent_path(),
            ec);
        export_theme(default_theme_path_);
    }
}

void ThemeManager::load_default()
{
    if (default_theme_path_.empty())
        default_theme_path_ = default_theme_file();

    // Read the config-dir file, or the legacy one when only that exists.  Saves
    // always go to default_theme_path_, which migrates the legacy file.
    const std::string source = existing_default_theme_file(default_theme_path_);
    if (!source.empty() && import_theme(source))
    {
        std::ifstream lf(source);
        std::string   json((std::istreambuf_iterator<char>(lf)), std::istreambuf_iterator<char>());
        size_t        np = json_find_key(json, "name");
        if (np != std::string::npos)
        {
            std::string n = extract_string_value(json, np + 6);
            if (!n.empty())
                set_theme(n);
        }
    }
}

bool ThemeManager::read_default_glass(std::string& theme_name, ThemeGlassSettings& out) const
{
    const std::string source = existing_default_theme_file(
        default_theme_path_.empty() ? default_theme_file() : default_theme_path_);
    std::string json;
    if (source.empty() || !read_text_file(source, json) || json.empty())
        return false;
    Theme              theme;
    ThemeGlassSettings g;
    bool               has_glass = false;
    if (!parse_theme_json(json, {}, {}, theme, g, has_glass, nullptr) || !has_glass)
        return false;
    g.clamp();
    theme_name = theme.name;
    out        = g;
    return true;
}

void ThemeManager::initialize_default_themes()
{
    // Dark Glass — graphite chrome with restrained cool highlights
    Theme dark;
    dark.name   = "dark";
    dark.colors = {
        // Surfaces — separated graphite layers instead of one flat charcoal
        .bg_canvas    = Color::from_hex(0x1B2026),   // Plot area
        .bg_primary   = Color::from_hex(0x12161A),   // App window background
        .bg_secondary = Color::from_hex(0x1E252B),   // Panels, inspector, rails
        .bg_tertiary  = Color::from_hex(0x29323A),   // Inputs, chips, cards
        .bg_elevated  = Color::from_hex(0x35414A),   // Floating: tooltips, popups
        .bg_overlay   = Color(0.0f, 0.0f, 0.0f, 0.55f),

        // Text — cool gray hierarchy with clearer secondary labels
        .text_primary   = Color::from_hex(0xF1F5F9),
        .text_secondary = Color::from_hex(0xCBD5E1),
        .text_tertiary  = Color::from_hex(0xA3ADB9),   // >=4.5:1 on every surface
        .text_inverse   = Color::from_hex(0x0C1116),

        // Borders — glass rims that define the rail, canvas, and popups
        .border_default = Color(0.38f, 0.47f, 0.54f, 0.54f),
        .border_subtle  = Color(0.25f, 0.32f, 0.38f, 0.38f),
        .border_strong  = Color(0.60f, 0.73f, 0.82f, 0.76f),

        // Interactive — quiet steel-cyan accent for controls and focus
        .accent        = Color::from_hex(0x9FD3E6),
        .accent_hover  = Color::from_hex(0xC6E7F1),
        .accent_muted  = Color(0.62f, 0.83f, 0.90f, 0.18f),
        .accent_subtle = Color(0.62f, 0.83f, 0.90f, 0.08f),

        // Semantic
        .success  = Color::from_hex(0x56C265),   // Semantic text: >=4.5:1 up to bg_elevated
        .warning  = Color::from_hex(0xD7A439),
        .error    = Color::from_hex(0xFF8A8A),
        .info     = Color::from_hex(0x7DD3FC),
        .critical = Color::from_hex(0xF685D6),

        // Plot-specific — grid recedes, data is hero
        .grid_major       = Color(0.70f, 0.78f, 0.84f, 0.12f),
        .grid_minor       = Color(0.70f, 0.78f, 0.84f, 0.045f),
        .grid_line        = Color(0.70f, 0.78f, 0.84f, 0.12f),   // Compat
        .axis_line        = Color(0.70f, 0.78f, 0.84f, 0.48f),
        .tick_label       = Color::from_hex(0xC7D2DE),
        .crosshair        = Color(0.62f, 0.83f, 0.90f, 0.70f),
        .selection_fill   = Color(0.62f, 0.83f, 0.90f, 0.12f),
        .selection_border = Color::from_hex(0x9FD3E6),
        .tooltip_bg       = Color(0.17f, 0.21f, 0.24f, 0.94f),
        .tooltip_border   = Color(0.52f, 0.64f, 0.72f, 0.42f),

        // Visual effects — subtle glass glow without becoming Night theme
        .accent_glow       = Color(0.55f, 0.84f, 0.94f, 0.34f),
        .glow_intensity    = 0.28f,
        .focus_ring        = Color::from_hex(0x9FD3E6),
        .scrollbar_thumb   = Color(0.70f, 0.78f, 0.84f, 0.48f),
        .scrollbar_track   = Color(0.0f, 0.0f, 0.0f, 0.0f),
        .section_header_bg = Color(0.70f, 0.78f, 0.84f, 0.055f),
        .input_bg          = Color::from_hex(0x273039),
        .hover_highlight   = Color(0.62f, 0.83f, 0.90f, 0.11f),
        .annotation_bg     = Color(0.17f, 0.21f, 0.24f, 0.88f),
        .roi_fill          = Color(0.62f, 0.83f, 0.90f, 0.08f),
        .roi_border        = Color(0.62f, 0.83f, 0.90f, 0.36f)};
    dark.shadow_intensity = 0.55f;
    dark.display_name     = "Dark";
    dark.use_blur         = false;
    dark.glass_defaults   = ThemeGlassSettings::dark_defaults();
    register_theme("dark", dark);

    // Night Glass — premium dark glassmorphism
    Theme night;
    night.name             = "night";
    night.display_name     = "Night";
    night.colors           = {.bg_canvas    = Color::from_hex(0x0C121C),
                              .bg_primary   = Color::from_hex(0x0A0F18),
                              .bg_secondary = Color::from_hex(0x111827),
                              .bg_tertiary  = Color::from_hex(0x1A2332),
                              .bg_elevated  = Color::from_hex(0x222D3F),
                              .bg_overlay   = Color(0.01f, 0.02f, 0.05f, 0.62f),

                              .text_primary   = glass_palette::kTextPrimary,
                              .text_secondary = Color(0.78f, 0.84f, 0.92f, 0.82f),
                              .text_tertiary  = Color(0.70f, 0.75f, 0.83f, 0.72f),
                              .text_inverse   = Color::from_hex(0x050810),

                              .border_default = Color(0.32f, 0.40f, 0.54f, 0.52f),
                              .border_subtle  = Color(0.18f, 0.24f, 0.34f, 0.22f),
                              .border_strong  = Color(0.35f, 0.45f, 0.58f, 0.45f),

                              .accent        = Color(0.42f, 0.78f, 0.95f),
                              .accent_hover  = Color(0.55f, 0.86f, 1.0f),
                              .accent_muted  = Color(0.42f, 0.78f, 0.95f, 0.20f),
                              .accent_subtle = Color(0.42f, 0.78f, 0.95f, 0.08f),

                              .success  = glass_palette::kSuccessGreen,
                              .warning  = glass_palette::kWarningAmber,
                              .error    = Color::from_hex(0xF9645D),
                              .info     = Color::from_hex(0x5395F5),
                              .critical = glass_palette::kAccentMagenta,

                              .grid_major       = Color(0.55f, 0.72f, 0.92f, tokens::GRID_MAJOR_ALPHA_NIGHT),
                              .grid_minor       = Color(0.55f, 0.72f, 0.92f, tokens::GRID_MINOR_ALPHA_NIGHT),
                              .grid_line        = Color(0.55f, 0.72f, 0.92f, tokens::GRID_MAJOR_ALPHA_NIGHT),
                              .axis_line        = Color(0.52f, 0.62f, 0.76f, 0.70f),
                              .tick_label       = glass_palette::kTextSecondary,
                              .crosshair        = Color(0.24f, 0.84f, 0.96f, 0.58f),
                              .selection_fill   = Color(0.58f, 0.45f, 0.96f, 0.14f),
                              .selection_border = glass_palette::kAccentViolet,
                              .tooltip_bg       = glass_palette::kSurfacePopup.with_alpha(0.94f),
                              .tooltip_border   = glass_palette::kBorderGlow.with_alpha(0.42f),

                              .accent_glow       = Color(0.55f, 0.82f, 1.0f, 0.45f),
                              .glow_intensity    = 0.55f,
                              .focus_ring        = glass_palette::kAccentCyan,
                              .scrollbar_thumb   = Color(0.45f, 0.62f, 0.82f, 0.52f),
                              .scrollbar_track   = Color(0.0f, 0.0f, 0.0f, 0.0f),
                              .section_header_bg = Color(1.0f, 1.0f, 1.0f, 0.04f),
                              .input_bg          = Color::from_hex(0x1E2838),
                              .hover_highlight   = Color(1.0f, 1.0f, 1.0f, 0.08f),
                              .annotation_bg     = glass_palette::kSurfacePopup.with_alpha(0.90f),
                              .roi_fill          = Color(0.92f, 0.36f, 0.78f, 0.12f),
                              .roi_border        = glass_palette::kAccentMagenta.with_alpha(0.45f)};
    night.shadow_intensity = 1.0f;
    night.use_blur         = false;
    night.glass_defaults   = ThemeGlassSettings::night_defaults();
    register_theme("night", night);

    // Light Glass — frosted blue-slate chrome with restrained aurora accents
    Theme light;
    light.name   = "light";
    light.colors = {
        // Surfaces — still light, but no longer flat white-on-white
        .bg_canvas    = Color::from_hex(0xF7FAFF),           // Plot area: faint cool glass tint
        .bg_primary   = Color::from_hex(0xD9E4EE),           // App chrome backdrop
        .bg_secondary = Color::from_hex(0xEAF1F7),           // Panels, sidebar, rails
        .bg_tertiary  = Color::from_hex(0xD5E3EF),           // Inputs, chips, buttons
        .bg_elevated  = Color::from_hex(0xF8FBFF),           // Tooltips and popups
        .bg_overlay   = Color(0.04f, 0.08f, 0.13f, 0.66f),   // Modal scrim: slate

        // Text — blue-black ink against frosted surfaces
        .text_primary   = Color::from_hex(0x102033),
        .text_secondary = Color::from_hex(0x273A4F),   // 4.5:1 rendered on the rail foot
        .text_tertiary  = Color::from_hex(0x566478),
        .text_inverse   = Color::from_hex(0xFFFFFF),

        // Borders — cool glass rims with enough contrast to define layers
        .border_default = Color(0.39f, 0.52f, 0.66f, 0.58f),
        .border_subtle  = Color(0.61f, 0.72f, 0.82f, 0.44f),
        .border_strong  = Color(0.17f, 0.33f, 0.48f, 0.80f),

        // Interactive — deepened cyan-teal to meet WCAG AA >= 4.5:1 on light chrome
        .accent        = Color::from_hex(0x0B5C73),
        .accent_hover  = Color::from_hex(0x084456),
        .accent_muted  = Color(0.04f, 0.36f, 0.45f, 0.17f),
        .accent_subtle = Color(0.04f, 0.36f, 0.45f, 0.08f),

        // Semantic
        .success  = Color::from_hex(0x177231),
        .warning  = Color::from_hex(0x7A5000),   // WCAG AA on light surfaces
        .error    = Color::from_hex(0xB91C1C),   // WCAG AA on light surfaces
        .info     = Color::from_hex(0x225AD5),
        .critical = Color::from_hex(0xA21CAF),   // WCAG AA on light surfaces

        // Plot-specific — cool academic gridlines on the tinted canvas
        .grid_major       = Color(0.32f, 0.40f, 0.48f, 0.24f),
        .grid_minor       = Color(0.32f, 0.40f, 0.48f, 0.10f),
        .grid_line        = Color(0.32f, 0.40f, 0.48f, 0.24f),
        .axis_line        = Color(0.08f, 0.16f, 0.23f, 0.78f),
        .tick_label       = Color::from_hex(0x203247),
        .crosshair        = Color(0.05f, 0.45f, 0.56f, 0.70f),
        .selection_fill   = Color(0.05f, 0.45f, 0.56f, 0.12f),
        .selection_border = Color::from_hex(0x0E7490),
        .tooltip_bg       = Color(0.97f, 0.99f, 1.0f, 0.96f),
        .tooltip_border   = Color(0.45f, 0.57f, 0.70f, 0.48f),

        // Visual effects — subtle daylight glow, not night neon
        .accent_glow       = Color(0.25f, 0.73f, 0.88f, 0.38f),
        .glow_intensity    = 0.36f,
        .focus_ring        = Color::from_hex(0x0E7490),
        .scrollbar_thumb   = Color(0.24f, 0.34f, 0.44f, 0.55f),
        .scrollbar_track   = Color(0.0f, 0.0f, 0.0f, 0.0f),
        .section_header_bg = Color(0.33f, 0.50f, 0.64f, 0.10f),
        .input_bg          = Color::from_hex(0xD8E6F2),
        .hover_highlight   = Color(0.05f, 0.45f, 0.56f, 0.13f),
        .annotation_bg     = Color(0.97f, 0.99f, 1.0f, 0.92f),
        .roi_fill          = Color(0.05f, 0.45f, 0.56f, 0.08f),
        .roi_border        = Color(0.05f, 0.45f, 0.56f, 0.42f)};
    light.shadow_intensity = 0.35f;
    light.display_name     = "Light";
    light.use_blur         = false;
    light.glass_defaults   = ThemeGlassSettings::light_defaults();
    register_theme("light", light);

    // High contrast theme
    Theme high_contrast;
    high_contrast.name                            = "high_contrast";
    high_contrast.display_name                    = "High Contrast";
    high_contrast.colors                          = {// Surfaces
                                                     .bg_canvas    = Color::from_hex(0x000000),
                                                     .bg_primary   = Color::from_hex(0x000000),
                                                     .bg_secondary = Color::from_hex(0x1C1C1C),
                                                     .bg_tertiary  = Color::from_hex(0x2D2D2D),
                                                     .bg_elevated  = Color::from_hex(0x3D3D3D),
                                                     .bg_overlay   = Color::from_hex(0xCC000000),

                            // Text
                                                     .text_primary   = Color::from_hex(0xFFFFFF),
                                                     .text_secondary = Color::from_hex(0xE0E0E0),
                                                     .text_tertiary  = Color::from_hex(0xB0B0B0),
                                                     .text_inverse   = Color::from_hex(0x000000),

                            // Borders
                                                     .border_default = Color::from_hex(0xFFFFFF),
                                                     .border_subtle  = Color::from_hex(0xCCCCCC),
                                                     .border_strong  = Color::from_hex(0xFFFFFF),

                            // Interactive
                                                     .accent        = Color::from_hex(0xFFD700),
                                                     .accent_hover  = Color::from_hex(0xFFED4E),
                                                     .accent_muted  = Color::from_hex(0x4DFFD700),
                                                     .accent_subtle = Color::from_hex(0x1AFFD700),

                            // Semantic
                                                     .success  = Color::from_hex(0x00FF00),
                                                     .warning  = Color::from_hex(0xFFFF00),
                                                     .error    = Color::from_hex(0xFF8585),   // 4.6:1 on bg_elevated
                                                     .info     = Color::from_hex(0xFFD700),
                                                     .critical = Color::from_hex(0xFF6EFF),

                            // Plot-specific — data, text, axes/spines and ticks stay at full
                            // contrast; the grid is a quiet reference that recedes behind the
                            // data, even in dense multi-panel layouts.  The grid is translucent
                            // white rather than opaque grey: on the black canvas it reads
                            // exactly as #333333 (major, ~1.66:1) / #111111 (minor, ~1.11:1),
                            // but where it shows through translucent bars, violins or bands it
                            // only lightens them slightly instead of cutting dark lines through
                            // them (no checkerboard).  Major stays ~3x the minor alpha so the two
                            // levels remain distinguishable; minor is faint but not hidden.
                            // The grid is deliberately below the 3:1 non-text level (3:1 on
                            // black would need alpha >= 0.35, i.e. a much stronger grid): it is
                            // a non-essential reference behind labelled axes and ticks, which
                            // carry the values at 21:1.
                                                     .grid_major       = Color(1.0f, 1.0f, 1.0f, 0.20f),
                                                     .grid_minor       = Color(1.0f, 1.0f, 1.0f, 0.065f),
                                                     .grid_line        = Color(1.0f, 1.0f, 1.0f, 0.20f),
                                                     .axis_line        = Color::from_hex(0xFFFFFF),
                                                     .tick_label       = Color::from_hex(0xFFFFFF),
                                                     .crosshair        = Color::from_hex(0xCCFFD700),
                                                     .selection_fill   = Color::from_hex(0x4DFFD700),
                                                     .selection_border = Color::from_hex(0xFFD700),
                                                     .tooltip_bg       = Color::from_hex(0x1C1C1C),
                                                     .tooltip_border   = Color::from_hex(0xFFFFFF),

                            // Visual effects
                                                     .accent_glow       = Color(0.0f, 0.0f, 0.0f, 0.0f),
                                                     .glow_intensity    = 0.0f,
                                                     .focus_ring        = Color::from_hex(0xFFD700),
                                                     .scrollbar_thumb   = Color(1.0f, 1.0f, 1.0f, 0.50f),
                                                     .scrollbar_track   = Color(0.0f, 0.0f, 0.0f, 0.0f),
                                                     .section_header_bg = Color(1.0f, 1.0f, 1.0f, 0.08f),
                                                     .input_bg          = Color::from_hex(0x2D2D2D),
                                                     .hover_highlight   = Color(1.0f, 0.84f, 0.0f, 0.30f),
                                                     .annotation_bg     = Color(0.11f, 0.11f, 0.11f, 0.90f),
                                                     .roi_fill          = Color(1.0f, 0.84f, 0.0f, 0.15f),
                                                     .roi_border        = Color(1.0f, 0.84f, 0.0f, 0.60f)};
    high_contrast.glass_defaults                  = ThemeGlassSettings::dark_defaults();
    high_contrast.glass_defaults.master_intensity = 0.0f;
    register_theme("high_contrast", high_contrast);
}

void ThemeManager::initialize_data_palettes()
{
    // Default palette (Tableau 10 — perceptually uniform)
    DataPalette default_palette;
    default_palette.name = "default";
    default_palette.description =
        "Spectra vivid — separated from muted UI chrome for scientific plots";
    default_palette.colorblind_safe = false;
    // Single source of truth shared with the core library (spectra/color.hpp),
    // which uses it as the provisional colour of auto-coloured series.
    for (const auto& c : spectra::palette::default_cycle)
        default_palette.colors.emplace_back(c.r, c.g, c.b, c.a);
    data_palettes_["default"] = default_palette;

    // Theme default palettes.  Selecting "default" picks the active theme's
    // palette, so each theme gets colours that suit its background.  The light
    // palette is not registered by name: it is what "default" means on light.
    DataPalette light_default = default_palette;
    light_default.description = "Tableau 10 — darker values readable on light backgrounds";
    light_default.colors.clear();
    for (const auto& c : spectra::palette::light_cycle)
        light_default.colors.emplace_back(c.r, c.g, c.b, c.a);
    for (auto& [theme_name, theme] : themes_)
    {
        if (!theme.data_palette.colors.empty())
            continue;
        theme.data_palette = (theme_name == "light") ? light_default : default_palette;
    }

    // Okabe-Ito — the gold standard for colorblind-safe palettes
    DataPalette okabe_ito;
    okabe_ito.name            = "colorblind";
    okabe_ito.description     = "Okabe-Ito — universally safe for all CVD types";
    okabe_ito.colorblind_safe = true;
    okabe_ito.safe_for        = {CVDType::Protanopia, CVDType::Deuteranopia, CVDType::Tritanopia};
    okabe_ito.colors          = {
        Color::from_hex(0xE69F00),   // orange
        Color::from_hex(0x56B4E9),   // sky blue
        Color::from_hex(0x009E73),   // bluish green
        Color::from_hex(0xF0E442),   // yellow
        Color::from_hex(0x0072B2),   // blue
        Color::from_hex(0xD55E00),   // vermillion
        Color::from_hex(0xCC79A7),   // reddish purple
        Color::from_hex(0x000000)    // black
    };
    data_palettes_["colorblind"] = okabe_ito;

    // Tol Bright — Paul Tol's bright qualitative scheme
    DataPalette tol_bright;
    tol_bright.name            = "tol_bright";
    tol_bright.description     = "Paul Tol Bright — vivid, CVD-safe qualitative palette";
    tol_bright.colorblind_safe = true;
    tol_bright.safe_for        = {CVDType::Protanopia, CVDType::Deuteranopia};
    tol_bright.colors          = {
        Color::from_hex(0x4477AA),   // blue
        Color::from_hex(0xEE6677),   // red
        Color::from_hex(0x228833),   // green
        Color::from_hex(0xCCBB44),   // yellow
        Color::from_hex(0x66CCEE),   // cyan
        Color::from_hex(0xAA3377),   // purple
        Color::from_hex(0xBBBBBB)    // grey
    };
    data_palettes_["tol_bright"] = tol_bright;

    // Tol Muted — Paul Tol's muted qualitative scheme
    DataPalette tol_muted;
    tol_muted.name            = "tol_muted";
    tol_muted.description     = "Paul Tol Muted — softer tones, CVD-safe";
    tol_muted.colorblind_safe = true;
    tol_muted.safe_for        = {CVDType::Protanopia, CVDType::Deuteranopia};
    tol_muted.colors          = {
        Color::from_hex(0x332288),   // indigo
        Color::from_hex(0x88CCEE),   // cyan
        Color::from_hex(0x44AA99),   // teal
        Color::from_hex(0x117733),   // green
        Color::from_hex(0x999933),   // olive
        Color::from_hex(0xDDCC77),   // sand
        Color::from_hex(0xCC6677),   // rose
        Color::from_hex(0x882255),   // wine
        Color::from_hex(0xAA4499)    // purple
    };
    data_palettes_["tol_muted"] = tol_muted;

    // IBM Design — accessible palette from IBM's design system
    DataPalette ibm;
    ibm.name            = "ibm";
    ibm.description     = "IBM Design Language — enterprise-grade accessible palette";
    ibm.colorblind_safe = true;
    ibm.safe_for        = {CVDType::Protanopia, CVDType::Deuteranopia};
    ibm.colors          = {
        Color::from_hex(0x648FFF),   // ultramarine
        Color::from_hex(0x785EF0),   // indigo
        Color::from_hex(0xDC267F),   // magenta
        Color::from_hex(0xFE6100),   // orange
        Color::from_hex(0xFFB000),   // gold
    };
    data_palettes_["ibm"] = ibm;

    // Wong — Bang Wong's Nature Methods palette
    DataPalette wong;
    wong.name            = "wong";
    wong.description     = "Bang Wong (Nature Methods) — optimized for scientific figures";
    wong.colorblind_safe = true;
    wong.safe_for        = {CVDType::Protanopia, CVDType::Deuteranopia, CVDType::Tritanopia};
    wong.colors          = {
        Color::from_hex(0x000000),   // black
        Color::from_hex(0xE69F00),   // orange
        Color::from_hex(0x56B4E9),   // sky blue
        Color::from_hex(0x009E73),   // bluish green
        Color::from_hex(0xF0E442),   // yellow
        Color::from_hex(0x0072B2),   // blue
        Color::from_hex(0xD55E00),   // vermillion
        Color::from_hex(0xCC79A7)    // reddish purple
    };
    data_palettes_["wong"] = wong;

    // Viridis-inspired discrete palette (perceptually uniform, CVD-safe)
    DataPalette viridis;
    viridis.name            = "viridis";
    viridis.description     = "Viridis-inspired discrete — perceptually uniform, print-safe";
    viridis.colorblind_safe = true;
    viridis.safe_for        = {CVDType::Protanopia, CVDType::Deuteranopia, CVDType::Tritanopia};
    viridis.sequential      = true;
    viridis.colors          = {
        Color::from_hex(0x440154),   // deep purple
        Color::from_hex(0x482878),   // purple
        Color::from_hex(0x3E4989),   // blue-purple
        Color::from_hex(0x31688E),   // blue
        Color::from_hex(0x26828E),   // teal-blue
        Color::from_hex(0x1F9E89),   // teal
        Color::from_hex(0x35B779),   // green
        Color::from_hex(0x6DCD59),   // lime
        Color::from_hex(0xB4DE2C),   // yellow-green
        Color::from_hex(0xFDE725)    // yellow
    };
    data_palettes_["viridis"] = viridis;

    // High-contrast monochrome (for achromatopsia / grayscale printing)
    DataPalette mono;
    mono.name            = "monochrome";
    mono.description     = "Monochrome — grayscale-safe, works for total color blindness";
    mono.colorblind_safe = true;
    mono.safe_for        = {CVDType::Protanopia,
                            CVDType::Deuteranopia,
                            CVDType::Tritanopia,
                            CVDType::Achromatopsia};
    mono.sequential      = true;
    mono.colors          = {
        Color::from_hex(0x000000),   // black
        Color::from_hex(0x404040),   // dark gray
        Color::from_hex(0x808080),   // mid gray
        Color::from_hex(0xB0B0B0),   // light gray
        Color::from_hex(0xD0D0D0),   // very light gray
    };
    data_palettes_["monochrome"] = mono;

    palette_names_dirty_       = true;
    current_data_palette_name_ = "default";
}

ThemeColors ThemeManager::interpolate_colors(const ThemeColors& start,
                                             const ThemeColors& end,
                                             float              t) const
{
    ThemeColors result;
    result.bg_canvas    = start.bg_canvas.lerp(end.bg_canvas, t);
    result.bg_primary   = start.bg_primary.lerp(end.bg_primary, t);
    result.bg_secondary = start.bg_secondary.lerp(end.bg_secondary, t);
    result.bg_tertiary  = start.bg_tertiary.lerp(end.bg_tertiary, t);
    result.bg_elevated  = start.bg_elevated.lerp(end.bg_elevated, t);
    result.bg_overlay   = start.bg_overlay.lerp(end.bg_overlay, t);

    result.text_primary   = start.text_primary.lerp(end.text_primary, t);
    result.text_secondary = start.text_secondary.lerp(end.text_secondary, t);
    result.text_tertiary  = start.text_tertiary.lerp(end.text_tertiary, t);
    result.text_inverse   = start.text_inverse.lerp(end.text_inverse, t);

    result.border_default = start.border_default.lerp(end.border_default, t);
    result.border_subtle  = start.border_subtle.lerp(end.border_subtle, t);
    result.border_strong  = start.border_strong.lerp(end.border_strong, t);

    result.accent        = start.accent.lerp(end.accent, t);
    result.accent_hover  = start.accent_hover.lerp(end.accent_hover, t);
    result.accent_muted  = start.accent_muted.lerp(end.accent_muted, t);
    result.accent_subtle = start.accent_subtle.lerp(end.accent_subtle, t);

    result.success  = start.success.lerp(end.success, t);
    result.warning  = start.warning.lerp(end.warning, t);
    result.error    = start.error.lerp(end.error, t);
    result.info     = start.info.lerp(end.info, t);
    result.critical = start.critical.lerp(end.critical, t);

    result.grid_major       = start.grid_major.lerp(end.grid_major, t);
    result.grid_minor       = start.grid_minor.lerp(end.grid_minor, t);
    result.grid_line        = start.grid_line.lerp(end.grid_line, t);
    result.axis_line        = start.axis_line.lerp(end.axis_line, t);
    result.tick_label       = start.tick_label.lerp(end.tick_label, t);
    result.crosshair        = start.crosshair.lerp(end.crosshair, t);
    result.selection_fill   = start.selection_fill.lerp(end.selection_fill, t);
    result.selection_border = start.selection_border.lerp(end.selection_border, t);
    result.tooltip_bg       = start.tooltip_bg.lerp(end.tooltip_bg, t);
    result.tooltip_border   = start.tooltip_border.lerp(end.tooltip_border, t);

    result.accent_glow     = start.accent_glow.lerp(end.accent_glow, t);
    result.glow_intensity  = start.glow_intensity + (end.glow_intensity - start.glow_intensity) * t;
    result.focus_ring      = start.focus_ring.lerp(end.focus_ring, t);
    result.scrollbar_thumb = start.scrollbar_thumb.lerp(end.scrollbar_thumb, t);
    result.scrollbar_track = start.scrollbar_track.lerp(end.scrollbar_track, t);
    result.section_header_bg = start.section_header_bg.lerp(end.section_header_bg, t);
    result.input_bg          = start.input_bg.lerp(end.input_bg, t);
    result.hover_highlight   = start.hover_highlight.lerp(end.hover_highlight, t);
    result.annotation_bg     = start.annotation_bg.lerp(end.annotation_bg, t);
    result.roi_fill          = start.roi_fill.lerp(end.roi_fill, t);
    result.roi_border        = start.roi_border.lerp(end.roi_border, t);

    // Between a dark and a light theme, text and surfaces both pass through
    // mid-grey at the same time, so plain interpolation drops text to ~1:1
    // mid-transition (S4-C01, measured on the rendered frame).  Keep text
    // readable on the interpolated surfaces: it stays near the start ink until
    // the surface crosses over, then takes the target side.
    // Checked on chrome (bg_primary) and panels (bg_secondary): both sit on the
    // same side of mid-grey on almost every frame, where the second push only
    // adds contrast against the first.
    for (Color* text : {&result.text_primary, &result.text_secondary, &result.text_tertiary})
        *text = ensure_contrast(ensure_contrast(*text, result.bg_primary, 4.5f),
                                result.bg_secondary,
                                4.5f);
    result.tick_label = ensure_contrast(result.tick_label, result.bg_canvas, 4.5f);
    // Accent colours double as text: accent (mode chip, fills) keeps the 3:1
    // non-text floor; accent_hover (active nav label, open menu title) is
    // held to the text target, which also clears the tinted pill under it.
    result.accent       = ensure_contrast(result.accent, result.bg_secondary, 3.0f);
    result.accent_hover = ensure_contrast(result.accent_hover, result.bg_secondary, 4.5f);

    return result;
}

// ─── Contrast-checked UI colours ────────────────────────────────────────────

Color modal_dim_color(const ThemeColors& c)
{
    if (is_light_chrome(c))
        return c.bg_overlay.with_alpha(std::max(c.bg_overlay.a, 0.62f));
    return c.bg_overlay.with_alpha(0.5f);
}

StatusPerfColors status_perf_colors(const ThemeColors& c, bool fps_live, float glow_intensity)
{
    StatusPerfColors out;
    const bool       glow = glow_intensity > 0.01f;
    if (is_light_chrome(c))
    {
        // The readouts are small (~11px) dark-on-light text, which antialiasing
        // lightens by ~10%: specify 5.5:1 so the rendered glyphs reach 4.5:1.
        constexpr float kSmallText = 5.5f;
        // The glass palette's dark-green badge is tuned for dark chrome; on light
        // chrome use a pale tint of the theme's success colour.
        if (fps_live)
        {
            out.fps_fill   = c.success.with_alpha(0.14f).composite_over(c.bg_primary);
            out.fps_border = c.success.with_alpha(0.55f).composite_over(c.bg_primary);
            out.fps_text   = ensure_contrast(c.success, out.fps_fill, kSmallText);
        }
        else
        {
            out.fps_fill   = c.bg_tertiary.with_alpha(1.0f);
            out.fps_border = c.border_subtle.composite_over(c.bg_primary);
            out.fps_text   = ensure_contrast(c.text_tertiary, out.fps_fill, kSmallText);
        }
        return out;
    }

    const bool fps_glow = fps_live && glow;
    out.fps_fill        = fps_glow ? glass_palette::kFpsPillGreen : c.bg_tertiary.with_alpha(1.0f);
    out.fps_border      = fps_glow ? glass_palette::kFpsPillBorder : c.border_subtle;
    const Color text    = fps_glow   ? glass_palette::kFpsPillText
                          : fps_live ? c.success
                                     : c.text_tertiary;
    out.fps_text        = ensure_contrast(text, out.fps_fill, 4.5f);
    return out;
}

Color checkbox_border_color(const ThemeColors& c)
{
    const Color surfaces[] = {c.bg_secondary.with_alpha(1.0f),
                              c.bg_elevated.with_alpha(1.0f),
                              c.bg_tertiary.with_alpha(1.0f)};
    Color       out        = c.border_strong.composite_over(surfaces[0]);
    // The surfaces are all dark or all light, so each step moves the same way
    // and a second pass only confirms the first.
    for (int pass = 0; pass < 2; ++pass)
        for (const Color& s : surfaces)
            out = ensure_contrast(out, s, 3.0f);
    return out.with_alpha(1.0f);
}

ActionButtonColors action_button_colors(const ThemeColors& c, bool primary, const Color& backdrop)
{
    const Color        bg = backdrop.with_alpha(1.0f);
    ActionButtonColors out;
    if (primary)
    {
        out.fill   = c.accent.with_alpha(1.0f);
        out.hover  = c.accent_hover.with_alpha(1.0f);
        out.active = c.accent.lerp(c.accent_hover, 0.5f).with_alpha(1.0f);
        // Ink: whichever of the theme's text colours reads better on the accent.
        const Color ink_a = c.text_primary.with_alpha(1.0f);
        const Color ink_b = c.text_inverse.with_alpha(1.0f);
        const float min_a = std::min({ink_a.contrast_ratio(out.fill),
                                      ink_a.contrast_ratio(out.hover),
                                      ink_a.contrast_ratio(out.active)});
        const float min_b = std::min({ink_b.contrast_ratio(out.fill),
                                      ink_b.contrast_ratio(out.hover),
                                      ink_b.contrast_ratio(out.active)});
        out.text          = min_a >= min_b ? ink_a : ink_b;
        // Accents too close to the ink are pushed away from it.
        out.fill   = ensure_contrast(out.fill, out.text, 4.5f);
        out.hover  = ensure_contrast(out.hover, out.text, 4.5f);
        out.active = ensure_contrast(out.active, out.text, 4.5f);
        out.border = Color(0.0f, 0.0f, 0.0f, 0.0f);
        return out;
    }

    out.fill   = c.bg_tertiary.with_alpha(0.75f).composite_over(bg);
    out.hover  = c.bg_elevated.with_alpha(0.95f).composite_over(bg);
    out.active = c.accent.with_alpha(0.25f).composite_over(bg);
    Color text = c.text_primary.with_alpha(1.0f);
    text       = ensure_contrast(text, out.fill, 4.5f);
    text       = ensure_contrast(text, out.hover, 4.5f);
    out.text   = ensure_contrast(text, out.active, 4.5f);
    // The fill alone barely differs from the backdrop: an outline marks the edge.
    out.border = ensure_contrast(c.border_strong.composite_over(bg), bg, 4.5f);
    return out;
}

}   // namespace spectra::ui
