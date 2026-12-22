#pragma once

// Colours of a theme and the rules that turn them into what a plot is drawn
// in.  Shared by the renderer, the exports and the UI.  The names are in
// spectra::ui, where the theme code that uses them is.

#include <cmath>
#include <cstdint>
#include <string_view>

#include <spectra/color.hpp>
#include <spectra/fwd.hpp>

namespace spectra::ui
{

// 32-bit color structure (RGBA)
struct Color
{
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;

    constexpr Color() = default;
    constexpr Color(float r, float g, float b, float a = 1.0f) : r(r), g(g), b(b), a(a) {}

    // From hex (0xRRGGBB or 0xAARRGGBB)
    static constexpr Color from_hex(uint32_t hex)
    {
        if (hex > 0xFFFFFF)
        {
            // ARGB format - convert to RGBA
            return Color(((hex >> 16) & 0xFF) / 255.0f,
                         ((hex >> 8) & 0xFF) / 255.0f,
                         (hex & 0xFF) / 255.0f,
                         ((hex >> 24) & 0xFF) / 255.0f);
        }

        // RGB format
        return Color(((hex >> 16) & 0xFF) / 255.0f,
                     ((hex >> 8) & 0xFF) / 255.0f,
                     (hex & 0xFF) / 255.0f,
                     1.0f);
    }

    constexpr uint32_t to_hex() const
    {
        return (uint32_t(r * 255.0f) << 24) | (uint32_t(g * 255.0f) << 16)
               | (uint32_t(b * 255.0f) << 8) | uint32_t(a * 255.0f);
    }

    constexpr Color with_alpha(float alpha) const { return Color(r, g, b, alpha); }

    constexpr Color lerp(const Color& other, float t) const
    {
        return Color(r + (other.r - r) * t,
                     g + (other.g - g) * t,
                     b + (other.b - b) * t,
                     a + (other.a - a) * t);
    }

    // IEC 61966-2-1 sRGB transfer functions for a single channel in [0, 1].
    // Not constexpr: std::pow is not usable in constant expressions in C++20.
    static float srgb_to_linear(float c)
    {
        return (c <= 0.04045f) ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    static float linear_to_srgb(float c)
    {
        return (c <= 0.0031308f) ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    }

    // WCAG 2.1 relative luminance (0 = black, 1 = white) of the opaque RGB
    // channels. Alpha is ignored; use composite_over() first for translucent
    // colours.
    float luminance() const
    {
        return 0.2126f * srgb_to_linear(r) + 0.7152f * srgb_to_linear(g)
               + 0.0722f * srgb_to_linear(b);
    }

    // WCAG 2.1 contrast ratio (1:1 to 21:1) between two colours treated as
    // opaque. Alpha is ignored; use contrast_ratio_over() for translucent
    // foregrounds.
    float contrast_ratio(const Color& other) const
    {
        float l1      = luminance();
        float l2      = other.luminance();
        float lighter = (l1 > l2) ? l1 : l2;
        float darker  = (l1 > l2) ? l2 : l1;
        return (lighter + 0.05f) / (darker + 0.05f);
    }

    // Source-over composite of this colour onto an opaque `bg`, blended in
    // encoded sRGB like ImGui and the UI pipeline. The result is opaque.
    constexpr Color composite_over(const Color& bg) const
    {
        const float t = (a < 0.0f) ? 0.0f : (a > 1.0f ? 1.0f : a);
        return Color(r * t + bg.r * (1.0f - t),
                     g * t + bg.g * (1.0f - t),
                     b * t + bg.b * (1.0f - t),
                     1.0f);
    }

    // WCAG 2.1 contrast ratio of this (possibly translucent) foreground as
    // displayed over the opaque background `bg`. `bg` alpha is ignored.
    float contrast_ratio_over(const Color& bg) const
    {
        return composite_over(bg).contrast_ratio(bg.with_alpha(1.0f));
    }

    // Convert sRGB to linear RGB
    Color to_linear() const
    {
        return Color(srgb_to_linear(r), srgb_to_linear(g), srgb_to_linear(b), a);
    }

    // Convert linear RGB to sRGB
    Color to_srgb() const
    {
        return Color(linear_to_srgb(r), linear_to_srgb(g), linear_to_srgb(b), a);
    }

    // Convert to HSL (h: 0-360, s: 0-1, l: 0-1)
    struct HSL
    {
        float h, s, l;
    };
    HSL to_hsl() const
    {
        float max_c = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
        float min_c = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
        float l     = (max_c + min_c) * 0.5f;
        if (max_c == min_c)
            return {0.0f, 0.0f, l};
        float d = max_c - min_c;
        float s = (l > 0.5f) ? d / (2.0f - max_c - min_c) : d / (max_c + min_c);
        float h = 0.0f;
        if (max_c == r)
            h = (g - b) / d + (g < b ? 6.0f : 0.0f);
        else if (max_c == g)
            h = (b - r) / d + 2.0f;
        else
            h = (r - g) / d + 4.0f;
        return {h * 60.0f, s, l};
    }

    // Create from HSL
    static Color from_hsl(float h, float s, float l, float a = 1.0f)
    {
        if (s == 0.0f)
            return Color(l, l, l, a);
        auto hue2rgb = [](float p, float q, float t) -> float
        {
            if (t < 0.0f)
                t += 1.0f;
            if (t > 1.0f)
                t -= 1.0f;
            if (t < 1.0f / 6.0f)
                return p + (q - p) * 6.0f * t;
            if (t < 1.0f / 2.0f)
                return q;
            if (t < 2.0f / 3.0f)
                return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
            return p;
        };
        float q  = (l < 0.5f) ? l * (1.0f + s) : l + s - l * s;
        float p  = 2.0f * l - q;
        float hn = h / 360.0f;
        return Color(hue2rgb(p, q, hn + 1.0f / 3.0f),
                     hue2rgb(p, q, hn),
                     hue2rgb(p, q, hn - 1.0f / 3.0f),
                     a);
    }

    constexpr bool operator==(const Color& o) const
    {
        return r == o.r && g == o.g && b == o.b && a == o.a;
    }
    constexpr bool operator!=(const Color& o) const { return !(*this == o); }
};

struct ThemeColors
{
    // Surfaces
    Color bg_canvas;      // Plot area background (deepest layer)
    Color bg_primary;     // Main window background
    Color bg_secondary;   // Panel backgrounds
    Color bg_tertiary;    // Card/section backgrounds
    Color bg_elevated;    // Floating elements (tooltips, popups)
    Color bg_overlay;     // Modal overlay (semi-transparent)

