#pragma once

// What the mouse wheel does on a ROS plot.
//
// A live plot: the wheel sets the time window of all plots and nothing else.
// With Shift, or over the Y axis labels, it zooms Y of the plot under the
// pointer.  A paused plot is zoomed around the pointer in both directions, or
// in Y alone under the same two conditions.

#include <spectra/axes.hpp>

namespace spectra::adapters::ros2
{

enum class PlotWheelAction
{
    None,
    TimeWindow,   // change the shared time window; Y is left alone
    ZoomY,        // zoom Y of the plot; the time window is left alone
    ZoomBoth,     // zoom X and Y around the pointer
};

// `on_plot`: the pointer is inside a plot.  `on_y_axis`: it is over the Y axis
// labels of one.  `paused`: that plot does not follow the live data.
inline PlotWheelAction plot_wheel_action(bool on_plot, bool on_y_axis, bool shift, bool paused)
{
    if (!on_plot && !on_y_axis)
        return PlotWheelAction::None;
    if (!on_plot || shift)
        return PlotWheelAction::ZoomY;
    return paused ? PlotWheelAction::ZoomBoth : PlotWheelAction::TimeWindow;
}

// The limits scaled by `factor` around the value `fraction` of the way up.
inline AxisLimits zoomed_limits(const AxisLimits& limits, double fraction, double factor)
{
    const double anchor = limits.min + fraction * (limits.max - limits.min);
    return {anchor - (anchor - limits.min) * factor, anchor + (limits.max - anchor) * factor};
}

}   // namespace spectra::adapters::ros2
