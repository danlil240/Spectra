#pragma once

#include <algorithm>

namespace spectra
{

// Seconds of the start speed that a glide covers between @p from and @p to
// seconds after its start, when it slows down as (1 - t)^2 over @p duration.
// The whole glide covers duration / 3, however many frames it is drawn in.
inline double glide_travel(double from, double to, double duration)
{
    if (!(duration > 0.0))
        return 0.0;
    const auto left = [duration](double at)
    {
        const double r = 1.0 - std::clamp(at / duration, 0.0, 1.0);
        return r * r * r;
    };
    return duration / 3.0 * (left(from) - left(to));
}

}   // namespace spectra
