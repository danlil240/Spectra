#pragma once

// filter_transform.hpp — the filters of data/filters.hpp as series transforms:
// their names and texts in the Transforms menu, the name of a filtered series,
// and the step that a layout applies again.

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "data/filters.hpp"
#include "ui/commands/series_transform.hpp"

namespace spectra
{

struct FilterInfo
{
    data::FilterKind kind;
    const char*      command;   // "transform.moving_average"
    const char*      name;      // "Moving Average"
    const char*      tooltip;
};

// In the order of the menu.
std::span<const FilterInfo> filter_infos();
const FilterInfo&           filter_info(data::FilterKind kind);

// Has a window or a frequency to ask for: its menu entry opens the dialog.
bool filter_asks(data::FilterKind kind);

// What follows the name of the source: "moving average 11", "median 0.5 s",
// "low-pass 5 Hz", "detrend".
std::string filter_suffix(const data::FilterSettings& settings);

// The step (transform_steps.hpp) for a series whose x is `seconds_per_x` seconds
// per unit: "Filter:Median:0.5:0.001", "Filter:MovingAverage:11:samples",
// "Filter:BandStop:50:2:1:both", "Filter:Detrend".
std::string filter_step(const data::FilterSettings& settings, double seconds_per_x);

// Reads what filter_step() wrote; false when it is something else.
bool parse_filter_step(const std::string&    step,
                       data::FilterSettings& settings,
                       double&               seconds_per_x);

// Why a filter could not be applied, and to which of its targets.
struct FilterRefusal
{
    std::size_t applied = 0;   // targets before the refused one
    std::string why;           // empty: all of them can
};

// The transform for apply_series_transform().  When it does not fit one of the
// targets, none is changed and `refusal` says why.
SeriesTransformSpec filter_transform_spec(const data::FilterSettings&    settings,
                                          std::shared_ptr<FilterRefusal> refusal);

}   // namespace spectra
