#pragma once

// palette_signal.hpp — a signal (a field of an open file or a live topic) as the
// command palette lists it.  The palette knows nothing about where signals come
// from: the window gives it a list and a function that plots one
// (ui/data_sidebar/palette_signals.hpp fills it from the Data panel's sources).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <spectra/color.hpp>

namespace spectra
{

struct PaletteSignal
{
    std::string name;       // "attitude/roll", "speed_rpm"
    std::string source;     // "flight.ulg"
    std::string unit;       // "" when the file does not say
    std::string disabled;   // why it cannot be plotted, "" when it can
    bool        plotted = false;
    Color       color{};   // of its series, when plotted

    // Which field it is, for the function that plots it.
    size_t   provider   = 0;
    uint64_t source_key = 0;
    uint64_t field_key  = 0;
};

enum class PaletteSignalPlace : uint8_t
{
    ActivePlot,
    NewSubplot,
};

// How well `query` finds a signal, on the scale of CommandRegistry::fuzzy_score(),
// 0 = not at all.  Every word of the query must occur in "source/name".  Lower
// than a command found as well, so a signal called grid_voltage does not take
// the place of Toggle Grid: only a signal's whole name beats a command that has
// the query as one of its words.
int palette_signal_score(const PaletteSignal& signal, std::string_view query);

// The same for any row with a name and words around it: `name` counts first, then every word of
// the query must occur in `name` or `context`.
int palette_text_score(std::string_view name, std::string_view context, std::string_view query);

// Indices of the signals `query` finds, best first; of those found equally well,
// first the ones that can be plotted, then short names.  An empty query finds
// all, in their order.
std::vector<size_t> search_palette_signals(const std::vector<PaletteSignal>& signals,
                                           std::string_view                  query);

}   // namespace spectra
