#pragma once

// The window's Timeline moves through the log of the figure on screen: it runs over the time the
// log covers, and its playhead is a time in the log.  Given back when no log is shown.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "adapters/px4/logs/px4_timeline.hpp"
#include "adapters/px4/ui/px4_log_view.hpp"
#include "ui/animation/timeline_editor.hpp"

namespace spectra::px4
{

// The flight modes and events that the plots of `figure` show, for the Timeline.
inline std::vector<TimelineEditor::Mark> timeline_marks(const Px4LogView& log, Figure& figure)
{
    std::vector<TimelineEditor::Mark> out;
    const auto                        span = px4_log_time_span(log.fields().reader());
    if (!span)
        return out;
    const auto add = [&](double t0, double t1, const Series& drawn, const std::string& name)
    {
        out.push_back({static_cast<float>(t0 - span->first_s),
                       static_cast<float>(t1 - span->first_s),
                       drawn.color(),
                       name});
    };
    for (const Axes* ax : log.time_axes(figure))
    {
        for (const auto& [mode, band] : log.mode_bands(*ax))
            add(mode->t0, mode->t1, *band, mode->name);
        for (const auto& event : log.event_marks(*ax))
            add(event.t0, event.t1, *event.mark, event.mark->label());
        if (!out.empty())
            break;
    }
    return out;
}

class Px4LogPlayhead
{
   public:
    struct Shown
    {
        double t{0.0};         // log time, seconds
        bool   moved{false};   // since the last frame
    };

    // Once per frame.  `log_id` and `span` are those of the log shown, null when there is none
    // (or the Timeline is closed).  `offset` is the log time where the plots have their zero, and
    // `text` writes a time of the plots.
    std::optional<Shown> update(TimelineEditor&                    timeline,
                                uint32_t                           log_id,
                                const std::optional<Px4TimeSpan>&  span,
                                double                             offset,
                                std::function<std::string(double)> text)
    {
        if (!span || !(span->last_s > span->first_s))
        {
            release(timeline);
            return std::nullopt;
        }
        const auto length = static_cast<float>(span->last_s - span->first_s);
        const bool taken  = !log_ || *log_ != log_id;
        if (!log_)
        {
            before_ = timeline.duration();
            speed_  = timeline.playback_speed();
        }
        if (taken)
        {
            log_  = log_id;
            last_ = 0.0f;
            timeline.stop();
        }
        if (timeline.duration() != length)
        {
            timeline.set_duration(length);
            timeline.set_view_range(0.0f, length);
        }
        const double zero = span->first_s - offset;
        timeline.set_recorded(true, zero);
        timeline.set_time_text([zero, text = std::move(text)](float t)
                               { return text(zero + static_cast<double>(t)); });
        const float at    = timeline.playhead();
        const bool  moved = !taken && at != last_;
        last_             = at;
        return Shown{span->first_s + static_cast<double>(at), moved};
    }

    void release(TimelineEditor& timeline)
    {
        if (!log_)
            return;
        log_.reset();
        timeline.stop();
        timeline.set_duration(before_);
        timeline.set_view_range(0.0f, before_);
        timeline.set_time_text({});
        timeline.set_recorded(false);
        timeline.set_marks({});
        timeline.set_playback_speed(speed_);
    }

   private:
    std::optional<uint32_t> log_;   // whose time the timeline runs over
    float                   before_{0.0f};
    float                   speed_{1.0f};
    float                   last_{0.0f};
};

}   // namespace spectra::px4
