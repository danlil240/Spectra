#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "anim/frame_profiler.hpp"
#include "animation_tick_gate.hpp"
#include "redraw_tracker.hpp"
#include "resource_monitor.hpp"
#include "window_runtime.hpp"

namespace spectra
{

class Backend;
class Renderer;
class FigureRegistry;
class FrameScheduler;
class CommandQueue;
class EventSystem;
struct WindowContext;
struct WindowUIContext;
class WindowManager;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
class GlfwAdapter;
#endif

// Deferred tab-detach request (queued during ImGui frame, processed after).
struct PendingDetach
{
    FigureId    figure_id = INVALID_FIGURE_ID;
    uint32_t    width     = 800;
    uint32_t    height    = 600;
    std::string title;
    int         screen_x = 0;
    int         screen_y = 0;
    // More figures for the same new window, and the file all of them are from
    // (with its DocumentSession::file_stamp()); both may be empty.
    std::vector<FigureId> more       = {};
    std::string           file       = {};
    std::string           file_stamp = {};
    // Restored after a crash: unsaved changes to `file`, kept in `autosave`
    // until the new window has its own ("" = nothing to keep).
    bool        restored = false;
    std::string autosave = {};
};

// Deferred cross-window move request.
struct PendingMove
{
    FigureId figure_id        = INVALID_FIGURE_ID;
    uint32_t target_window_id = 0;
    int      drop_zone        = 0;      // 0=None/Center(add tab), 1=Left, 2=Right, 3=Top, 4=Bottom
    float    local_x          = 0.0f;   // Cursor position in target window's local coords
    float    local_y          = 0.0f;
    FigureId target_figure_id = INVALID_FIGURE_ID;   // figure in the pane under cursor
};

// Session-level orchestration.
// Owns the per-frame loop body: poll events, process pending closes,
// iterate windows (via WindowRuntime), and check exit condition.
// Extracted from App::run() so the same code can be used
// by both the in-process runtime and a future standalone backend process.
class SessionRuntime
{
   public:
    SessionRuntime(Backend& backend, Renderer& renderer, FigureRegistry& registry);
    ~SessionRuntime();

    // Non-copyable, non-movable
    SessionRuntime(const SessionRuntime&)            = delete;
    SessionRuntime& operator=(const SessionRuntime&) = delete;

    // Access the window runtime (for callers that need per-window control).
    WindowRuntime& window_runtime() { return win_rt_; }

    // Access the redraw tracker (for event-driven rendering).
    RedrawTracker& redraw_tracker() { return redraw_tracker_; }

    // How many calls of tick() have drawn a window.
    uint64_t drawn_frames() const { return drawn_frames_; }

    // The longest tick() waits for an event when nothing has to be drawn.
    static constexpr double IDLE_WAIT_S = 0.1;
    void                    set_idle_wait(double seconds) { idle_wait_s_ = seconds; }

    // For a program that calls App::step() in its own loop: draw what it
    // changed in the shown figures since remember_shown().
    void draw_program_changes(WindowManager* window_mgr);
    void remember_shown(WindowManager* window_mgr);

    // Set the event system for deferred event draining.
    void set_event_system(EventSystem* es) { event_system_ = es; }

    // Access the frame scheduler.
    FrameScheduler& scheduler();

    // Queue a deferred detach request (called from ImGui callbacks).
    void queue_detach(PendingDetach pd);

    // Queue a deferred cross-window move (called from TabDragController).
    void queue_move(PendingMove pm);

    // Execute one tick of the session loop:
    //   1. begin_frame (scheduler)
    //   2. drain command queue
    //   3. evaluate animations
    //   4. for each window: update + render via WindowRuntime
    //   5. process deferred detaches
    //   6. poll events + process pending closes
    // The caller provides the GLFW/WindowManager pointers and the
    // headless flag.  Returns the updated FrameState for the initial window.
    FrameState tick(FrameScheduler&  scheduler,
                    CommandQueue&    cmd_queue,
                    bool             headless,
                    WindowUIContext* headless_ui_ctx,
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                    WindowManager* window_mgr,
#endif
                    FrameState& frame_state);

    // Returns true when the session should exit (no windows remain open,
    // or headless single-frame completed).
    bool should_exit() const { return !running_; }

    // Mark the session as done (called by external termination conditions).
    void request_exit() { running_ = false; }

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // Win32: a tick() for the time in which the user holds a window's title bar or
    // edge and Windows runs its own event loop inside tick()'s.  It draws the windows
    // that changed or whose animation is due, without waiting for the display.
    // The caller delivers what it feeds the figures with (topics, IPC) first.
    void pump_interactive_frame(FrameScheduler& scheduler,
                                CommandQueue&   cmd_queue,
                                WindowManager*  window_mgr,
                                FrameState&     frame_state);
#endif

   private:
    // Commit pending thread-safe series data at frame boundary.  @p windows:
    // their documents do not count it as an edit.  @p window_mgr: later data
    // wakes its frame loop.
    void commit_thread_safe_series(const std::vector<WindowUIContext*>& windows,
                                   WindowManager*                       window_mgr);

    Backend&        backend_;
    Renderer&       renderer_;
    FigureRegistry& registry_;
    WindowRuntime   win_rt_;
    EventSystem*    event_system_ = nullptr;

    bool running_ = true;

    // IDs of windows created this frame (skip their first render).
    std::vector<uint32_t> newly_created_window_ids_;

    // Deferred detach requests.
    std::vector<PendingDetach> pending_detaches_;

    // Deferred cross-window move requests.
    std::vector<PendingMove> pending_moves_;

    // Event-driven rendering: only redraw when something changes.
    RedrawTracker redraw_tracker_;
    uint64_t      drawn_frames_ = 0;
    double        idle_wait_s_  = IDLE_WAIT_S;

    // What the windows showed when the last step() left them at rest.
    std::optional<uint64_t> shown_at_rest_;

    // Waits until the display of a window that is drawn next has an image free.
    void wait_for_display(WindowManager& windows);

    // A text field has the focus: its caret blinks (0.8 s on, 0.4 s off).
    static constexpr std::chrono::milliseconds CARET_FRAME{200};
    bool                                       caret_window_ = false;
    std::chrono::steady_clock::time_point      next_caret_frame_{};

    // In VSync mode, animation-only redraws sleep until the next animation deadline
    // instead of redrawing every monitor refresh.
    AnimationTickGate animation_tick_gate_;

    // Periodic resource utilization logger (CPU%, RAM, frame timing).
    ResourceMonitor resource_monitor_;

    // DEBUG-only per-frame performance profiler.
    FrameProfiler profiler_{600};

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    int                                   interactive_pump_depth_ = 0;
    bool                                  in_size_move_           = false;
    FrameProfiler                         size_move_profiler_{600};   // the other one is in a frame
    std::chrono::steady_clock::time_point last_interactive_pump_{};
#endif
};

}   // namespace spectra
