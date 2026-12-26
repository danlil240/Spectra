#pragma once

// Which samples of a series are beyond its limits (Series::value_limits()).  The
// one rule for the renderer, the exports and the list of violations.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <spectra/series.hpp>

namespace spectra
{

enum class LimitLevel : std::uint8_t
{
    Normal,
    Warning,
    Alarm,
};

/// The level of value @p y.  A value on a limit is not beyond it, NaN is normal.
inline LimitLevel limit_level(const ValueLimits& l, double y)
{
    if ((l.alarm_high && y > *l.alarm_high) || (l.alarm_low && y < *l.alarm_low))
        return LimitLevel::Alarm;
    if ((l.warning_high && y > *l.warning_high) || (l.warning_low && y < *l.warning_low))
        return LimitLevel::Warning;
    return LimitLevel::Normal;
}

/// The values from lo to hi, all of one level.
struct LimitBand
{
    double     lo    = -std::numeric_limits<double>::infinity();
    double     hi    = std::numeric_limits<double>::infinity();
    LimitLevel level = LimitLevel::Normal;
};

/// All values, in bands from the lowest to the highest: one when there is no limit.
struct LimitBands
{
    std::array<LimitBand, 5> list;
    std::size_t              count = 0;

    [[nodiscard]] const LimitBand* begin() const { return list.data(); }
    [[nodiscard]] const LimitBand* end() const { return list.data() + count; }
};

inline LimitBands limit_bands(const ValueLimits& l)
{
    constexpr double      INF = std::numeric_limits<double>::infinity();
    std::array<double, 5> cuts{l.alarm_low.value_or(INF),
                               l.warning_low.value_or(INF),
                               l.warning_high.value_or(INF),
                               l.alarm_high.value_or(INF),
                               INF};
    std::sort(cuts.begin(), cuts.end());

    LimitBands out;
    double     lo = -INF;
    for (const double hi : cuts)
    {
        if (!(lo < hi))
            continue;   // two limits at one value, or none
        // A value inside it, for its level.
        const double     inside = lo > -INF  ? std::nextafter(lo, hi)
                                  : hi < INF ? std::nextafter(hi, lo)
                                             : 0.0;
        const LimitLevel level  = limit_level(l, inside);
        if (out.count > 0 && out.list[out.count - 1].level == level)
            out.list[out.count - 1].hi = hi;
        else
            out.list[out.count++] = {lo, hi, level};
        lo = hi;
    }
    return out;
}

/// True for the series that limits have an effect on: 2D lines and scatters, but not
/// reference lines.
bool takes_limits(const Series& s);
/// True when it also has limits.
bool checks_limits(const Series& s);

}   // namespace spectra
