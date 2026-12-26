#pragma once

// Where the strips of StateSeries stand.  They are laid out in pixels, whatever the y
// axis shows: at the bottom of a plot with other data, one row above the other, or
// higher when a plot holds nothing else.  The renderer, the SVG / PDF export, the
// hover, the y axis and the subplot layout all ask here.

#include <spectra/axes.hpp>
#include <spectra/series_states.hpp>
#include <vector>

namespace spectra
{

struct StateStrip
{
    const StateSeries* series = nullptr;
    Rect               row;   // figure pixels
};

// True when the axes (with its twin) holds state series and no other data, shown or not.
// Reference lines and what else is left out of the automatic range do not count.
bool only_state_strips(const Axes& axes);

// The rows of the visible state series of `axes` in its viewport, the first on top.
// Those of a twin stand above its host's.  Empty when there are none.
std::vector<StateStrip> state_strips(const Axes& axes);

// Height the plot of an axes with only strips wants, in pixels; 0 for any other.
float state_plot_height(const Axes& axes, float text_scale);

// Leaves room for the strips below the data in an automatic y range.
AxisLimits with_strip_room(const Axes& axes, AxisLimits y);

}   // namespace spectra
