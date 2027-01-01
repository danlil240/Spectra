#pragma once

// The parts of a series beyond its limits, in another colour: what it draws is
// drawn once per band of values, each time cut off at the edges of the band
// (SeriesPrimitive::band).  The bands meet and do not overlap, so a translucent
// line looks the same in all of them, and a line changes colour where it crosses
// the limit, whatever samples an output left out.

#include <algorithm>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "core/value_limits.hpp"
#include "draw/data_map.hpp"
#include "draw/series_draws.hpp"

namespace spectra
{

struct LimitColors
{
    Color warning;
    Color alarm;
};

/// The colours for the parts of a curve drawn in @p series beyond its limits: @p warning and
/// @p alarm, each in a lighter or darker shade when it could be taken for @p series.  Such a
/// shade is not that of the other one.
LimitColors limit_colors(const Color& warning,
                         const Color& alarm,
                         const Color& series,
                         const Color& canvas);

/// Splits what @p series draws (@p draws, from its module) at its limits.
/// Leaves it as it is when it has none.
void split_at_limits(const Series& series, const LimitColors& colors, SeriesDraws& draws);

/// Where a band is in the plot area, top to bottom.  Empty (top >= bottom) when
/// it is out of view.
struct BandRows
{
    double top    = 0.0;
    double bottom = 0.0;

    [[nodiscard]] bool empty() const { return !(top < bottom); }
};

inline BandRows band_rows(const DataMap2D& map, const LimitBand& band)
{
    // Either end may be the upper one: the axis can be inverted.
    const double a    = map.map_y(band.lo);
    const double b    = map.map_y(band.hi);
    const double low  = map.vp_y;
    const double high = low + map.vp_h;
    return {std::clamp(std::min(a, b), low, high), std::clamp(std::max(a, b), low, high)};
}

}   // namespace spectra
