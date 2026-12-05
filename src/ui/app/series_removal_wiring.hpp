#pragma once

// Which series-removed callback an axes ends up with.
//
// Two parties install one: the renderer, a GPU-only fallback, on any axes it
// draws that has none; and the window, one that also drops UI references to
// the series (data tips, hover state).  Axes made during a frame (a new
// figure, a first subplot) are drawn before the window wires them on the next
// frame, so the window must replace the renderer's fallback, not only fill
// axes that have none.  A data tip on a series of such an axes otherwise
// outlives the series and reads freed memory.

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "render/renderer.hpp"

namespace spectra
{

// True when @p ax has no series-removed callback, or only the renderer's.
inline bool wants_window_series_callback(const AxesBase& ax)
{
    return !ax.has_series_removed_callback()
           || Renderer::is_series_removed_fallback(ax.series_removed_callback());
}

// Installs @p cb on every axes of @p fig (2D, twins and 3D) that
// wants_window_series_callback().
inline void wire_series_removed_callbacks(Figure& fig, const AxesBase::SeriesRemovedCallback& cb)
{
    auto wire = [&cb](AxesBase* ax)
    {
        if (ax && wants_window_series_callback(*ax))
            ax->set_series_removed_callback(cb);
    };
    for (auto& ax : fig.axes())
    {
        wire(ax.get());
        if (ax)
            wire(ax->twin());
    }
    for (auto& ax : fig.all_axes())
        wire(ax.get());
}

}   // namespace spectra
