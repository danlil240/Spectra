// topic_live_view.hpp — the live time window of an axes that shows topics.
//
// Used by both topic paths (InprocTopicServer and the daemon's FigureStore) on
// the thread that owns the axes.

#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

#include <vector>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "core/datetime_ticks.hpp"
#include "core/stored_samples.hpp"
#include "core/time_zone.hpp"

namespace spectra::daemon
{

enum class LiveView
{
    AllData,   // no live window: the view fits all samples
    Kept,      // the axes had a live window already; it stays as it is
    Started,   // the live window was turned on
};

// What of a topic decides how it opens (TopicRegistry::shape_of()).
struct TopicShape
{
    bool                      runs_forward = true;   // x goes on as time does
    std::optional<AxisLimits> y;                     // range of the retained samples
};

// A topic was put on @p ax: show its latest @p seconds and follow new samples.
// Nothing changes for an axes with a live window, for seconds <= 0 ("all
// data"), or when the topic's x does not run forward.  Y limits of the plot's
// own stay when the topic is within them.
inline LiveView start_live_view(Axes& ax, float seconds, const TopicShape& topic)
{
    if (ax.has_presented_buffer())
        return LiveView::Kept;
    if (!(seconds > 0.0f) || !topic.runs_forward)
        return LiveView::AllData;
    const auto y       = ax.explicit_ylim();
    const bool y_shows = y && !ax.topic_auto_zoom() && topic.y
                         && std::min(y->min, y->max) <= topic.y->min
                         && std::max(y->min, y->max) >= topic.y->max;
    ax.set_topic_auto_zoom(false);
    ax.presented_buffer(seconds);
    if (!y_shows)
        ax.clear_ylim();
    return LiveView::Started;
}

// To call before the first sample of a topic, at @p x, goes on @p ax.  A plot without
// data whose x is Unix time in seconds becomes one of dates, and with it those that
// share its x axis.  True if it did.
inline bool start_date_axis(Figure& fig, Axes& ax, double x)
{
    constexpr double MILLISECONDS_MIN = 1.0e11;   // the year 5138 in seconds
    if (!(x >= EPOCH_SECONDS_MIN && x < MILLISECONDS_MIN) || ax.is_twin())
        return false;
    std::vector<Axes*> plots = ax.shared_x_axes();
    plots.push_back(&ax);
    const auto taken = [](const Axes* a)
    {
        return a->xaxis_datetime() || a->xaxis_time_origin() != 0.0
               || a->xscale() != ScaleType::Linear
               || std::ranges::any_of(a->series(),
                                      [](const auto& s)
                                      { return s && !spectra::detail::stored_x(*s).empty(); });
    };
    if (std::ranges::any_of(plots, taken))
        return false;
    use_default_time_zone(fig);
    for (Axes* a : plots)
        a->xaxis_datetime(true);
    return true;
}

// Let the live window of @p ax end at @p newest_x, the newest x its topics
// published, when data further right would hold it back: a static curve, or
// the samples from before a publisher started again.  True if it moved.
inline bool keep_newest_in_view(Axes& ax, double newest_x)
{
    if (!ax.has_presented_buffer() || !std::isfinite(newest_x))
        return false;
    // An edge set before stays set, so it must move with the samples.
    const auto edge = ax.presented_buffer_right_edge();
    const auto head = ax.presented_buffer_head();
    if (edge ? *edge == newest_x : !head || *head <= newest_x)
        return false;
    ax.set_presented_buffer_right_edge(newest_x);
    return true;
}

}   // namespace spectra::daemon
