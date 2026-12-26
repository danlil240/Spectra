#pragma once

#include <algorithm>
#include <memory>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <vector>

namespace spectra::detail
{

// Palette slot (Series::auto_color_index()) for a new series of `axes`.  A twin and
// its host share one colour cycle, so the two sets of lines never start on the same
// colour.
//
// The number of series there, unless a data series already has that colour: after a
// series was removed, or once the reference lines and bands of a flight log have gone
// round the palette.  Then the first colour nothing has, or else no data series.
inline int next_color_slot(const AxesBase& axes)
{
    constexpr int N = static_cast<int>(palette::default_cycle_size);
    std::set<int> by_data;
    std::set<int> by_any;
    int           count = 0;
    const auto    add   = [&](const std::vector<std::unique_ptr<Series>>& series)
    {
        for (const auto& s : series)
        {
            // Strips take the colours of their states.
            if (dynamic_cast<const StateSeries*>(s.get()))
                continue;
            ++count;
            if (!s || s->auto_color_index() < 0)
                continue;
            by_any.insert(s->auto_color_index() % N);
            if (!s->is_reference_line())
                by_data.insert(s->auto_color_index());
        }
    };
    add(axes.series());
    if (const auto* ax = dynamic_cast<const Axes*>(&axes))
    {
        if (const Axes* other = ax->is_twin() ? ax->twin_host() : ax->twin())
            add(other->series());
    }
    const auto same_color = [count](int slot) { return slot % N == count % N; };
    if (std::ranges::none_of(by_data, same_color))
        return count;
    const auto first_free = [](const std::set<int>& used)
    {
        int slot = 0;
        while (used.contains(slot))
            ++slot;
        return slot;
    };
    const int free = first_free(by_any);
    return free < N ? free : first_free(by_data);   // past N: shades of the palette
}

}   // namespace spectra::detail
