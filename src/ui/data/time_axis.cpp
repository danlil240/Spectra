#include "ui/data/time_axis.hpp"

#include <cmath>
#include <limits>
#include <span>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

namespace spectra
{

namespace
{

// Smallest absolute x of the series on `ax`; NaN when there is no data.
double min_x(const Axes& ax)
{
    double lo = std::numeric_limits<double>::quiet_NaN();
    for (const auto& s : ax.series())
    {
        if (!s)
            continue;
        std::span<const float> x;
        if (const auto* line = dynamic_cast<const LineSeries*>(s.get()))
            x = line->x_data();
        else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(s.get()))
            x = scatter->x_data();
        for (float v : x)
        {
            if (!std::isfinite(v))
                continue;
            const double abs_x = static_cast<double>(v) + s->x_offset();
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
            s->x_offset(s->x_offset() + delta);
    }
}

}   // namespace

void shift_x_axis(Axes& ax, double delta)
{
    if (delta == 0.0)
        return;
    const AxisLimits xl = ax.x_limits();
    shift_series(ax, delta);
    if (std::isfinite(xl.min) && std::isfinite(xl.max))
        ax.xlim(xl.min + delta, xl.max + delta);
}

void set_x_axis_datetime(const std::vector<Axes*>& axes, bool on)
{
    // Limits are read before anything moves: axes that share their x axis
    // pass a new limit on to each other.
    std::vector<Axes*>      changed;
    std::vector<AxisLimits> limits;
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
    for (Axes* ax : changed)
    {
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
        ax->xaxis_datetime(on);
        if (on && ax->xlabel() == "Time (s)")
            ax->xlabel("Time");
        else if (!on && ax->xlabel() == "Time")
            ax->xlabel("Time (s)");
        deltas.push_back(delta);
    }
    for (size_t i = 0; i < changed.size(); ++i)
    {
        if (deltas[i] != 0.0 && std::isfinite(limits[i].min) && std::isfinite(limits[i].max))
            changed[i]->xlim(limits[i].min + deltas[i], limits[i].max + deltas[i]);
    }
}

void set_x_axis_datetime(Axes& ax, bool on)
{
    set_x_axis_datetime(std::vector<Axes*>{&ax}, on);
}

double log_time_shift(Axes& ax, double first_time)
{
    if (ax.xaxis_datetime())
        return 0.0;
    if (ax.series().empty())
        ax.xaxis_time_origin(first_time >= EPOCH_SECONDS_MIN ? first_time : 0.0);
    return ax.xaxis_time_origin();
}

}   // namespace spectra
