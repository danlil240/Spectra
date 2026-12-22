#pragma once

#include <span>
#include <vector>

#include "core/pending_series_data.hpp"
#include "core/series_columns.hpp"

namespace spectra
{

// Commits into the store of a series that holds x and y, and reads it back.
inline bool commit(PendingSeriesData& pending, std::vector<float>& x, std::vector<float>& y)
{
    detail::SeriesColumns columns;
    columns.set_x(std::span<const float>(x));
    columns.set_y(std::span<const float>(y));
    double     x_offset = 0.0;
    double     y_offset = 0.0;
    const bool changed  = pending.commit(columns, x_offset, y_offset);
    x.assign(columns.x_floats().begin(), columns.x_floats().end());
    y.assign(columns.y_floats().begin(), columns.y_floats().end());
    return changed;
}

}   // namespace spectra
