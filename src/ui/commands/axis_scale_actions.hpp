#pragma once

// axis_scale_actions.hpp — switch a 2D axis between linear and log scale from
// the GUI (inspector combo, axes context menu, axes.toggle_*_log commands).
//
// A log axis cannot show values <= 0; the renderer hides them.  The action
// counts them so the caller can tell the user ("N points <= 0 hidden").

#include <cmath>
#include <cstddef>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <string>

#include "ui/commands/undo_manager.hpp"

namespace spectra
{

inline bool axis_scale_is_log(ScaleType s)
{
    return s == ScaleType::Log10 || s == ScaleType::Log2;
}

inline const char* axis_scale_label(ScaleType s)
{
    switch (s)
    {
        case ScaleType::Linear:
            return "Linear";
        case ScaleType::Log10:
            return "Log";
        case ScaleType::Log2:
            return "Log2";
        case ScaleType::Sqrt:
            return "Sqrt";
    }
    return "Linear";
}

/// Number of finite values <= 0 on the x (or y) axis among the visible line
/// and scatter series of @p ax: the points a log axis cannot show.
inline size_t count_non_positive(const Axes& ax, bool x_axis)
{
    size_t n     = 0;
    auto   count = [&](std::span<const float> v, double offset)
    {
        for (float f : v)
        {
            const double d = offset + static_cast<double>(f);
            if (std::isfinite(d) && d <= 0.0)
                ++n;
        }
    };
    for (const auto& sp : ax.series())
    {
        if (!sp || !sp->visible() || sp->excluded_from_autoscale())
            continue;
        if (const auto* line = dynamic_cast<const LineSeries*>(sp.get()))
            count(x_axis ? line->x_data() : line->y_data(),
                  x_axis ? line->x_offset() : line->y_offset());
        else if (const auto* sc = dynamic_cast<const ScatterSeries*>(sp.get()))
            count(x_axis ? sc->x_data() : sc->y_data(), x_axis ? sc->x_offset() : sc->y_offset());
    }
    return n;
}

struct AxisScaleResult
{
    bool   changed      = false;
    size_t non_positive = 0;   // points hidden by a log scale (0 for linear)
};

/// "1,234 points <= 0 hidden on the log Y axis" ("" when none are hidden).
inline std::string non_positive_message(size_t n, bool x_axis)
{
    if (n == 0)
        return {};
    return std::to_string(n) + (n == 1 ? " point" : " points") + " \xE2\x89\xA4 0 hidden on the log "
           + (x_axis ? "X" : "Y") + " axis";
}

/// Set the x (or y) scale of @p ax with one undo step.  That axis returns to
/// autoscale so the data fills the plot in the new scale; undo restores the
/// previous scale and limits.
inline AxisScaleResult set_axis_scale(UndoManager* mgr, Axes& ax, bool x_axis, ScaleType scale)
{
    AxisScaleResult  res;
    const ScaleType  old_scale = x_axis ? ax.xscale() : ax.yscale();
    if (old_scale == scale)
        return res;
    const AxisLimits old_lim = x_axis ? ax.x_limits() : ax.y_limits();

    // Only the re-scaled axis returns to autoscale; the other keeps its view.
    if (x_axis)
    {
        ax.xscale(scale);
        ax.clear_xlim();
    }
    else
    {
        ax.yscale(scale);
        ax.clear_ylim();
    }

    res.changed = true;
    if (axis_scale_is_log(scale))
        res.non_positive = count_non_positive(ax, x_axis);

    if (mgr)
    {
        Axes* ptr = &ax;
        mgr->push(
            UndoAction{std::string(x_axis ? "X scale: " : "Y scale: ") + axis_scale_label(scale),
                       [ptr, x_axis, old_scale, old_lim]()
                       {
                           if (x_axis)
                           {
                               ptr->xscale(old_scale);
                               ptr->xlim(old_lim.min, old_lim.max);
                           }
                           else
                           {
                               ptr->yscale(old_scale);
                               ptr->ylim(old_lim.min, old_lim.max);
                           }
                       },
                       [ptr, x_axis, scale]()
                       {
                           if (x_axis)
                           {
                               ptr->xscale(scale);
                               ptr->clear_xlim();
                           }
                           else
                           {
                               ptr->yscale(scale);
                               ptr->clear_ylim();
                           }
                       }});
    }
    return res;
}

}   // namespace spectra
