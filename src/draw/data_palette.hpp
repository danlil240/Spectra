#pragma once

// Data palettes and the colours that auto-coloured series take from them.

#include <cstddef>
#include <string>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/fwd.hpp>

#include "draw/plot_colors.hpp"

namespace spectra::ui
{

struct DataPalette
{
    std::string          name;
    std::string          description;
    std::vector<Color>   colors;
    bool                 colorblind_safe = false;
    std::vector<CVDType> safe_for;   // Which CVD types this palette is safe for
    // Ordered ramp (viridis, monochrome): the slots' lightness order carries
    // meaning, so visible_data_palette() keeps it monotonic instead of moving
    // each low-contrast slot on its own.
    bool sequential = false;

    // Get color by index (wraps around)
    const Color& operator[](size_t index) const { return colors[index % colors.size()]; }

    // Check if safe for a specific CVD type
    bool is_safe_for(CVDType type) const
    {
        if (type == CVDType::None)
            return true;
        for (auto t : safe_for)
            if (t == type)
                return true;
        return false;
    }
};

// Resolve the colours of auto-coloured series (Series::has_auto_color()) in
// @p figure from @p palette, by palette slot, and of format-letter series
// (Series::color_letter(), e.g. "r--") to the letter's tuned shade for a dark
// or light background.  Explicitly coloured series are left untouched.  An
// empty palette falls back to palette::default_cycle.
// Sequential palettes (DataPalette::sequential, e.g. viridis) are sampled
// instead of cycled: the distinct palette slots of each axes' auto-coloured
// series are ranked and spread evenly over the ramp (series sharing a slot
// share the colour) (see sequential_palette_slot), so a few
// lines stay distinguishable.  Categorical palettes use palette[slot % n],
// shaded on later passes through the palette (palette_pass_shade).
// Called by the renderer before drawing a figure and by the UI before building
// overlays (legend), so palette and theme switches recolour existing plots.
void resolve_auto_series_colors(Figure&            figure,
                                const DataPalette& palette,
                                bool               light_background = false);

// As above, but auto-coloured series take their colour from
// visible_data_palette(palette, canvas), so every auto slot stays visible on
// @p canvas, the colour the plot area actually renders with (normally
// effective_figure_background()).  Format-letter and explicit colours are
// handled exactly as above.  The renderer, the UI overlays (legend) and SVG
// export all resolve through this overload, so PNG, SVG and screen agree.
void resolve_auto_series_colors(Figure&               figure,
                                const DataPalette&    palette,
                                bool                  light_background,
                                const spectra::Color& canvas);

// Colour of palette slot `slot % n` on its pass `slot / n` through a
// categorical palette of n colours: pass 0 is the palette colour, later
// passes are shades of it further from the canvas (lighter on a dark canvas,
// darker on a light one), so series 1, 11, 21 and 31 differ; from series 41
// they come again in hues between those of the palette.  The canvas overload above also keeps a
// shade at AUTO_SERIES_MIN_CONTRAST against the canvas.
spectra::Color palette_pass_shade(const spectra::Color& base, size_t pass, bool light_background);

// Part of a sequential palette that auto-coloured series are spread over.
inline constexpr double SEQUENTIAL_RAMP_LO = 0.1;
inline constexpr double SEQUENTIAL_RAMP_HI = 0.9;

// Palette slot of the auto-coloured series ranked @p rank (0-based) out of
// @p count in its axes, for a sequential palette of @p palette_size slots:
// evenly spaced over [SEQUENTIAL_RAMP_LO, SEQUENTIAL_RAMP_HI] of the ramp
// (nearest slot; a single series takes the middle).  With at least as many
// series as slots every slot is used once in order (rank % palette_size).
size_t sequential_palette_slot(size_t rank, size_t count, size_t palette_size);

// ─── Auto series colour visibility rule ─────────────────────────────────────
// Minimum WCAG contrast (exact sRGB relative luminance) between an
// auto-assigned series colour and the plot canvas: the WCAG 2.1 non-text
// (graphical object) threshold, applied to line, scatter and marker strokes.
inline constexpr float AUTO_SERIES_MIN_CONTRAST = 3.0f;

// Returns @p palette with every slot made visible on @p canvas:
//  * A slot whose contrast against the canvas is already >= @p min_contrast is
//    kept bit-for-bit.
//  * Pure black on a dark canvas and pure white on a light one are kept too:
//    adapt_series_color_to_theme() draws those in the theme foreground.
//  * Any other slot keeps its OKLCh hue and chroma (chroma is reduced only as
//    far as the sRGB gamut requires) and only its OKLab lightness moves away
//    from the canvas (lighter on dark canvases, darker on light ones) until
//    the contrast reaches @p min_contrast.
//  * Distinctness: adjusted slots are placed in order of their original
//    contrast, least deficient first.  A slot that would land within OKLab
//    distance 0.04 of an already placed slot, under normal vision or
//    simulated protanopia, deuteranopia or tritanopia, moves further from the
//    canvas in 0.25 contrast steps until it is that far apart (or as far apart
//    as the two were in the source palette, if that was closer).
// Sequential palettes (DataPalette::sequential, with OKLab lightness strictly
// monotonic over the non-ink slots) are handled as a ramp instead: every
// slot's OKLab lightness is scaled toward the ramp end farthest from the
// canvas (the anchor) by the largest common factor that brings all slots to
// @p min_contrast; if that would leave neighbours closer than the distinctness
// rule above allows, the anchor moves outward just enough to make room.  The
// lightness order of the ramp survives (hue and chroma are kept as above;
// passing slots may move too).
// Alpha is kept.  An empty palette is treated as palette::default_cycle.  Only
// auto series colours (and the palette swatches that preview them, see
// ThemeManager::displayed_data_palette) go through this: explicit RGB colours
// and colormaps (heatmap / surface sampling) are not changed.
DataPalette visible_data_palette(const DataPalette&    palette,
                                 const spectra::Color& canvas,
                                 float                 min_contrast = AUTO_SERIES_MIN_CONTRAST);

// @p c, or when it is so near to @p other that one could be taken for the other, the nearest
// lighter or darker shade of it that is not.  A shade keeps a contrast of 4.5 to @p canvas
// (or that of @p c, if that is less), and is not taken for @p beside either where there is
// such a shade.  Alpha is kept.
spectra::Color shade_apart_from(const spectra::Color& c,
                                const spectra::Color& other,
                                const spectra::Color& beside,
                                const spectra::Color& canvas);

}   // namespace spectra::ui
