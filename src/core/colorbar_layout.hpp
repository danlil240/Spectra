#pragma once

// Pure (GPU-free) colorbar helpers shared by the layout code (space
// reservation in AxesBase::set_viewport) and the renderer (drawing).
//
// A colorbar is shown for an axes when AxesBase::colorbar_visible() is set
// and the axes holds a visible colormapped series: a ScatterSeries with
// per-point color values + colormap (2D or 3D), a SurfaceSeries with a colormap, a
// scalar ImageSeries (imshow / heatmap / contourf) or a ContourSeries whose
// lines are coloured by level.
// It sits in a strip carved out of the right side of the axes layout cell,
// so it never covers data.

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/colormap.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <string>
#include <vector>

#include "axis_ticks.hpp"
#include "image_colormap.hpp"

namespace spectra::colorbar_layout
{

// Geometry (pixels at text scale 1, see AxesBase::text_scale()).  The strip is
// GAP + BAR_WIDTH + TICK_LENGTH + LABEL_GAP + LABEL_WIDTH wide; tick labels are
// left-aligned inside LABEL_WIDTH.
inline constexpr float GAP            = 14.0f;
inline constexpr float BAR_WIDTH      = 14.0f;
inline constexpr float TICK_LENGTH    = 4.0f;
inline constexpr float LABEL_GAP      = 4.0f;
inline constexpr float LABEL_WIDTH    = 46.0f;
inline constexpr float RESERVED_WIDTH = GAP + BAR_WIDTH + TICK_LENGTH + LABEL_GAP + LABEL_WIDTH;
// Extra strip right of the tick labels for the colorbar label (rotated text,
// AxesBase::colorbar_label), reserved only when a label is set.
inline constexpr float TITLE_WIDTH = 20.0f;
// Never give the colorbar more than this fraction of a (narrow) layout cell.
inline constexpr float MAX_RESERVED_FRACTION = 0.3f;

// Kind of series the bar describes.  Every series maps values through the same
// Colormap lookup table; Image bars are banded when levels are set.
enum class Mapping
{
    Scatter,   // scatter.frag (Colormap LUT)
    Surface,   // surface3d.frag (Colormap LUT)
    Image,     // image2d.frag (image_colormap LUT), banded when levels are set
};

struct Source
{
    Colormap cmap;
    Mapping  mapping = Mapping::Scatter;
    double   vmin    = 0.0;
    double   vmax    = 1.0;
    // Mapping::Image only: band edges of a filled contour (empty = continuous).
    std::vector<float> levels;
};

// First visible colormapped series of the axes (nullopt if there is none).
inline std::optional<Source> find_source(const AxesBase& axes)
{
    for (const auto& sp : axes.series())
    {
        if (!sp || !sp->visible())
            continue;
        if (const auto* sc = dynamic_cast<const ScatterSeries*>(sp.get()))
        {
            if (!sc->has_colormap())
                continue;
            return Source{sc->cmap(), Mapping::Scatter, sc->colormap_min(), sc->colormap_max(), {}};
        }
        if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(sp.get()))
        {
            if (!s3->has_colormap())
                continue;
            // ScatterSeries3D::point_color samples the same Colormap LUT.
            return Source{s3->cmap(), Mapping::Surface, s3->colormap_min(), s3->colormap_max(), {}};
        }
        if (const auto* sf = dynamic_cast<const SurfaceSeries*>(sp.get()))
        {
            if (sf->colormap_type() == ColormapType::None)
                continue;
            // surface3d.frag maps the data z over the series' effective
            // colormap range (explicit colormap_range, else the data z range).
            return Source{sf->cmap(),
                          Mapping::Surface,
                          sf->color_value_min(),
                          sf->color_value_max(),
                          {}};
        }
        if (const auto* img = dynamic_cast<const ImageSeries*>(sp.get()))
        {
            if (!img->has_colormap())
                continue;
            return Source{img->cmap(), Mapping::Image, img->vmin(), img->vmax(), img->levels()};
        }
        if (const auto* ct = dynamic_cast<const ContourSeries*>(sp.get()))
        {
            if (!ct->uses_colormap())
                continue;
            return Source{ct->cmap(), Mapping::Image, ct->vmin(), ct->vmax(), {}};
        }
    }
    return std::nullopt;
}

