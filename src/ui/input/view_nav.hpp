#pragma once

// Pure helpers for mouse view navigation: which axes a wheel step zooms,
// the axis gutters (tick-label bands) next to an axes, and how a box-zoom
// drag is interpreted.  Toolkit-free so they can be unit-tested directly.

#include <cmath>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "core/axis_scale.hpp"

namespace spectra
{

// Modifier bits (GLFW values; SDL3 and the embed surface map onto them).
inline constexpr int VIEW_MOD_SHIFT   = 0x0001;
inline constexpr int VIEW_MOD_CONTROL = 0x0002;
inline constexpr int VIEW_MOD_ALT     = 0x0004;

// Which axes a gesture moves.
enum class ViewAxes : uint8_t
{
    Both,
    X,
    Y,
};

constexpr bool view_axes_has_x(ViewAxes a)
{
    return a != ViewAxes::Y;
}
constexpr bool view_axes_has_y(ViewAxes a)
{
    return a != ViewAxes::X;
}

// Axes a mouse-wheel zoom affects for the given modifiers:
// Shift zooms X only, Ctrl (or Alt) zooms Y only, none (or both) zooms both.
constexpr ViewAxes wheel_zoom_axes(int mods)
{
    const bool shift = (mods & VIEW_MOD_SHIFT) != 0;
    const bool y_mod = (mods & (VIEW_MOD_CONTROL | VIEW_MOD_ALT)) != 0;
    if (shift && !y_mod)
        return ViewAxes::X;
    if (y_mod && !shift)
        return ViewAxes::Y;
    return ViewAxes::Both;
}

// A wheel step (pixels) and a PageUp / PageDown (of the height that shows) on a page
// of subplots taller than the window.
inline constexpr float PAGE_WHEEL_STEP = 40.0f;
inline constexpr float PAGE_KEY_STEP   = 0.9f;

// Scroll the page of subplots down by @p pixels, as far as it goes.
inline void scroll_page(Figure& figure, float visible_height, float pixels)
{
    if (visible_height <= 0.0f || !figure.needs_scroll(visible_height))
        return;
    figure.set_scroll_offset_y(std::clamp(figure.scroll_offset_y() + pixels,
                                          0.0f,
                                          figure.content_height() - visible_height));
}

// The tick-label band ("gutter") of an axes: below the data area for X, left
// of it for Y.  Wheel and drag there act on that axis only.
enum class AxisGutter : uint8_t
{
    None,
    X,
    Y,
};

// Gutter thicknesses in pixels: the X tick labels sit in roughly the first
// 30 px below the plot, the Y tick labels in roughly 60 px to its left.
inline constexpr float AXIS_GUTTER_X_BAND = 36.0f;
inline constexpr float AXIS_GUTTER_Y_BAND = 64.0f;

// Which gutter of the data area @p vp the point (x, y) is in.  The data area
// itself and the corner below-left of it are not gutters.
inline AxisGutter hit_test_axis_gutter(const Rect& vp,
                                       double      x,
                                       double      y,
                                       float       x_band = AXIS_GUTTER_X_BAND,
                                       float       y_band = AXIS_GUTTER_Y_BAND)
{
    if (vp.w <= 0.0f || vp.h <= 0.0f)
        return AxisGutter::None;
    const double left   = vp.x;
    const double right  = static_cast<double>(vp.x) + vp.w;
    const double top    = vp.y;
    const double bottom = static_cast<double>(vp.y) + vp.h;
    if (x >= left && x <= right && y > bottom && y <= bottom + x_band)
        return AxisGutter::X;
    if (y >= top && y <= bottom && x < left && x >= left - y_band)
        return AxisGutter::Y;
    return AxisGutter::None;
}

// True when (x, y) is in the band right of the data area @p vp, where a
// right Y axis (twinx) draws its tick labels.
inline bool hit_test_right_y_gutter(const Rect& vp,
                                    double      x,
                                    double      y,
                                    float       y_band = AXIS_GUTTER_Y_BAND)
{
    if (vp.w <= 0.0f || vp.h <= 0.0f)
        return false;
    const double right  = static_cast<double>(vp.x) + vp.w;
    const double bottom = static_cast<double>(vp.y) + vp.h;
    return y >= vp.y && y <= bottom && x > right && x <= right + y_band;
}

// What a released box-zoom drag of @p dx × @p dy screen pixels does.
enum class BoxZoomKind : uint8_t
{
    None,   // too small: an accidental click, ignored
    X,      // thin, nearly horizontal band, or a thin slice as high as the plot: zoom X only
    Y,      // thin, nearly vertical band, or a thin slice as wide as the plot: zoom Y only
    XY,     // a real rectangle: zoom both axes
};

inline constexpr double BOX_ZOOM_MIN_PIXELS  = 5.0;    // shorter drags are clicks
inline constexpr double BOX_ZOOM_THIN_PIXELS = 12.0;   // a band thinner than this...
inline constexpr double BOX_ZOOM_THIN_RATIO  = 4.0;    // ...and this many times longer
inline constexpr double BOX_ZOOM_SLICE_PART  = 0.8;    // of the plot: as high or wide as it

// A drag whose short side is at most BOX_ZOOM_MIN_PIXELS, or is under
// BOX_ZOOM_THIN_PIXELS while the long side is BOX_ZOOM_THIN_RATIO times
// longer, zooms only the axis along its long side (it used to be dropped).
// But a band that has a width to zoom to, and is BOX_ZOOM_SLICE_PART of the plot
// (@p plot_w x @p plot_h, 0: unknown) long, is a slice: it zooms the other axis.
inline BoxZoomKind classify_box_zoom(double dx, double dy, double plot_w = 0.0, double plot_h = 0.0)
{
    const double ax = std::abs(dx);
    const double ay = std::abs(dy);
    const double lo = std::min(ax, ay);
    const double hi = std::max(ax, ay);
    if (!(hi > BOX_ZOOM_MIN_PIXELS))
        return BoxZoomKind::None;
    const bool thin =
        lo <= BOX_ZOOM_MIN_PIXELS || (lo < BOX_ZOOM_THIN_PIXELS && hi >= BOX_ZOOM_THIN_RATIO * lo);
    if (!thin)
        return BoxZoomKind::XY;
    const bool   along_x = ax >= ay;
    const double plot    = along_x ? plot_w : plot_h;
    const bool   slice = lo > BOX_ZOOM_MIN_PIXELS && plot > 0.0 && hi >= BOX_ZOOM_SLICE_PART * plot;
    return along_x != slice ? BoxZoomKind::X : BoxZoomKind::Y;
}

// Narrowest zoomed range, in ulps of its magnitude (about 1e-12 of it).
// Below a few thousand ulps one ulp is more than a fraction of a pixel, so
// tick positions, labels and the cursor readout jitter (S3-09: ticks came in
// uneven near-duplicate pairs at the old 16-ulp limit).
inline constexpr double MIN_SPAN_ULPS = 4096.0;

// Keep a zoomed range representable: never narrower than MIN_SPAN_ULPS ulps
// of its magnitude.  @p clamped (optional) reports whether the range was
// widened, i.e. the zoom hit its limit.
inline AxisLimits clamp_min_span(AxisLimits lim, bool* clamped = nullptr)
{
    const double abs_max   = std::max(std::abs(lim.min), std::abs(lim.max));
    double       min_range = abs_max * std::numeric_limits<double>::epsilon() * MIN_SPAN_ULPS;
    if (min_range < 1e-300)
        min_range = 1e-300;
    // A reversed axis (max below min) stays reversed.
    const bool clamp = std::abs(lim.max - lim.min) < min_range;
    if (clamp)
    {
        const double mid  = (lim.min + lim.max) * 0.5;
        const double half = std::copysign(min_range * 0.5, lim.max - lim.min);
        lim.min           = mid - half;
        lim.max           = mid + half;
    }
    if (clamped)
        *clamped = clamp;
    return lim;
}

// Widest zoomed view of a log axis, in decades: past it the ticks of the data
// lie in a few pixels, and soon one end of the axis is no longer a number.
inline constexpr double MAX_LOG_SPAN_DECADES = 60.0;

// Widest zoomed view of any other axis.  Data that needs more (nanoseconds
// since 1970, 1e300) can be zoomed out to this many times its own size, or its
// distance from zero.
inline constexpr double MAX_LINEAR_SPAN         = 1e15;
inline constexpr double MAX_LINEAR_SPAN_PER_FIT = 1e6;

// Stop a zoom out of the X or Y axis of @p axes at the widest useful view:
// @p zoomed when it is one, else the view before it, @p from.  @p clamped
// (optional) reports the limit.
inline AxisLimits clamp_max_span(const Axes& axes,
                                 ViewAxes    axis,
                                 AxisLimits  from,
                                 AxisLimits  zoomed,
                                 bool*       clamped = nullptr)
{
    const double span = std::abs(zoomed.max - zoomed.min);   // reversed axes too
    bool         too_wide =
        !std::isfinite(zoomed.min) || !std::isfinite(zoomed.max) || !std::isfinite(span);
    if (!too_wide && span > std::abs(from.max - from.min))
    {
        if (is_log_scale(axis == ViewAxes::X ? axes.xscale() : axes.yscale()))
        {
            too_wide = !(zoomed.min > 0.0) || !(zoomed.max > 0.0)
                       || std::abs(std::log10(zoomed.max / zoomed.min)) > MAX_LOG_SPAN_DECADES;
        }
        else if (span > MAX_LINEAR_SPAN)
        {
            AxisLimits x;
            AxisLimits y;
            axes.fitted_limits(x, y);
            const AxisLimits& fit = axis == ViewAxes::X ? x : y;
            too_wide =
                span > MAX_LINEAR_SPAN_PER_FIT
                           * std::max({fit.max - fit.min, std::abs(fit.min), std::abs(fit.max)});
        }
    }
    if (clamped)
        *clamped = too_wide;
    return too_wide ? from : zoomed;
}

// Fraction of the axis span one horizontal wheel step pans by.
inline constexpr double WHEEL_PAN_FRACTION = 0.1;

}   // namespace spectra
