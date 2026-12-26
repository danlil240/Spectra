#include "core/whole_values.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <spectra/chunked_series.hpp>
#include <spectra/series_states.hpp>

#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"

namespace spectra::detail
{

namespace
{

// What is remembered of a series: which one, the edition of its samples, where to read
// on (the place of a fraction when it has one), and whether it had a value.
constexpr std::size_t FIELDS = 4;

bool is_whole(double v)
{
    return v == std::nearbyint(v);
}

}   // namespace

WholeValues whole_values(const std::vector<std::unique_ptr<Series>>& series,
                         std::vector<std::uint64_t>&                 read)
{
    std::vector<std::uint64_t> now;
    bool                       any    = false;
    WholeValues                result = WholeValues::Only;
    for (const auto& s : series)
    {
        // Strips of states have no y.
        if (!s || !s->visible() || s->excluded_from_autoscale() || s->is_reference_line()
            || dynamic_cast<const StateSeries*>(s.get()))
            continue;
        const auto* line    = dynamic_cast<const LineSeries*>(s.get());
        const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(s.get());
        if ((!line && !chunked && !dynamic_cast<const ScatterSeries*>(s.get()))
            || !is_whole(s->y_offset()))
            return WholeValues::None;
        if ((chunked || (line && line->draw_style() == DrawStyle::Default))
            && s->line_style() != LineStyle::None)
            result = WholeValues::BetweenPoints;

        const data::SampleView y     = chunked ? StoredSamples::y(*chunked) : stored_y(*s);
        const StreamPosition   at    = StoredSamples::position(*s);
        const std::uint64_t    end   = at.first + y.size();
        std::uint64_t          next  = at.first;
        std::uint64_t          value = 0;
        for (std::size_t i = 0; i + FIELDS <= read.size(); i += FIELDS)
            if (read[i] == s->instance_id() && read[i + 1] == at.edition && read[i + 2] <= end)
            {
                next  = std::max(next, read[i + 2]);
                value = read[i + 3];
            }
        y.for_each_run(static_cast<std::size_t>(next - at.first),
                       y.size(),
                       [&](auto run, std::size_t begin)
                       {
                           if (at.first + begin != next)
                               return;   // there is a fraction before
                           const auto stop =
                               std::ranges::find_if(run,
                                                    [&](auto stored)
                                                    {
                                                        const auto v = static_cast<double>(stored);
                                                        if (!std::isfinite(v))
                                                            return false;
                                                        value = 1;
                                                        return !is_whole(v);
                                                    });
                           next += static_cast<std::uint64_t>(stop - run.begin());
                       });
        now.insert(now.end(), {s->instance_id(), at.edition, next, value});
        any = any || value != 0;
        if (next != end)
        {
            read = std::move(now);   // the others can wait
            return WholeValues::None;
        }
    }
    read = std::move(now);
    return any ? result : WholeValues::None;
}

}   // namespace spectra::detail
