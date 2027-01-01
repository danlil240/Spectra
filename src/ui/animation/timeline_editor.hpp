#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <spectra/color.hpp>

namespace spectra
{

// Playback state for the timeline editor.
enum class PlaybackState
{
    Stopped,
    Playing,
    Paused,
    Recording,
};

// Loop mode for playback.
enum class LoopMode
{
    None,       // Play once and stop
    Loop,       // Loop back to start
    PingPong,   // Reverse direction at each end
};

// Snap mode for playhead placement.
enum class SnapMode
{
    None,    // Free positioning
    Frame,   // Snap to frame boundaries
    Beat,    // Snap to beat grid (custom interval)
};

// Callback types for timeline editor events.
using PlaybackCallback = std::function<void(PlaybackState)>;
using ScrubCallback    = std::function<void(float time)>;

// TimelineEditor — the playback clock of a window and its ruler.
//
// Manages playhead position, playback state, loop region, scrubbing, and
// snap. The ImGui drawing code (if enabled) is in the .cpp behind
// SPECTRA_USE_IMGUI guards; the pure logic is always available.
//
// Thread-safe: all public methods lock an internal mutex.
class TimelineEditor
{
   public:
    TimelineEditor();
    ~TimelineEditor() = default;

    TimelineEditor(const TimelineEditor&)            = delete;
    TimelineEditor& operator=(const TimelineEditor&) = delete;

    // ─── Playback ────────────────────────────────────────────────────────

    void play();
    void pause();
    void stop();
    void toggle_play();

    // How a timeline plays, without the time it is at: what an animation takes
    // along to the timeline of another window.
    struct Playback
    {
        PlaybackState state           = PlaybackState::Stopped;
        float         duration        = 10.0f;
        float         fps             = 60.0f;
        float         speed           = 1.0f;
        LoopMode      loop_mode       = LoopMode::None;
        int           direction       = 1;
        bool          has_loop_region = false;
        float         loop_in         = 0.0f;
        float         loop_out        = 0.0f;
    };
    Playback playback() const;
    void     set_playback(const Playback& playback);

    PlaybackState playback_state() const;
    bool          is_playing() const;
    bool          is_recording() const;

    // ─── Playhead ────────────────────────────────────────────────────────

    // Current playhead time in seconds.
    float playhead() const;

    // Set playhead (clamped to [0, duration]).
    void set_playhead(float time);

    // Advance playhead by dt seconds (called each frame during playback).
    // Returns true if playback is still active after the advance.
    bool advance(float dt);

    // Scrub to a specific time (triggers scrub callback).
    void scrub_to(float time);

    // Step forward/backward by one frame.
    void step_forward();
    void step_backward();

    // ─── Duration & FPS ──────────────────────────────────────────────────

    float duration() const;
    void  set_duration(float seconds);

    float fps() const;
    void  set_fps(float target_fps);

    float playback_speed() const;
    void  set_playback_speed(float speed);

    // Frame count derived from duration * fps.
    uint32_t frame_count() const;

    // Current frame index (playhead * fps).
    uint32_t current_frame() const;

    // Time for a given frame index.
    float frame_to_time(uint32_t frame) const;

    // Frame index for a given time.
    uint32_t time_to_frame(float time) const;

    // ─── Loop ────────────────────────────────────────────────────────────

    LoopMode loop_mode() const;
    void     set_loop_mode(LoopMode mode);

    // In/out points for loop region (defaults to [0, duration]).
    float loop_in() const;
    float loop_out() const;
    void  set_loop_region(float in, float out);
    void  clear_loop_region();

    // ─── Snap ────────────────────────────────────────────────────────────

    SnapMode snap_mode() const;
    void     set_snap_mode(SnapMode mode);

    float snap_interval() const;
    void  set_snap_interval(float interval);

    // Snap a time value according to current snap settings.
    float snap_time(float time) const;

    // ─── Zoom & Scroll ───────────────────────────────────────────────────

    // Visible time range in the timeline view.
    float view_start() const;
    float view_end() const;
    void  set_view_range(float start, float end);

    // Zoom level (pixels per second). Default = 100.
    float zoom() const;
    void  set_zoom(float pixels_per_second);
    void  zoom_in();
    void  zoom_out();

    // Scroll to center the playhead in view.
    void scroll_to_playhead();

    // ─── Callbacks ───────────────────────────────────────────────────────

    void set_on_playback_change(PlaybackCallback cb);
    void set_on_scrub(ScrubCallback cb);

    // How the ruler and the playhead name a time (empty: "12.0s").
    void        set_time_text(std::function<std::string(float time)> text);
    std::string time_text(float time) const;

    // Runs over recorded data (a log) instead of an animation: it has no frames, so nothing
    // snaps to them, and the ruler's ticks stand at round values of `zero` + time.
    void set_recorded(bool on, double zero = 0.0);
    bool recorded() const;

    // Named stretches of the recording, and instants (t1 == t0), shown below the ruler.
    struct Mark
    {
        float       t0{0.0f};
        float       t1{0.0f};
        Color       color;
        std::string name;
    };
    void set_marks(std::vector<Mark> marks);

    // The step between the ruler's ticks for a scale; every fifth tick has a label.
    static float tick_spacing(float pixels_per_second);

    // ─── ImGui Drawing ───────────────────────────────────────────────────
#ifdef SPECTRA_USE_IMGUI
    // Draw the ruler and the playhead. Call once per frame.
    // Drag scrubs (Alt: unsnapped), Shift or middle drag pans, Ctrl+wheel zooms.
    void draw(float width, float height);
#endif

   private:
    mutable std::mutex mutex_;

    // Playback
    PlaybackState state_          = PlaybackState::Stopped;
    float         playhead_       = 0.0f;
    float         duration_       = 10.0f;
    float         fps_            = 60.0f;
    float         playback_speed_ = 1.0f;
    LoopMode      loop_mode_      = LoopMode::None;
    int           ping_pong_dir_  = 1;   // +1 forward, -1 backward

    // Loop region
    float loop_in_         = 0.0f;
    float loop_out_        = 0.0f;   // 0 = use duration
    bool  has_loop_region_ = false;

    // Snap
    SnapMode snap_mode_     = SnapMode::Frame;
    float    snap_interval_ = 0.1f;   // For Beat mode

    // View
    float view_start_ = 0.0f;
    float view_end_   = 10.0f;
    float zoom_       = 100.0f;   // pixels per second

    // Dragging the view (Shift or middle button)
    bool  pan_dragging_ = false;
    float pan_last_x_   = 0.0f;

    // Callbacks
    PlaybackCallback on_playback_change_;
    ScrubCallback    on_scrub_;

    std::function<std::string(float)> time_text_;

    bool              recorded_ = false;
    double            zero_     = 0.0;
    std::vector<Mark> marks_;

    // Internal helpers
    void  start_playing();
    float effective_loop_out() const;
    float snapped(float time) const;
    void  clamp_playhead();
    void  fire_playback_change();
};

}   // namespace spectra
