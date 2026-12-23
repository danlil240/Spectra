#pragma once

// redraw_tracker.hpp — Event-driven rendering support.
// Tracks whether the application needs to redraw.  When nothing has changed
// (no animation, no user input, no commands, no data mutation) the main loop
// can sleep via glfwWaitEventsTimeout() instead of spinning at full frame rate.
//
// Usage:
//   tracker.mark_dirty("user input");   // something changed
//   if (tracker.needs_redraw())          // should we render this frame?
//       ...render...
//   tracker.end_frame();                 // advance grace counter

#include <spectra/logger.hpp>

#include <cstdint>
#include <string>

namespace spectra
{

/// Fine-grained redraw reason for smarter invalidation (WS-5.3).
/// Callers may OR these together; the tracker itself only needs a dirty flag.
enum class RedrawReason : uint32_t
{
    None         = 0,
    DataChanged  = 1 << 0,   // Series data mutation
    ViewChanged  = 1 << 1,   // Pan/zoom/scroll
    UiChanged    = 1 << 2,   // Inspector toggle, tab switch
    Animation    = 1 << 3,   // on_frame callback active
    WindowResize = 1 << 4,   // Window resized
    ThemeChanged = 1 << 5,   // Theme update
};

inline RedrawReason operator|(RedrawReason a, RedrawReason b)
{
    return static_cast<RedrawReason>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
inline RedrawReason operator&(RedrawReason a, RedrawReason b)
{
    return static_cast<RedrawReason>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}
inline bool has_reason(RedrawReason flags, RedrawReason bit)
{
    return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(bit)) != 0;
}

class RedrawTracker
{
   public:
    // Mark the frame as needing a redraw.
    // `reason` is logged at TRACE level for debugging.
    void mark_dirty(const char* reason = "unknown")
    {
        if (!dirty_)
        {
            SPECTRA_LOG_DEBUG("redraw", std::string("dirty: ") + reason);
        }
        dirty_        = true;
        grace_frames_ = GRACE_FRAME_COUNT;
    }

    // Draws the current frame only, without the extra frames of mark_dirty().
    void draw_once() { dirty_ = true; }

    // What the windows show, as a hash of their figures and tabs.  A change (a
    // preset picked in a menu) is made while the frame is built, after parts of it
    // were drawn: the next frames show it everywhere.
    void note_shown(uint64_t shown)
    {
        if (shown != shown_)
            mark_dirty("figures");
        shown_ = shown;
    }

    // Returns true if the current frame should be rendered.
    bool needs_redraw() const { return dirty_ || grace_frames_ > 0 || always_on_; }

    // Returns true if we are currently idle (can use WaitEvents).
    bool is_idle() const { return !needs_redraw(); }

    // Call at the end of each frame to decrement the grace counter.
    void end_frame()
    {
        dirty_ = false;
        if (grace_frames_ > 0)
            --grace_frames_;
    }

    // Force continuous rendering (e.g. during animation).
    void set_continuous(bool on) { always_on_ = on; }
    bool is_continuous() const { return always_on_; }

    /// Number of frames skipped due to low-power idle mode (informational).
    size_t frames_skipped_idle = 0;

   private:
    uint64_t shown_        = 0;       // See note_shown()
    bool     dirty_        = true;    // Something changed this frame
    uint32_t grace_frames_ = 10;      // Extra frames after last dirty (let ImGui settle)
    bool     always_on_    = false;   // Animation or other continuous source active

    // Number of extra frames to render after the last dirty event.
    // ImGui needs a few frames to settle hover states, tooltips, etc.
    static constexpr uint32_t GRACE_FRAME_COUNT = 3;
};

}   // namespace spectra
