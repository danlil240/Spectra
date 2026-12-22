#include "draw/plot_colors.hpp"

#include <algorithm>
#include <cmath>
#include <spectra/figure.hpp>

namespace spectra::ui
{

spectra::Color effective_figure_background(const FigureStyle& style, const ThemeColors& colors)
{
    if (style.background_override)
        return style.background;
    const Color& c = colors.bg_canvas;
    return spectra::Color(c.r, c.g, c.b, c.a);
}

Color ensure_contrast(const Color& fg, const Color& bg, float min_ratio)
{
    const Color opaque_bg = bg.with_alpha(1.0f);
    if (fg.contrast_ratio(opaque_bg) >= min_ratio)
        return fg;
    // Push away from the background: toward black on light backgrounds,
    // toward white on dark ones (pick the end that can reach more contrast).
    const Color black(0.0f, 0.0f, 0.0f, fg.a);
    const Color white(1.0f, 1.0f, 1.0f, fg.a);
    const Color target =
        black.contrast_ratio(opaque_bg) >= white.contrast_ratio(opaque_bg) ? black : white;
    for (int step = 1; step <= 50; ++step)
    {
        const Color c = fg.lerp(target, static_cast<float>(step) / 50.0f);
        if (c.contrast_ratio(opaque_bg) >= min_ratio)
            return c.with_alpha(fg.a);
    }
    return target;
}

// ─── CVD Simulation ──────────────────────────────────────────────────────────
// Dichromacy uses the Machado, Oliveira & Fernandes (2009) matrices at
// severity 1.0, applied to linear RGB.

Color simulate_cvd(const Color& c, CVDType type)
{
    if (type == CVDType::None)
        return c;

    // Work in linear RGB
    Color lin   = c.to_linear();
    float r     = lin.r;
    float g     = lin.g;
    float b     = lin.b;
    float out_r = NAN;
    float out_g = NAN;
    float out_b = NAN;

    switch (type)
    {
        case CVDType::Protanopia:
            // Machado, Oliveira & Fernandes 2009, severity 1.0 (protanopia)
            out_r = 0.152286f * r + 1.052583f * g - 0.204868f * b;
            out_g = 0.114503f * r + 0.786281f * g + 0.099216f * b;
            out_b = -0.003882f * r - 0.048116f * g + 1.051998f * b;
            break;
        case CVDType::Deuteranopia:
            // Machado, Oliveira & Fernandes 2009, severity 1.0 (deuteranopia)
            out_r = 0.367322f * r + 0.860646f * g - 0.227968f * b;
            out_g = 0.280085f * r + 0.672501f * g + 0.047413f * b;
            out_b = -0.011820f * r + 0.042940f * g + 0.968881f * b;
            break;
        case CVDType::Tritanopia:
            // Machado, Oliveira & Fernandes 2009, severity 1.0 (tritanopia)
            out_r = 1.255528f * r - 0.076749f * g - 0.178779f * b;
            out_g = -0.078411f * r + 0.930809f * g + 0.147602f * b;
            out_b = 0.004733f * r + 0.691367f * g + 0.303900f * b;
            break;
        case CVDType::Achromatopsia:
        {
            // Total color blindness — convert to luminance
            float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            out_r = out_g = out_b = lum;
            break;
        }
        default:
            return c;
    }

    // Clamp and convert back to sRGB
    auto clamp01 = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
    return Color(clamp01(out_r), clamp01(out_g), clamp01(out_b), c.a).to_srgb();
}

const char* cvd_type_id(CVDType type)
{
    switch (type)
    {
        case CVDType::None:
            return "none";
        case CVDType::Protanopia:
            return "protanopia";
        case CVDType::Deuteranopia:
            return "deuteranopia";
        case CVDType::Tritanopia:
            return "tritanopia";
        case CVDType::Achromatopsia:
            return "achromatopsia";
    }
    return "none";
}

const char* cvd_type_label(CVDType type)
{
    switch (type)
    {
        case CVDType::None:
            return "Normal Vision";
        case CVDType::Protanopia:
            return "Protanopia (red-blind)";
        case CVDType::Deuteranopia:
            return "Deuteranopia (green-blind)";
        case CVDType::Tritanopia:
            return "Tritanopia (blue-blind)";
        case CVDType::Achromatopsia:
            return "Achromatopsia (no colour)";
    }
    return "Normal Vision";
}

bool cvd_type_from_id(std::string_view id, CVDType& out)
{
    for (CVDType t : {CVDType::None,
                      CVDType::Protanopia,
                      CVDType::Deuteranopia,
                      CVDType::Tritanopia,
                      CVDType::Achromatopsia})
    {
        if (id == cvd_type_id(t))
        {
            out = t;
            return true;
        }
    }
    return false;
}

ThemeColors simulate_cvd(const ThemeColors& colors, CVDType type)
{
    if (type == CVDType::None)
        return colors;
    ThemeColors out = colors;
    for (Color* c : {&out.bg_canvas,         &out.bg_primary,      &out.bg_secondary,
                     &out.bg_tertiary,       &out.bg_elevated,     &out.bg_overlay,
                     &out.text_primary,      &out.text_secondary,  &out.text_tertiary,
                     &out.text_inverse,      &out.border_default,  &out.border_subtle,
                     &out.border_strong,     &out.accent,          &out.accent_hover,
                     &out.accent_muted,      &out.accent_subtle,   &out.success,
                     &out.warning,           &out.error,           &out.info,
                     &out.critical,          &out.grid_major,      &out.grid_minor,
                     &out.grid_line,         &out.axis_line,       &out.tick_label,
                     &out.crosshair,         &out.selection_fill,  &out.selection_border,
                     &out.tooltip_bg,        &out.tooltip_border,  &out.accent_glow,
                     &out.focus_ring,        &out.scrollbar_thumb, &out.scrollbar_track,
                     &out.section_header_bg, &out.input_bg,        &out.hover_highlight,
                     &out.annotation_bg,     &out.roi_fill,        &out.roi_border})
    {
        *c = simulate_cvd(*c, type);
    }
    return out;
}

}   // namespace spectra::ui
