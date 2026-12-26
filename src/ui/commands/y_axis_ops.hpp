#pragma once

// y_axis_ops.hpp — put 2D series on a second (right) Y axis and back, as
// MATLAB's yyaxis / Excel's secondary axis do.
//
// The right axis is the host axes' twinx() twin.  Moving the first series to
// the right creates it; moving its last series back to the left removes it.
// A move keeps the series object itself (its data source, style, selection
// and data tips stay with it): only the axes that owns it changes.  Every
// move is one undo step; undo brings back the right axis as it was (limits,
// label, scale) when the move removed it.

#include <spectra/fwd.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ui/commands/series_ops.hpp"

namespace spectra::y_axis_ops
{

enum class Side : uint8_t
{
    Left,    // the axes' own y axis
    Right,   // its twinx() twin
};

// The side a 2D series owned by @p owner is on (Right for a twin).
Side side_of(const AxesBase* owner);

// True when the series behind @p ref can change sides: it is alive, plotted in a
// 2D axes (host or twin) of an open figure, and no strip of states.
bool can_move(const series_ops::Host& host, const series_ops::SeriesRef& ref);

// Called after the move changed a series' axes, so overlays pinned to the old
// axes (data tips) can follow it.  Not by its undo or redo: they take the
// series out and make it again by node ID (the axes' removal callbacks hear
// that).
using MovedFn = std::function<void(Series* series, Axes* from, Axes* to)>;

// Move @p series to @p side, as one undo step named @p description.  Series
// already on that side, stale refs and 3D series are skipped.  An auto-fitted
// view on either side is fitted to what it holds afterwards.  Returns the
// number of series moved.
size_t move_to_side(const series_ops::Host&                   host,
                    const std::vector<series_ops::SeriesRef>& series,
                    Side                                      side,
                    const std::string&                        description,
                    MovedFn                                   on_moved = {});

// Menu text for the toggle that moves a series on @p current to the other side.
inline const char* toggle_label(Side current)
{
    return current == Side::Right ? "Move to Left Y Axis" : "Move to Right Y Axis";
}

}   // namespace spectra::y_axis_ops