// True when the axes should reserve space for and draw a colorbar.
inline bool wants_colorbar(const AxesBase& axes)
{
    return axes.colorbar_visible() && find_source(axes).has_value();
}

// Width taken from a layout cell of width cell_w for the colorbar strip.
inline float reserved_width(float cell_w, bool has_label = false, float text_scale = 1.0f)
{
    return std::clamp(cell_w * MAX_RESERVED_FRACTION,
                      0.0f,
                      (RESERVED_WIDTH + (has_label ? TITLE_WIDTH : 0.0f)) * text_scale);
}

// The plot area left after carving the colorbar strip out of a layout cell.
inline Rect shrink_cell(const Rect& cell, bool has_label = false, float text_scale = 1.0f)
{
    Rect r = cell;
    r.w    = std::max(0.0f, cell.w - reserved_width(cell.w, has_label, text_scale));
    return r;
}

// Centre of the colorbar label (text rotated by -90 degrees, reading upwards)
// for a bar at bar: in the TITLE_WIDTH strip right of the tick labels.
inline void label_center(const Rect& bar, float& cx, float& cy, float text_scale = 1.0f)
{
    cx = bar.x + bar.w + (TICK_LENGTH + LABEL_GAP + LABEL_WIDTH + TITLE_WIDTH * 0.5f) * text_scale;
    cy = bar.y + bar.h * 0.5f;
}

// Gradient bar rectangle for an axes whose (already shrunk) plot area is vp.
// 2D: spans the full plot height.  3D: the central 70% (the 3D viewport also
// holds the title and the projected box, which is smaller than the viewport).
inline Rect bar_rect(const Rect& vp, bool is_3d, float text_scale = 1.0f)
{
    Rect r;
    r.x = vp.x + vp.w + GAP * text_scale;
    r.w = BAR_WIDTH * text_scale;
    if (is_3d)
    {
        r.h = vp.h * 0.7f;
        r.y = vp.y + (vp.h - r.h) * 0.5f;
    }
    else
    {
        r.y = vp.y;
        r.h = vp.h;
    }
    return r;
}

// Colour of the colormap at t in [0, 1]: the same lookup table every shader
// reads, whatever the mapping.
inline Color sample(const Colormap& cm, Mapping /*mapping*/, float t)
{
    return cm.sample(std::clamp(t, 0.0f, 1.0f));
}

// Colour of the bar at t in [0, 1] for source: sample() for a continuous
// colormap, or the flat colour of the band holding t for banded levels.
inline Color sample_source(const Source& src, float t)
{
    if (src.mapping == Mapping::Image && src.levels.size() >= 2)
    {
        const float lo = src.levels.front();
        const float hi = src.levels.back();
        const int   b =
            image_colormap::band_of(src.levels, lo + std::clamp(t, 0.0f, 1.0f) * (hi - lo));
        return image_colormap::band_color(src.cmap,
                                          src.levels,
                                          static_cast<size_t>(std::max(b, 0)));
    }
    return sample(src.cmap, src.mapping, t);
}

struct Tick
{
    double      value = 0.0;
    std::string label;
};

// Numbers of this size are written with a shared "×10ⁿ" above the bar.
inline bool needs_shared_exponent(double v)
{
    const double av = std::abs(v);
    return av != 0.0 && (av >= 1e5 || av < 1e-3);
}

// Format a tick value with just enough decimals for the given step.
inline std::string format_tick(double v, double step)
{
    if (std::abs(v) < step * 1e-6)
        v = 0.0;
    if (needs_shared_exponent(v))
        return std::format("{:.4g}", v);
    // Fewest decimals that represent the step exactly (0.25 -> 2, 5 -> 0).
    int decimals = 0;
    for (double scaled = step; decimals < 6; ++decimals, scaled *= 10.0)
    {
        if (std::abs(scaled - std::round(scaled)) < 1e-6 * std::max(1.0, scaled))
            break;
    }
    return std::format("{:.{}f}", v, decimals);
}

