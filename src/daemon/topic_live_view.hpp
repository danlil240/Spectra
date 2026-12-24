// topic_live_view.hpp — the live time window of an axes that shows topics.
//
// Used by both topic paths (InprocTopicServer and the daemon's FigureStore) on
// the thread that owns the axes.

#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

#include <spectra/axes.hpp>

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
