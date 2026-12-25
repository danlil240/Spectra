#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace spectra::detail
{

// Smallest and largest finite value; {inf, -inf} if there is none.
inline std::pair<double, double> finite_range(std::span<const double> values)
{
    constexpr double INF = std::numeric_limits<double>::infinity();

    // In lanes, so that the loop can be vectorised.  NaN compares false.
    constexpr size_t          LANES = 8;
    std::array<double, LANES> lo;
    std::array<double, LANES> hi;
    lo.fill(INF);
    hi.fill(-INF);
    size_t i = 0;
    for (; i + LANES <= values.size(); i += LANES)
        for (size_t k = 0; k < LANES; ++k)
        {
            const double v = values[i + k];
            lo[k]          = v < lo[k] ? v : lo[k];
            hi[k]          = v > hi[k] ? v : hi[k];
        }
    for (; i < values.size(); ++i)
    {
        lo[0] = values[i] < lo[0] ? values[i] : lo[0];
        hi[0] = values[i] > hi[0] ? values[i] : hi[0];
    }
    std::pair<double, double> range = {*std::min_element(lo.begin(), lo.end()),
                                       *std::max_element(hi.begin(), hi.end())};
    if (range.first != -INF && range.second != INF)
        return range;

    // There are infinities: leave them out.
    range = {INF, -INF};
    for (double v : values)
        if (std::isfinite(v))
            range = {std::min(range.first, v), std::max(range.second, v)};
    return range;
}

// Pick the double-precision origin that the double data setters subtract
// before storing the values (logical value = origin + stored value).
//
// Returns 0 when float already represents the data well, so ordinary data
// keeps its plain values in x_data()/y_data().  When the values are large
// compared to their spread (Unix timestamps, 1e7 + small variations) it
// returns the midpoint of the finite range, so the stored offsets are small
// and keep ~24 bits of precision relative to the spread.
inline double choose_data_origin(std::span<const double> values)
{
    const auto [lo, hi] = finite_range(values);
    if (lo > hi)
        return 0.0;

    const double range   = hi - lo;
    const double max_abs = std::max(std::abs(lo), std::abs(hi));
    // While the magnitude is within 64x the spread, float rounding stays below
    // 2^-18 of the spread (far below a pixel), so no origin is needed.
    if (max_abs <= 64.0 * range)
        return 0.0;
    // Constant data that float holds exactly needs no origin either.
    if (range == 0.0 && static_cast<double>(static_cast<float>(lo)) == lo)
        return 0.0;
    return lo + 0.5 * range;
}

// Pick the origin for the first value streamed into a series through the
// double-precision append(), when the series has no origin yet.
//
// One value says nothing about the spread of the data to come, so this rule
// only looks at magnitude: values of 1000 or more (where float spacing reaches
// ~6e-5 and grows with the value) become the origin, so later points are
// stored as small float offsets from it.  Smaller values keep origin 0, so
// ordinary data keeps its plain values in x_data()/y_data().
inline double choose_stream_origin(double first_value)
{
    constexpr double STREAM_ORIGIN_MIN_ABS = 1000.0;
    if (!std::isfinite(first_value) || std::abs(first_value) < STREAM_ORIGIN_MIN_ABS)
        return 0.0;
    return first_value;
}

// The first absolute (double) value streamed into an axis that has none yet and
// no origin picks one (choose_stream_origin).  Gaps before it are no values.
inline void pick_stream_origins(double  x,
                                double  y,
                                bool    x_has_values,
                                bool    y_has_values,
                                double& x_offset,
                                double& y_offset)
{
    if (!x_has_values && x_offset == 0.0)
        x_offset = choose_stream_origin(x);
    if (!y_has_values && y_offset == 0.0)
        y_offset = choose_stream_origin(y);
}

// Doubles relative to `origin`.
inline std::vector<double> to_offsets(std::span<const double> values, double origin)
{
    std::vector<double> out(values.begin(), values.end());
    if (origin != 0.0)
        for (double& v : out)
            v -= origin;
    return out;
}

// Convert doubles to float offsets from `origin` (computed in double).
inline std::vector<float> to_float_offsets(std::span<const double> values, double origin)
{
    std::vector<float> out(values.size());
    for (size_t i = 0; i < values.size(); ++i)
        out[i] = static_cast<float>(values[i] - origin);
    return out;
}

}   // namespace spectra::detail
