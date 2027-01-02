#include "ui/data/time_axis.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include "core/computed_from.hpp"
#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"

namespace spectra
{

namespace
{

using Stored = detail::StoredSamples;

// Smallest absolute x of the series on `ax`; NaN when there is no data.
double min_x(const Axes& ax)
{
    double lo = std::numeric_limits<double>::quiet_NaN();
    for (const auto& s : ax.series())
    {
        if (!s || s->is_reference_line())   // a horizontal one starts far to the left
            continue;
        const data::SampleView x = times_of(*s);
        for (size_t i = 0; i < x.size(); ++i)
        {
            if (!std::isfinite(x[i]))
                continue;
            const double abs_x = x[i] + s->x_offset();
            if (!(lo <= abs_x))
                lo = abs_x;
        }
    }
    return lo;
}

void shift_series(Axes& ax, double delta)
{
    if (delta == 0.0)
        return;
    for (auto& s : ax.series_mut())
    {
        if (s)
            Stored::source_x_offset(*s, Stored::source_x_offset(*s) + delta);
    }
}

// The marked ranges stay where they are in the data.
void move_marked_ranges(Axes& ax, double unit, double delta)
{
    std::vector<MarkedRange> ranges = ax.marked_ranges();
    for (MarkedRange& r : ranges)
    {
        r.start = r.start * unit + delta;
        r.end   = r.end * unit + delta;
    }
    ax.marked_ranges(std::move(ranges));
}

std::vector<double> scaled(const data::SampleView& stored, double offset, double unit)
{
    std::vector<double> x(stored.size());
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = (stored[i] + offset) * unit;
    return x;
}

// x values of a line or scatter times `unit`.
template <typename S>
void scale_x(S& s, double unit)
{
    const data::SampleView stored = detail::stored_x(s);
    const double           offset = Stored::source_x_offset(s);
    if (s.is_reference_line() && stored.size() > 1 && stored[0] != stored[stored.size() - 1])
        return;   // horizontal
    s.set_x(std::span<const double>(scaled(stored, offset, unit)));
    s.time_shift(s.time_shift() * unit);
}

// Unix times in ms, us or ns on `ax` become seconds.  Returns the factor.
double use_seconds(Axes& ax)
{
    const double unit = epoch_unit(min_x(ax));
    if (unit == 1.0)
        return unit;
    for (auto& s : ax.series_mut())
    {
        if (s && !s->computed_from().empty())
            s->set_computed_from(computed_from_scaled(s->computed_from(), unit));
        if (auto* line = dynamic_cast<LineSeries*>(s.get()))
            scale_x(*line, unit);
        else if (auto* scatter = dynamic_cast<ScatterSeries*>(s.get()))
            scale_x(*scatter, unit);
        else if (auto* states = dynamic_cast<StateSeries*>(s.get()))
        {
            states->set_data(scaled(times_of(*states), Stored::source_x_offset(*states), unit),
                             scaled(states->columns().y(), 0.0, 1.0),
                             states->state_names());
            states->time_shift(states->time_shift() * unit);
        }
    }
    return unit;
}

}   // namespace

data::SampleView times_of(const Series& series)
{
    if (const auto* states = dynamic_cast<const StateSeries*>(&series))
        return states->columns().x();
    return detail::stored_x(series);
}

double epoch_unit(double t)
{
    // Seconds stay below 1e11 until the year 5138; the other units pass their
    // limit in 1973.
    if (t >= 1e17)
        return 1e-9;
    if (t >= 1e14)
        return 1e-6;
    return t >= 1e11 ? 1e-3 : 1.0;
}

void to_axis_time(const Axes& ax, std::vector<double>& x)
{
    const Axes&  plot   = ax.is_twin() ? *ax.twin_host() : ax;
    const bool   dates  = plot.xaxis_datetime();
    const double origin = dates ? 0.0 : plot.xaxis_time_origin();
    const auto   first  = std::ranges::find_if(x, [](double v) { return std::isfinite(v); });
    if (first == x.end() || (!dates && origin == 0.0))
        return;
    const double unit = epoch_unit(*first);
    if ((unit == 1.0 && origin == 0.0) || *first * unit < EPOCH_SECONDS_MIN)
        return;
    for (double& v : x)
        v = v * unit - origin;
}

void set_x_axis_datetime(const std::vector<Axes*>& axes, bool on)
{
    // Limits are read before anything moves: axes that share their x axis
    // pass a new limit on to each other.
    std::vector<Axes*>      changed;
    std::vector<AxisLimits> limits;
    std::vector<double>     units;
    for (Axes* ax : axes)
    {
        if (ax && ax->xaxis_datetime() != on)
        {
            changed.push_back(ax);
            limits.push_back(ax->x_limits());
        }
    }
    if (changed.empty())
        return;
    for (size_t i = 0; i < changed.size(); ++i)
    {
        const double unit = on ? use_seconds(*changed[i]) : 1.0;
        units.push_back(unit);
        limits[i] = {limits[i].min * unit, limits[i].max * unit};
    }

    // Raw epoch seconds ("1.7e9") say nothing: leaving date/time, count from
    // the first sample (one origin for all the axes, so they stay aligned).
    double first = std::numeric_limits<double>::quiet_NaN();
    if (!on)
    {
        for (const Axes* ax : changed)
        {
            const double lo = min_x(*ax);
            if (std::isfinite(lo) && !(first <= lo))
                first = lo;
        }
    }
    const bool rebase = !on && std::isfinite(first) && first >= EPOCH_SECONDS_MIN;

    std::vector<double> deltas;
    for (size_t i = 0; i < changed.size(); ++i)
    {
        Axes*  ax    = changed[i];
        double delta = 0.0;
        if (on)
        {
            delta = ax->xaxis_time_origin();   // back to absolute time
            ax->xaxis_time_origin(0.0);
        }
        else if (rebase)
        {
            delta = -first;
            ax->xaxis_time_origin(first);
        }
        shift_series(*ax, delta);
        move_marked_ranges(*ax, units[i], delta);
        ax->xaxis_datetime(on);
        if (on && ax->xlabel() == "Time (s)")
            ax->xlabel("Time");
        else if (!on && ax->xlabel() == "Time")
            ax->xlabel("Time (s)");
        deltas.push_back(delta);
    }
    for (size_t i = 0; i < changed.size(); ++i)
    {
        if ((deltas[i] != 0.0 || units[i] != 1.0) && std::isfinite(limits[i].min)
            && std::isfinite(limits[i].max))
            changed[i]->xlim(limits[i].min + deltas[i], limits[i].max + deltas[i]);
    }
}

void set_x_axis_datetime(Axes& ax, bool on)
{
    set_x_axis_datetime(std::vector<Axes*>{&ax}, on);
}

bool has_unix_times(const Axes& ax)
{
    const double origin = ax.xaxis_time_origin();
    const double first  = min_x(ax) + origin;
    if (ax.xaxis_datetime() || !(first * epoch_unit(first) >= EPOCH_SECONDS_MIN))
        return false;
    return origin == 0.0
           || std::ranges::all_of(ax.series(),
                                  [](const auto& s)
                                  {
                                      if (!s || s->is_reference_line())
                                          return true;
                                      const auto b = parse_data_binding(s->data_binding());
                                      return b && b->scheme != BindingScheme::Csv;
                                  });
}

double log_time_shift(Axes& ax, double first_time)
{
    if (ax.xaxis_datetime())
        return 0.0;
    const bool unix_time = first_time >= EPOCH_SECONDS_MIN;
    // Series of a layout wait for their data without samples.
    if (std::ranges::all_of(ax.series(), [](const auto& s) { return !s || times_of(*s).empty(); }))
    {
        ax.xaxis_time_origin(unix_time ? first_time : 0.0);
        return ax.xaxis_time_origin();
    }
    const double origin = ax.xaxis_time_origin();
    if (!unix_time)
        return origin >= EPOCH_SECONDS_MIN ? 0.0 : origin;   // seconds since boot
    if (origin != 0.0 || min_x(ax) >= EPOCH_SECONDS_MIN)
        return origin;
    // Beside seconds since boot: from its own start, as the fields of it that are there.
    for (const auto& s : ax.series())
        if (s && !times_of(*s).empty() && -Stored::source_x_offset(*s) >= EPOCH_SECONDS_MIN)
            return -Stored::source_x_offset(*s);
    return first_time;
}

}   // namespace spectra
