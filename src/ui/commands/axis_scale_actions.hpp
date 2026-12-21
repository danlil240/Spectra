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

#include "ui/commands/doc_edit.hpp"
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
    return std::to_string(n) + (n == 1 ? " point" : " points")
           + " \xE2\x89\xA4 0 hidden on the log " + (x_axis ? "X" : "Y") + " axis";
}

/// Set the x (or y) scale of @p ax (an axes of @p fig) with one undo step, an
/// edit() of the figure.  That axis returns to autoscale so the data fills
/// the plot in the new scale; undo restores the previous scale and limits
/// (fixed or autoscaled, as they were).  With no @p fig the scale changes
/// with no undo step.
inline AxisScaleResult set_axis_scale(UndoManager* mgr,
                                      Figure*      fig,
                                      Axes&        ax,
                                      bool         x_axis,
                                      ScaleType    scale)
{
    AxisScaleResult res;
    if ((x_axis ? ax.xscale() : ax.yscale()) == scale)
        return res;

    // Only the re-scaled axis returns to autoscale; the other keeps its view.
    const auto change = [&ax, x_axis, scale]()
    {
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
    };
    if (fig)
        edit(mgr,
             *fig,
             std::string(x_axis ? "X scale: " : "Y scale: ") + axis_scale_label(scale),
             change);
    else
        change();

    res.changed = true;
    if (axis_scale_is_log(scale))
        res.non_positive = count_non_positive(ax, x_axis);
    return res;
}

}   // namespace spectra
