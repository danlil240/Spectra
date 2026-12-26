#pragma once

// fps_badge.hpp — State/label logic for the status-bar FPS badge.
//
// Spectra renders on demand: when nothing animates or streams, the main loop
// sleeps and only draws a handful of frames per input event.  A naive frame
// rate (ImGui's io.Framerate) then reads "0 fps" / "1 fps", which looks broken.
//
// FpsBadgeState watches the timestamps of rendered frames and shows the live
// frame rate only while rendering is *sustained* (animation, streaming data,
// continuous interaction).  Otherwise it shows "Idle".
//
//   * A frame counts as continuous when it follows the previous one within
//     kContinuousFrameMaxS (i.e. >= 4 fps).
//   * The badge goes live after kEnterLiveS of uninterrupted continuous frames,
//     so the short bursts produced by a click or hover never switch it.
//   * It drops back to Idle only after kHoldS without a continuous frame, so it
//     does not flicker on each input event.
//   * Because no frame is drawn while the app sleeps, needs_settle_frame()
//     reports when the badge is stale (still live but past the hold); the
//     caller requests one redraw so the badge can switch to Idle.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>

namespace spectra::ui
{

class FpsBadgeState
{
   public:
    using Clock     = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    static constexpr double kContinuousFrameMaxS = 0.25;
    static constexpr double kEnterLiveS          = 0.5;
    static constexpr double kHoldS               = 1.0;
    static constexpr double kMeasureS            = 0.5;   // the rate is counted over this time

    // Call once per rendered frame.
    void on_frame(TimePoint now)
    {
        if (!prev_frame_)
        {
            prev_frame_ = now;
            return;
        }

        const double    dt   = seconds(now - *prev_frame_);
        const TimePoint prev = *prev_frame_;
        prev_frame_          = now;

        if (dt > 0.0 && dt <= kContinuousFrameMaxS)
        {
            if (!run_start_)
                run_start_ = prev;
            last_continuous_ = now;
            // Frames per time.  Not the mean of 1 / dt: two frames right after each
            // other, as the display's queue lets through, would count as 1000 fps.
            ++frames_;
            elapsed_s_ += dt;
            if (elapsed_s_ >= kMeasureS)
            {
                fps_       = frames_ / elapsed_s_;
                frames_    = 0;
                elapsed_s_ = 0.0;
            }
            if (!live_ && seconds(now - *run_start_) >= kEnterLiveS)
                live_ = true;
        }
        else
        {
            run_start_.reset();
            frames_    = 0;
            elapsed_s_ = 0.0;
        }

        if (live_ && (!last_continuous_ || seconds(now - *last_continuous_) > kHoldS))
        {
            live_ = false;
            fps_  = 0.0;
        }
    }

    // True while the badge shows the measured frame rate.
    bool is_live() const { return live_; }

    // Frame rate over the last kMeasureS of continuous frames (0 when idle).
    double fps() const { return live_ ? fps_ : 0.0; }

    // "Idle" or e.g. "60 fps" (at most "999 fps").
    std::string label() const
    {
        if (!live_)
            return "Idle";
        const long shown = std::min(std::lround(fps_), kMaxShownFps);
        return std::to_string(shown) + " fps";
    }

    // The widest label() can be: the status bar sizes the badge for it, so
    // the badge keeps its width and place between "Idle" and "120 fps".
    static constexpr const char* kWidestLabel = "000 fps";
    static constexpr long        kMaxShownFps = 999;

    // True when the badge still reads live but rendering stopped longer than
    // the hold time ago: one more frame is needed to show "Idle".
    bool needs_settle_frame(TimePoint now) const
    {
        return live_ && last_continuous_ && seconds(now - *last_continuous_) > kHoldS;
    }

   private:
    static double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }

    std::optional<TimePoint> prev_frame_;
    std::optional<TimePoint> run_start_;
    std::optional<TimePoint> last_continuous_;
    int                      frames_    = 0;     // since the last measurement
    double                   elapsed_s_ = 0.0;   // that they took
    double                   fps_       = 0.0;
    bool                     live_      = false;
};

}   // namespace spectra::ui
