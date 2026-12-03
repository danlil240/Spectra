#pragma once

// What the empty Plot Area says, and the text shown while fields are still loading.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <string>
#include <vector>

namespace spectra::adapters::ros2
{

enum class PlotEmptyKind
{
    DropHint,     // nothing plotted: drop a field here
    PickFields,   // a bag is open and nothing is plotted yet
    Loading,      // fields were asked for and are still on their way
};

// `pending_requests`: plots queued until their topic type is known.
// `loader_busy`: the bag loader is reading series.
inline PlotEmptyKind plot_empty_kind(bool   bag_open,
                                     bool   any_plot,
                                     bool   loader_busy,
                                     size_t pending_requests)
{
    if (any_plot)
        return PlotEmptyKind::DropHint;
    if (loader_busy || pending_requests > 0)
        return PlotEmptyKind::Loading;
    return bag_open ? PlotEmptyKind::PickFields : PlotEmptyKind::DropHint;
}

// "Loading /imu ... 45%": the named topics (at most `max_names`, then "+N more") and the
// loaded fraction when it is known (0..1; negative or NaN = unknown).
inline std::string plot_loading_text(const std::vector<std::string>& topics,
                                     double                          fraction,
                                     size_t                          max_names = 2)
{
    std::string names;
    for (size_t i = 0; i < topics.size() && i < max_names; ++i)
    {
        if (!names.empty())
            names += ", ";
        names += topics[i];
    }
    if (topics.size() > max_names)
        names += std::format(" +{} more", topics.size() - max_names);

    std::string text = names.empty() ? std::string("Loading") : "Loading " + names;
    if (std::isfinite(fraction) && fraction >= 0.0)
    {
        const int pct = static_cast<int>(std::lround(std::clamp(fraction, 0.0, 1.0) * 100.0));
        text += std::format(" ... {}%", pct);
    }
    else
    {
        text += " ...";
    }
    return text;
}

}   // namespace spectra::adapters::ros2
