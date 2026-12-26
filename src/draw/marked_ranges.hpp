#pragma once

// The marked ranges of a 2D axes (Axes::marked_ranges()) as bands in figure pixels, for
// the renderer and the vector export.

#include <cstddef>
#include <vector>

#include <spectra/axes.hpp>

#include "draw/axes_labels.hpp"
#include "draw/data_map.hpp"

namespace spectra
{

struct MarkedBand
{
    static constexpr float FILL_OPACITY = 0.14f;   // of the band in its colour
    static constexpr float EDGE_OPACITY = 0.7f;    // of the lines at its two ends

    std::size_t index = 0;              // in Axes::marked_ranges()
    float       x0 = 0.0f, x1 = 0.0f;   // cut off at the plot's edges
    bool        starts = false;         // its start is in the plot, at x0
    bool        ends   = false;         // its end, at x1
    Color       color;
    PlacedText  name;   // empty: there is no room for it
};

/// The ranges that are in view, in order of Axes::marked_ranges().  @p usual: the colour
/// of those without one.  @p font: of the names.
std::vector<MarkedBand> marked_bands(const Axes&        axes,
                                     const DataMap2D&   map,
                                     const Color&       usual,
                                     const TextMeasure& font);

}   // namespace spectra