// About 4-6 "nice" ticks (1/2/2.5/5 x 10^n steps) inside [vmin, vmax].  A
// degenerate range yields a single tick at the value.  Very large and very
// small numbers are labelled as on an axis (choose_tick_format): *shared gets
// the part common to all of them ("×10⁵", "+10⁶") and must then be shown too.
inline std::vector<Tick> compute_ticks(double vmin, double vmax, std::string* shared = nullptr)
{
    std::vector<Tick> ticks;
    if (!std::isfinite(vmin) || !std::isfinite(vmax))
        return ticks;
    if (vmax < vmin)
        std::swap(vmin, vmax);
    const double range = vmax - vmin;
    if (!(range > std::max(std::abs(vmin), std::abs(vmax)) * 1e-12))
    {
        ticks.push_back({vmin, format_tick(vmin, std::max(std::abs(vmin), 1.0))});
        return ticks;
    }

    auto count_for = [&](double step)
    {
        const double first = std::ceil(vmin / step - 1e-9) * step;
        return static_cast<int>(std::floor((vmax - first) / step + 1e-9)) + 1;
    };

    // Walk down the 10 / 5 / 2.5 / 2 / 1 x 10^n ladder from a step of about
    // the whole range and keep the first (largest) step giving >= 4 ticks.
    // That lands on 4-6 ticks except for awkward ranges (e.g. [0.05, 3.9]
    // gives 3 at step 1, then 7 at step 0.5), where the finer step wins.
    constexpr double LADDER[] = {10.0, 5.0, 2.5, 2.0, 1.0};
    double           mag      = std::pow(10.0, std::ceil(std::log10(range)));
    double           best     = mag;
    bool             found    = false;
    for (int decade = 0; decade < 4 && !found; ++decade, mag /= 10.0)
    {
        for (double m : LADDER)
        {
            const double step = m * mag / 10.0;
            if (count_for(step) >= 4)
            {
                best  = step;
                found = true;
                break;
            }
        }
    }
    const double first = std::ceil(vmin / best - 1e-9) * best;
    for (int i = 0; i < 12; ++i)
    {
        const double v = first + best * i;
        if (v > vmax + best * 1e-9)
            break;
        ticks.push_back({v, format_tick(v, best)});
    }
    const bool plain = std::none_of(
        ticks.begin(),
        ticks.end(),
        [&](const Tick& t)
        { return std::abs(t.value) >= best * 1e-6 && needs_shared_exponent(t.value); });
    if (plain || !shared)
        return ticks;

    std::vector<double> values;
    for (const Tick& t : ticks)
        values.push_back(t.value);
    const TickFormat fmt = choose_tick_format(values, best, vmin, vmax);
    for (Tick& t : ticks)
        t.label = format_tick_label(t.value, fmt);
    *shared = format_tick_offset(fmt);
    return ticks;
}

// A colorbar as drawn: its bar, ticks (short lines to the right of the bar with
// a label after them).  AxesBase::colorbar_label() goes at label_center().
struct PlacedTick
{
    double      y = 0.0;
    std::string label;
};
struct Colorbar
{
    Source                  source;
    Rect                    bar;
    std::vector<PlacedTick> ticks;
    std::string             shared_label;   // "×10⁵" for all ticks: above the bar's left edge
};

// The colorbar of an axes that wants one and has room for it.
inline std::optional<Colorbar> layout(const AxesBase& axes)
{
    if (!axes.colorbar_visible())
        return std::nullopt;
    auto       source = find_source(axes);
    const Rect bar =
        bar_rect(axes.viewport(), dynamic_cast<const Axes3D*>(&axes) != nullptr, axes.text_scale());
    if (!source || bar.h < 4.0f)
        return std::nullopt;
    Colorbar     out{std::move(*source), bar, {}, {}};
    const double range = out.source.vmax - out.source.vmin;
    for (auto& tick : compute_ticks(out.source.vmin, out.source.vmax, &out.shared_label))
    {
        const double t = range != 0.0 ? (tick.value - out.source.vmin) / range : 0.5;
        out.ticks.push_back(
            {bar.y + (1.0 - std::clamp(t, 0.0, 1.0)) * bar.h, std::move(tick.label)});
    }
    return out;
}

}   // namespace spectra::colorbar_layout
