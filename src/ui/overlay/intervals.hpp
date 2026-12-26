#pragma once

// intervals.hpp — a stretch of samples in which something is so: a series is beyond a
// limit (limit_monitor.hpp), a condition holds (event_search.hpp).

#include <cmath>
#include <cstddef>

namespace spectra
{

/// From the first sample in it to the first one after it.
struct Interval
{
    bool        active  = false;   // the samples ended before it did
    double      start   = 0.0;     // x
    double      end     = 0.0;     // x; active: of the last sample
    double      peak    = 0.0;     // the value farthest out
    double      peak_x  = 0.0;
    std::size_t samples = 0;

    [[nodiscard]] double duration() const { return end > start ? end - start : start - end; }

    /// Its first sample is the next one to add().
    void open(double x, double y)
    {
        active = true;
        start = end = peak_x = x;
        peak                 = y;
    }
    /// @p high: the highest value is the peak, not the lowest.  A missing one (NaN) is none.
    void add(double x, double y, bool high)
    {
        end = x;
        ++samples;
        if (!std::isnan(y) && !(high ? peak >= y : peak <= y))
        {
            peak   = y;
            peak_x = x;
        }
    }
    /// @p x: of the first sample that is not in it any more.
    void close(double x)
    {
        end    = x;
        active = false;
    }
};

}   // namespace spectra
