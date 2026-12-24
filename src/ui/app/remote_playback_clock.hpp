#pragma once

// Timeline ↔ animation clock sync across processes (multiproc runtime).
//
// In multiproc the timeline panel lives in the window agent while the user's
// on_frame callback runs in the app process.  The agent sends the timeline
// transport (state + playhead) as DiffOp::SET_ANIM_PLAYBACK whenever it
// changes; the app keeps a RemotePlaybackClock per figure and renders the
// callback at that time, extrapolating between messages while playing.
//
// Header-only and free of IPC / UI dependencies so both sides are unit
// tested directly (tests/unit/test_remote_playback_clock.cpp).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace spectra
{

// Wire values of SET_ANIM_PLAYBACK's series_index field.
enum class RemotePlaybackState : uint8_t
{
    Stopped = 0,
    Playing = 1,
    Paused  = 2,
};

// App side: the animation clock of one figure, driven by the agent.
class RemotePlaybackClock
{
   public:
    // Adopt a transport update received at `now_s` (any monotonic seconds).
    void apply(RemotePlaybackState state, double playhead, double now_s)
    {
        state_    = state;
        base_     = std::max(0.0, playhead);
        base_now_ = now_s;
        synced_   = true;
    }

    // False until the first update.
    bool                synced() const { return synced_; }
    RemotePlaybackState state() const { return state_; }
    bool                playing() const { return state_ == RemotePlaybackState::Playing; }

    // Animation time at `now_s`.
    double time(double now_s) const
    {
        if (!playing())
            return base_;
        return base_ + std::max(0.0, now_s - base_now_);
    }

   private:
    RemotePlaybackState state_    = RemotePlaybackState::Stopped;
    double              base_     = 0.0;
    double              base_now_ = 0.0;
    bool                synced_   = false;
};

// App side: the time each figure's callback gets.
//
// A window's timeline starts near 0 when the window opens, some time after the
// app.  A callback that ran on the app's own clock until then would see its
// time jump back, and a streaming one would draw the first part twice.  So it
// runs from the first report of its window on.  A figure that is not in front
// has no report of its own: it takes the time of another one in its window.
// Behind a figure without an animation there is no report at all until the user
// shows it: it runs on the app's clock at once, and goes on from there.
class PlaybackClocks
{
   public:
    // How long a callback waits for its window (one without a timeline never
    // reports); it runs on the app's clock then, from 0.
    static constexpr double LONGEST_WAIT_S = 10.0;

    struct Time
    {
        double seconds = 0.0;
        bool   playing = true;
    };

    explicit PlaybackClocks(double start_s) : start_(start_s) {}

    // Figure @p id is in the window of the figures of @p group (0: its own).
    // @p behind_still: the one in front there has no animation.  @p open_ended:
    // its animation has no duration, so its time must not start again.
    void add(uint64_t id, uint32_t group, bool behind_still = false, bool open_ended = true)
    {
        Entry& figure     = figures_[id];
        figure.group      = group;
        figure.wait       = behind_still ? 0.0 : LONGEST_WAIT_S;
        figure.open_ended = open_ended;
    }

    void apply(uint64_t id, RemotePlaybackState state, double playhead, double now_s)
    {
        figures_[id].clock.apply(state, playhead, now_s);
    }

    // None: the callback of figure @p id does not run yet.
    std::optional<Time> at(uint64_t id, double now_s)
    {
        Entry&                     figure = figures_[id];
        const RemotePlaybackClock* clock  = figure.clock.synced() ? &figure.clock : nullptr;
        if (!clock && figure.group != 0)
            for (const auto& [other, e] : figures_)
                if (e.group == figure.group && e.clock.synced())
                    clock = &e.clock;
        if (clock)
        {
            const double time = clock->time(now_s);
            if (figure.own_time > 0.0 && figure.open_ended)
                figure.ahead = std::max(0.0, figure.own_time - time);
            figure.own_time = 0.0;
            return Time{time + figure.ahead, clock->playing()};
        }
        if (now_s - start_ < figure.wait)
            return std::nullopt;
        figure.own_time = now_s - start_ - figure.wait;
        return Time{figure.own_time, true};
    }

   private:
    struct Entry
    {
        RemotePlaybackClock clock;
        uint32_t            group      = 0;
        double              wait       = LONGEST_WAIT_S;
        bool                open_ended = true;
        double              own_time   = 0.0;   // last time on the app's clock
        double              ahead      = 0.0;   // of the window's timeline
    };
    std::unordered_map<uint64_t, Entry> figures_;
    double                              start_;
};

// Agent side: decides which frames send a SET_ANIM_PLAYBACK.  Sends on the
// first frame, a figure switch, a state change, any playhead change while not
// playing, a jump while playing (scrub, step, loop wrap) and a periodic
// resync while playing so the app's extrapolation cannot drift.
class PlaybackSendFilter
{
   public:
    static constexpr double JUMP_S   = 0.05;   // playhead deviation that counts as a jump
    static constexpr double RESYNC_S = 1.0;    // periodic resync interval while playing

    bool should_send(uint64_t figure_id, RemotePlaybackState state, double playhead, double now_s)
    {
        bool send = !has_prev_ || figure_id != figure_ || state != state_;
        if (!send)
        {
            if (state == RemotePlaybackState::Playing)
            {
                const double expected = playhead_ + (now_s - now_);
                send = std::abs(playhead - expected) > JUMP_S || now_s - last_send_ >= RESYNC_S;
            }
            else
            {
                send = std::abs(playhead - playhead_) > 1e-6;
            }
        }
        figure_   = figure_id;
        state_    = state;
        playhead_ = playhead;
        now_      = now_s;
        has_prev_ = true;
        if (send)
            last_send_ = now_s;
        return send;
    }

   private:
    uint64_t            figure_    = 0;
    RemotePlaybackState state_     = RemotePlaybackState::Stopped;
    double              playhead_  = 0.0;
    double              now_       = 0.0;
    double              last_send_ = 0.0;
    bool                has_prev_  = false;
};

// Agent side: an animated figure plays the window's timeline by itself, once,
// and the timeline stops when its animation ends (a playing one keeps the
// window drawing).  A timeline that the user plays is left alone.
class TimelineAutoplay
{
   public:
    enum class Action : uint8_t
    {
        None,
        Play,
        Stop,
    };

    // @p playing: the window was made with a figure that is animated already, and
    // its timeline plays for that.
    explicit TimelineAutoplay(bool playing = false) : started_(playing) {}

    // @p shown is the figure in front (0: none), @p state the timeline's, and
    // animated(id) tells whether a figure still has an animation.
    template <class IsAnimated>
    Action update(uint64_t shown, RemotePlaybackState state, IsAnimated&& animated)
    {
        const bool stopped = state == RemotePlaybackState::Stopped;
        started_           = started_ && !stopped;
        std::erase_if(played_, [&](uint64_t id) { return !animated(id); });
        if (shown != 0 && animated(shown))
        {
            if (!played_.insert(shown).second || !stopped)
                return Action::None;
            started_ = true;
            return Action::Play;
        }
        return played_.empty() && started_ ? Action::Stop : Action::None;
    }

   private:
    std::unordered_set<uint64_t> played_;
    bool                         started_;   // plays for an animation, and was not stopped since
};

}   // namespace spectra
