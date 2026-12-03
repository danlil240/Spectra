#pragma once

// Value of a plotted series at a point in time, for the number shown next to a
// series name while a bag is open (the value at the playhead, not the last
// sample of the recording).

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>

namespace spectra::adapters::ros2
{

// The last sample at or before `t` (a sample-and-hold read, as the data was
// recorded); the first sample when `t` precedes the data.  `x` must be sorted
// ascending and as long as `y`.  Empty when there is no data or the sizes differ.
inline std::optional<float> series_value_at(std::span<const float> x,
                                            std::span<const float> y,
                                            double                 t)
{
    if (y.empty() || x.size() != y.size())
        return std::nullopt;

    const auto it = std::upper_bound(x.begin(),
                                     x.end(),
                                     t,
                                     [](double value, float sample) { return value < sample; });
    if (it == x.begin())
        return y.front();
    return y[static_cast<std::size_t>(std::distance(x.begin(), it)) - 1];
}

}   // namespace spectra::adapters::ros2
