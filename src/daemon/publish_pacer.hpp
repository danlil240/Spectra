#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace spectra::daemon
{

// When a figure's changes go to its windows.
//
// A change is the figure's whole document (when a property changed) plus
// its new samples.  A client can make changes much faster than a window
// draws, so a client's change goes to the windows at once only when its
// figure was not sent in the last INTERVAL; otherwise the figure waits, and
// everything else that changes in it meanwhile goes in the same update (the
// model keeps what changed since the last send).  A waiting figure goes when
// its INTERVAL is up and its windows took everything they were sent before.
// So a window that does not read has at most one update of a figure under
// way, however long it takes, and gets the newest state when it reads again.
class PublishPacer
{
   public:
    using Clock = std::chrono::steady_clock;

    static constexpr Clock::duration INTERVAL = std::chrono::milliseconds(16);

    // The time; tests set their own.
    std::function<Clock::time_point()> now = [] { return Clock::now(); };

    // Set while the backend handles a client's change (publish_to_windows()
    // may hold it back); see PublishScope.
    bool deferring = false;

    // Figure @p id changed at @p t: it waits until it is due.
    void changed(uint64_t id, Clock::time_point t)
    {
        Figure& f = figures_[id];
        if (f.waiting)
            return;
        f.waiting = true;
        f.since   = t;
    }

    // Figure @p id went to the windows at @p t (whether it waited or not).
    void sent(uint64_t id, Clock::time_point t)
    {
        Figure& f = figures_[id];
        f.waiting = false;
        f.sent    = t;
    }

    bool is_waiting(uint64_t id) const
    {
        const auto it = figures_.find(id);
        return it != figures_.end() && it->second.waiting;
    }

    // The waiting figures whose INTERVAL is up at @p t, in id order.
    std::vector<uint64_t> due(Clock::time_point t) const
    {
        std::vector<uint64_t> out;
        for (const auto& [id, f] : figures_)
            if (f.waiting && t >= ready_at(f))
                out.push_back(id);
        std::sort(out.begin(), out.end());
        return out;
    }

    // Every waiting figure, in id order.
    std::vector<uint64_t> waiting() const
    {
        std::vector<uint64_t> out;
        for (const auto& [id, f] : figures_)
            if (f.waiting)
                out.push_back(id);
        std::sort(out.begin(), out.end());
        return out;
    }

    // When the next figure that is not due at @p t yet will be; none when no
    // such figure waits.
    std::optional<Clock::time_point> next_due(Clock::time_point t) const
    {
        std::optional<Clock::time_point> next;
        for (const auto& [id, f] : figures_)
            if (f.waiting && ready_at(f) > t && (!next || ready_at(f) < *next))
                next = ready_at(f);
        return next;
    }

   private:
    struct Figure
    {
        std::optional<Clock::time_point> sent;   // last sent
        bool                             waiting = false;
        Clock::time_point                since;   // first waiting change
    };
    static Clock::time_point ready_at(const Figure& f)
    {
        return f.sent ? *f.sent + INTERVAL : f.since;
    }

    std::unordered_map<uint64_t, Figure> figures_;
};

}   // namespace spectra::daemon
