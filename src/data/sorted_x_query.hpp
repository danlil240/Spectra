#pragma once

#include <cstddef>

#include "data/sample_view.hpp"

namespace spectra
{

struct SortedXQueryRange
{
    size_t begin = 0;
    size_t end   = 0;
};

// Return the contiguous candidate range around center for monotonic X data.
// One neighbor is retained on each side so callers can preserve nearest-point
// behavior at a snap-window boundary. Small inputs stay linear to avoid binary
// search overhead.
inline SortedXQueryRange sorted_x_query_range(const data::SampleView& x,
                                              double                  center,
                                              double                  radius,
                                              size_t                  linear_threshold = 64)
{
    if (x.size() <= linear_threshold)
        return {0, x.size()};

    size_t begin = x.lower_bound(center - radius);
    size_t end   = x.upper_bound(center + radius);
    if (begin > 0)
        --begin;
    if (end < x.size())
        ++end;
    return {begin, end};
}

}   // namespace spectra