    // Text
    Color text_primary;     // Main text
    Color text_secondary;   // Labels, descriptions
    Color text_tertiary;    // Placeholders, disabled
    Color text_inverse;     // Text on accent backgrounds

    // Borders
    Color border_default;   // Standard borders
    Color border_subtle;    // Subtle dividers
    Color border_strong;    // Focused elements

    // Interactive
    Color accent;          // Primary accent (buttons, links, active states)
    Color accent_hover;    // Accent hover state
    Color accent_muted;    // Accent backgrounds (selected items)
    Color accent_subtle;   // Very subtle accent tint

    // Semantic
    Color success;
    Color warning;
    Color error;
    Color info;
    Color critical;   // Highest severity (fatal / crash); distinct from error

    // Plot-specific
    Color grid_major;   // Major gridlines (labeled tick positions)
    Color grid_minor;   // Minor gridlines (subdivisions, fainter)
    Color grid_line;    // Compat: legacy single grid color
    Color axis_line;
    Color tick_label;
    Color crosshair;
    Color selection_fill;
    Color selection_border;
    Color tooltip_bg;
    Color tooltip_border;

    // Visual effects
    Color accent_glow;             // Glow color for Night theme active elements
    float glow_intensity = 0.0f;   // Glow strength multiplier
    Color focus_ring;              // Keyboard focus ring color
    Color scrollbar_thumb;         // Scrollbar thumb color
    Color scrollbar_track;         // Scrollbar track color
    Color section_header_bg;       // Inspector section header background
    Color input_bg;                // Input field background
    Color hover_highlight;         // Hover highlight tint
    Color annotation_bg;           // Annotation background
    Color roi_fill;                // Region-of-interest fill
    Color roi_border;              // Region-of-interest border
};

// Theme-adaptive series colors.
//
// Pure black ('k' / colors::black) is unreadable on a dark plot background and
// pure white ('w' / colors::white) on a light one.  Like MATLAB's dark mode,
// such a series is drawn in the theme's primary foreground color instead, so
// "k-" means "the default ink color" on every theme.  Any other color —
// including near-blacks such as 0x111111 — is left exactly as requested.
// Alpha is always preserved.
template <typename C>
inline C adapt_series_color_to_theme(const C& c, const ThemeColors& theme)
{
    const float bg_luma =
        0.2126f * theme.bg_canvas.r + 0.7152f * theme.bg_canvas.g + 0.0722f * theme.bg_canvas.b;
    const bool is_black = c.r == 0.0f && c.g == 0.0f && c.b == 0.0f;
    const bool is_white = c.r == 1.0f && c.g == 1.0f && c.b == 1.0f;
    if ((is_black && bg_luma < 0.35f) || (is_white && bg_luma > 0.65f))
    {
        C out = c;
        out.r = theme.text_primary.r;
        out.g = theme.text_primary.g;
        out.b = theme.text_primary.b;
        return out;
    }
    return c;
}

// Colour vision deficiency types
enum class CVDType
{
    None,           // Normal vision
    Protanopia,     // Red-blind
    Deuteranopia,   // Green-blind
    Tritanopia,     // Blue-blind
    Achromatopsia   // Total color blindness
};

// CVD simulation: approximate how a color appears to someone with a given deficiency
Color simulate_cvd(const Color& c, CVDType type);

// Stable ids / labels of the CVD types ("none", "protanopia", "deuteranopia",
// "tritanopia", "achromatopsia"); cvd_type_from_id() returns false for an
// unknown id.
const char* cvd_type_id(CVDType type);
const char* cvd_type_label(CVDType type);   // "Protanopia (red-blind)"
bool        cvd_type_from_id(std::string_view id, CVDType& out);

// Every colour token of `colors` through simulate_cvd() (alpha and
// glow_intensity unchanged).
ThemeColors simulate_cvd(const ThemeColors& colors, CVDType type);

// True when the theme's plot canvas is light (format-letter colours then use
// their light-background shades, see format_colors in spectra/color.hpp).
inline bool is_light_plot_background(const ThemeColors& theme)
{
    const float luma =
        0.2126f * theme.bg_canvas.r + 0.7152f * theme.bg_canvas.g + 0.0722f * theme.bg_canvas.b;
    return luma > 0.5f;
}

// Colour a figure's background actually renders with: the figure's own colour when
// FigureStyle::background_override is set, otherwise the theme's canvas colour ("auto").
spectra::Color effective_figure_background(const FigureStyle& style, const ThemeColors& colors);

// `fg` moved toward black or white (whichever side of `bg` it can gain contrast
// on) until its WCAG contrast with the opaque `bg` reaches `min_ratio`. Returned
// unchanged when it already does. The result keeps fg's alpha.
Color ensure_contrast(const Color& fg, const Color& bg, float min_ratio);

}   // namespace spectra::ui
