#include "core/state_strips.hpp"

#include <algorithm>
#include <cmath>

#include "core/axis_scale.hpp"
#include "core/axis_text_style.hpp"

namespace spectra
{

namespace
{

// Row heights in tick label font sizes, gaps in logical pixels.
constexpr float ROW_OVER_DATA  = 1.6f;
constexpr float ROW_ALONE      = 2.2f;
constexpr float MAX_ROW_ALONE  = 3.2f;
constexpr float GAP_PX         = 3.0f;
constexpr float MAX_OVER_DATA  = 0.4f;     // of the plot's height
constexpr float UNKNOWN_HEIGHT = 400.0f;   // of a plot without a place yet

// The axes whose strips share the plot of `axes`, from the bottom up.
struct Pair
{
    const Axes* host;
    const Axes* twin;   // or null
};
Pair pair_of(const Axes& axes)
{
    if (axes.is_twin())
        return {axes.twin_host(), &axes};
    return {&axes, axes.twin()};
}

struct Counts
{
    size_t states  = 0;
    size_t visible = 0;
    bool   others  = false;   // other data
};
void count(const Axes* axes, Counts& n)
{
    if (!axes)
        return;
    for (const auto& s : axes->series())
    {
        if (!s)
            continue;
        if (dynamic_cast<const StateSeries*>(s.get()))
        {
            ++n.states;
            n.visible += s->visible() ? 1 : 0;
        }
        else if (!s->excluded_from_autoscale())
        {
            n.others = true;
        }
    }
}
Counts count(const Axes& axes)
{
    Counts     n;
    const Pair pair = pair_of(axes);
    count(pair.host, n);
    count(pair.twin, n);
    return n;
}

struct Rows
{
    float height = 0.0f;
    float gap    = 0.0f;
};
Rows rows_over_data(const Axes& axes, const Counts& n, float plot_height)
{
    const AxisTextMetrics m = axis_text_metrics(axes);
    Rows        rows{.height = std::round(m.tick_px * ROW_OVER_DATA), .gap = m.px(GAP_PX)};
    const float all = static_cast<float>(n.states) * (rows.height + rows.gap);
    if (const float most = plot_height * MAX_OVER_DATA; all > most)
    {
        rows.height *= most / all;
        rows.gap *= most / all;
    }
    return rows;
}

}   // namespace

bool only_state_strips(const Axes& axes)
{
    const Counts n = count(axes);
    return n.states > 0 && !n.others;
}

std::vector<StateStrip> state_strips(const Axes& axes)
{
    const Counts n  = count(axes);
    const Rect&  vp = axes.viewport();
    if (n.visible == 0 || !(vp.w > 0.0f) || !(vp.h > 0.0f))
        return {};
    Rows rows;
    if (n.others)
    {
        rows = rows_over_data(axes, n, vp.h);
    }
    else
    {
        const AxisTextMetrics m   = axis_text_metrics(axes);
        const auto            all = static_cast<float>(n.states);
        rows.gap                  = std::min(m.px(GAP_PX), vp.h * 0.2f / all);
        rows.height = std::min(m.tick_px * MAX_ROW_ALONE, (vp.h - rows.gap) / all - rows.gap);
    }

    const Pair              pair  = pair_of(axes);
    size_t                  below = n.visible;   // rows from this one to the bottom
    std::vector<StateStrip> strips;
    for (const Axes* a : {pair.twin, pair.host})
        for (size_t i = 0; a && i < a->series().size(); ++i)
        {
            const auto* s = dynamic_cast<const StateSeries*>(a->series()[i].get());
            if (!s || !s->visible())
                continue;
            if (a == &axes)
            {
                const float y = vp.y + vp.h - static_cast<float>(below) * (rows.height + rows.gap);
                strips.push_back({s, Rect{vp.x, y, vp.w, rows.height}});
            }
            --below;
        }
    return strips;
}

float state_plot_height(const Axes& axes, float text_scale)
{
    const Counts n = count(axes);
    if (n.states == 0 || n.others)
        return 0.0f;
    const AxisTextMetrics m   = axis_text_metrics(axes.axis_style(), text_scale);
    const float           gap = m.px(GAP_PX);
    return std::round(static_cast<float>(n.states) * (m.tick_px * ROW_ALONE + gap) + gap);
}

AxisLimits with_strip_room(const Axes& axes, AxisLimits y)
{
    const Counts n = count(axes);
    if (n.visible == 0 || !n.others)
        return y;
    const float     height = axes.viewport().h > 0.0f ? axes.viewport().h : UNKNOWN_HEIGHT;
    const Rows      rows   = rows_over_data(axes, n, height);
    const double    part   = static_cast<double>(n.visible) * (rows.height + rows.gap) / height;
    const ScaleType scale  = axes.yscale();
    const double    lo     = to_axis_space(scale, y.min);
    const double    hi     = to_axis_space(scale, y.max);
    if (!std::isfinite(lo) || !std::isfinite(hi) || !(hi > lo))
        return y;
    y.min = from_axis_space(scale, lo - (hi - lo) * part / (1.0 - part));
    return y;
}

}   // namespace spectra
