#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>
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
//
// A client draws a frame with several requests (new samples, then the limits;
// or a series removed, one added, its samples), and a window must not show one
// half done.  Nothing marks a frame's end, so a frame is taken as over when
//  - the client changes the same thing again (same_again()): the next frame
//    has begun, and what waited is sent before it, or
//  - no request came for SETTLE, or the frame takes LONGEST_FRAME.
// After a series was removed or added the figure waits for samples, up to
// HOLD: the client may still compute them.  Nothing waits longer than
// LONGEST_WAIT for a client that never pauses.
class PublishPacer
{
   public:
    using Clock = std::chrono::steady_clock;

    static constexpr Clock::duration INTERVAL      = std::chrono::milliseconds(16);
    static constexpr Clock::duration SETTLE        = std::chrono::milliseconds(4);
    static constexpr Clock::duration LONGEST_FRAME = std::chrono::milliseconds(50);
    static constexpr Clock::duration HOLD          = std::chrono::milliseconds(150);
    static constexpr Clock::duration LONGEST_WAIT  = std::chrono::seconds(1);

    enum class Change
    {
        Single,      // a frame of its own (a topic's points)
        Part,        // of a client's frame
        Structure,   // a part, and samples are to follow
        Samples,     // a part, the one a figure on hold waits for
    };

    // The time; tests set their own.
    std::function<Clock::time_point()> now = [] { return Clock::now(); };

    // Set while the backend handles a client's change (publish_to_windows()
    // may hold it back); see PublishScope.
    bool   deferring = false;
    Change change    = Change::Single;   // what the client's change is

    // Figure @p id changed at @p t: it waits until it is due.
    void changed(uint64_t id, Clock::time_point t)
    {
        Figure& f = figures_[id];
        if (!f.waiting)
        {
            f.waiting = true;
            f.first   = t;
            f.since   = t;
            f.settled = t;
        }
        if (change == Change::Single)
            return;
        if (change == Change::Structure)
            f.held_until = t + HOLD;
        else if (change == Change::Samples && f.held_until)
        {
            f.held_until.reset();
            f.since = t;   // the client drew nothing while it computed them
        }
        f.settled = std::min(t + SETTLE, f.since + LONGEST_FRAME);
    }

    // Part of the samples that figure @p id is on hold for came at @p t.
    void samples_coming(uint64_t id, Clock::time_point t)
    {
        const auto it = figures_.find(id);
        if (it != figures_.end() && it->second.held_until)
            it->second.held_until = t + HOLD;
    }

    // A client is about to change @p what (any number that names it) in figure
    // @p id at @p t.  True when the frame it changed that in before still waits:
    // that frame is whole.  The caller sends it if it may go (may_go()); what
    // follows is the next one either way.
    bool same_again(uint64_t id, uint64_t what, Clock::time_point t)
    {
        Figure& f = figures_[id];
        if (f.parts.insert(what).second || !f.waiting || f.held_until)
            return false;
        f.parts   = {what};
        f.first   = t;
        f.since   = t;
        f.settled = t;
        return true;
    }

    // Whether the last send of figure @p id is INTERVAL ago at @p t.
    bool may_go(uint64_t id, Clock::time_point t) const
    {
        const auto it = figures_.find(id);
        return it == figures_.end() || !it->second.sent || t >= *it->second.sent + INTERVAL;
    }

    // Figure @p id went to the windows at @p t (whether it waited or not).
    void sent(uint64_t id, Clock::time_point t)
    {
        Figure& f = figures_[id];
        f.waiting = false;
        f.sent    = t;
        f.held_until.reset();
        f.parts.clear();
    }

    bool is_waiting(uint64_t id) const
    {
        const auto it = figures_.find(id);
        return it != figures_.end() && it->second.waiting;
    }

    // The waiting figures that may go at @p t, in id order.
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
        Clock::time_point                first;     // first waiting change
        Clock::time_point                since;     // where LONGEST_FRAME starts
        Clock::time_point                settled;   // when it counts as whole
        std::optional<Clock::time_point> held_until;
        std::unordered_set<uint64_t>     parts;   // what the frame changed
    };
    static Clock::time_point ready_at(const Figure& f)
    {
        const auto whole = std::min(f.held_until ? std::max(f.settled, *f.held_until) : f.settled,
                                    f.first + LONGEST_WAIT);
        return f.sent ? std::max(whole, *f.sent + INTERVAL) : whole;
    }

    std::unordered_map<uint64_t, Figure> figures_;
};

}   // namespace spectra::daemon
