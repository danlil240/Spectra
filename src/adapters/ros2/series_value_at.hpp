#pragma once

// Value of a plotted series at a point in time, for the number shown next to a
// series name while a bag is open (the value at the playhead, not the last
// sample of the recording).

#include <cstddef>
#include <optional>

#include "data/sample_view.hpp"

namespace spectra::adapters::ros2
{

// The last sample at or before `t` (a sample-and-hold read, as the data was
// recorded); the first sample when `t` precedes the data.  `x` must be sorted
// ascending and as long as `y`.  Empty when there is no data or the sizes differ.
inline std::optional<double> series_value_at(const data::SampleView& x,
                                             const data::SampleView& y,
                                             double                  t)
{
    if (y.empty() || x.size() != y.size())
        return std::nullopt;

    const std::size_t after = x.upper_bound(t);
    return y[after == 0 ? 0 : after - 1];
}

// Whether a series readout shows the value at the bag playhead.  Only a plot
// whose X axis is time qualifies: with a custom X field the stored x values
// are that field's samples (not timestamps, and not necessarily sorted), so
// the playhead cannot be looked up in them and the last sample is shown.
inline bool playhead_readout_applies(bool bag_open, bool bag_mode, bool time_x_axis)
{
    return bag_open && bag_mode && time_x_axis;
}

}   // namespace spectra::adapters::ros2
