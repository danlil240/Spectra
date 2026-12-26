#pragma once

// The bands of a state strip (core/state_strips.hpp) as the renderer and the vector
// export draw them.

#include <functional>
#include <spectra/color.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <vector>

#include "core/state_strips.hpp"
#include "draw/data_map.hpp"

namespace spectra
{

struct StateBand
{
    Rect box;   // inside the plot area
    int  state = 0;
};

// The bands of a strip in view, from one side to the other.  No more than one for every
// two pixels, however many there are: a short state is drawn wide enough to be seen and
// covers what follows it there.  `whole_pixels`: with edges on pixels.
std::vector<StateBand> state_bands(const StateStrip& strip,
                                   const DataMap2D&  map,
                                   bool              whole_pixels);

// True when a name of this width fits inside the band.
bool state_name_fits(const StateBand& band, float width, float line_height);

// The colour a state is drawn in on `background`, and the one of a name on it.
Color state_fill(const Color& state, const Color& background);
Color state_ink(const Color& fill, const Color& text);

// The first few states for a small sample of a strip (legends).
std::vector<Color> state_sample(const StateSeries& s, const Color& background);

}   // namespace spectra
