#pragma once

// The window's Timeline moves through the log of the figure on screen: it runs over the time the
// log covers, and its playhead is a time in the log.  Given back when no log is shown.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "adapters/px4/logs/px4_timeline.hpp"
#include "ui/animation/timeline_editor.hpp"

namespace spectra::px4
{

class Px4LogPlayhead
{
   public:
    struct Shown
    {
        double t{0.0};         // log time, seconds
        bool   moved{false};   // since the last frame
    };

    // Once per frame.  `log_id` and `span` are those of the log shown, null when there is none
    // (or the Timeline is closed).  `text` writes a log time as the plots do.
    std::optional<Shown> update(TimelineEditor&                    timeline,
                                uint32_t                           log_id,
                                const std::optional<Px4TimeSpan>&  span,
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
            before_ = timeline.duration();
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
        timeline.set_time_text([first = span->first_s, text = std::move(text)](float t)
                               { return text(first + static_cast<double>(t)); });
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
    }

   private:
    std::optional<uint32_t> log_;   // whose time the timeline runs over
    float                   before_{0.0f};
    float                   last_{0.0f};
};

}   // namespace spectra::px4
