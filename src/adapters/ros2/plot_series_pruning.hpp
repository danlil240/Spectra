#pragma once

// Shared plot-series pruning for ROS live plots.
//
// Series X values come from message header.stamp (or wall clock when absent).
// Axes scroll uses wall clock via set_presented_buffer_right_edge().  When
// those time bases diverge, x_limits()-based erase_before() never intersects
// the stored samples and the series grows without bound.
//
// Live-follow mode trims relative to max(newest sample X, scroll right edge).
// A frozen (paused) view only trims samples older than the view; newer ones are kept.

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

namespace spectra::adapters::ros2
{

// Hard per-series memory cap (about 32 MB of x+y floats).
constexpr size_t kMaxPointsPerSeries = 2'000'000;

inline void prune_time_series(Series& series, Axes& axes, double prune_buffer_s, bool enabled)
{
    auto* line = dynamic_cast<LineSeries*>(&series);
    if (!line || !enabled)
        return;

    LineSeries& ls = *line;
    ls.commit_pending();

    const auto xspan = ls.x_data();
    if (xspan.empty())
        return;

    // Stored x values are offsets from x_offset(); the limits are logical values.
    const double newest = ls.x_offset() + static_cast<double>(xspan.back());
    const double buffer = std::max(0.0, prune_buffer_s);
    if (axes.is_presented_buffer_following() && axes.has_presented_buffer()
        && axes.presented_buffer_seconds() > 0.0f)
    {
        // Anchor on the latest sample and the wall-clock scroll edge so stamp/wall
        // skew cannot leave samples outside the retention window.
        const auto   xlim       = axes.x_limits();
        const double anchor_max = std::max(newest, static_cast<double>(xlim.max));
        const double window     = static_cast<double>(axes.presented_buffer_seconds());
        ls.erase_before(anchor_max - window - buffer);
        ls.erase_after(anchor_max + buffer);
    }
    else
    {
        // Frozen or user-set view (paused, panned, zoomed): trim only what is older than the view
        // plus the history buffer. Samples newer than the view's right edge are the ones that
        // arrived while the view was frozen; they must stay so that resuming shows an unbroken
        // series up to "now".
        const auto xlim = axes.x_limits();
        ls.erase_before(static_cast<double>(xlim.min) - prune_buffer_s);
    }

    // Memory cap only; the time-based erase above defines the retained span.
    ls.trim_to_max_points(kMaxPointsPerSeries);

    if (ls.is_thread_safe())
        ls.commit_pending();
}

}   // namespace spectra::adapters::ros2
