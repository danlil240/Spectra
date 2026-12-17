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
// its new samples, and the backend writes it to each window with a blocking
// send.  A window that draws a frame while a client sends changes faster
// than that fills its socket with documents, and the backend (and the
// client waiting for its reply) then waits for the frame.  So a client's
// change goes to the windows at once only when its figure was not sent in
// the last INTERVAL; otherwise the figure waits, and everything else that
// changes in it meanwhile goes in the same update (the model keeps what
// changed since the last send).  A waiting figure goes when its INTERVAL is
// up and its windows can take data, and at the latest CAP after its first
// waiting change, ready or not (a window that stops reading must not hold
// changes back for ever; that send blocks as before).
//
// This hides the blocking send rather than removing it: a window that does
// not read for CAP still holds the backend up.
class PublishPacer
{
   public:
    using Clock = std::chrono::steady_clock;

    static constexpr Clock::duration INTERVAL = std::chrono::milliseconds(16);
    static constexpr Clock::duration CAP      = std::chrono::milliseconds(250);

    // The time; tests set their own.
    std::function<Clock::time_point()> now = [] { return Clock::now(); };

    // Set while the backend handles a client's change (publish_to_windows()
    // may hold it back); see PublishScope.
    bool deferring = false;

    // True: send figure @p id now (it counts as sent).  False: it waits.
    bool admit(uint64_t id, Clock::time_point t)
    {
        Figure& f = figures_[id];
        if (!f.waiting && (!f.sent || t - *f.sent >= INTERVAL))
        {
            f.sent = t;
            return true;
        }
        if (!f.waiting)
        {
            f.waiting = true;
            f.since   = t;
        }
        return false;
    }

    // Figure @p id went to the windows at @p t (whether it waited or not).
    void sent(uint64_t id, Clock::time_point t)
    {
        Figure& f = figures_[id];
        f.waiting = false;
        f.sent    = t;
    }

    struct Due
    {
        uint64_t id     = 0;
        bool     forced = false;   // past CAP: send even if a window is busy
    };
    // The waiting figures whose INTERVAL is up at @p t, in id order.
    std::vector<Due> due(Clock::time_point t) const
    {
        std::vector<Due> out;
        for (const auto& [id, f] : figures_)
            if (f.waiting && t >= ready_at(f))
                out.push_back({id, t >= f.since + CAP});
        std::sort(out.begin(), out.end(), [](const Due& a, const Due& b) { return a.id < b.id; });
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

    // When the next waiting figure's INTERVAL is up; none when nothing waits.
    std::optional<Clock::time_point> next_due() const
    {
        std::optional<Clock::time_point> next;
        for (const auto& [id, f] : figures_)
            if (f.waiting && (!next || ready_at(f) < *next))
                next = ready_at(f);
        return next;
    }

    // When the first waiting figure reaches CAP; none when nothing waits.
    std::optional<Clock::time_point> next_cap() const
    {
        std::optional<Clock::time_point> next;
        for (const auto& [id, f] : figures_)
            if (f.waiting && (!next || f.since + CAP < *next))
                next = f.since + CAP;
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
