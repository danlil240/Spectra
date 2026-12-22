#pragma once

// Time stamps of live plots are rounded to TIME_TICK_S.  Every series of one
// message then has exactly the same x, whatever its x_offset() is: a series
// holds doubles relative to the offset, and sums of ticks have no rounding
// error.  CSV export relies on that to put them in one row.

#include <cmath>

namespace spectra::adapters::ros2
{

// 2^-18 s (3.8 us).
inline constexpr double TIME_TICK_S = 1.0 / 262144.0;

// X value to append for a sample at `seconds` after the time origin.
inline double to_time_tick(double seconds)
{
    return std::nearbyint(seconds / TIME_TICK_S) * TIME_TICK_S;
}

}   // namespace spectra::adapters::ros2
