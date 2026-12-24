#pragma once

#include <spectra/fwd.hpp>

#include <vector>

#include "anim/frame_profiler.hpp"

namespace spectra
{

class Backend;
class Renderer;
class FigureRegistry;
class FrameScheduler;
struct WindowContext;
struct WindowUIContext;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
class WindowManager;
#endif

// Per-window mutable state passed between update / render.
struct FrameState
{
    Figure*  active_figure       = nullptr;
    FigureId active_figure_id    = INVALID_FIGURE_ID;
    bool     has_animation       = false;
    bool     imgui_frame_started = false;
};

// Per-window event loop body.
// Wraps the update + render cycle for a single window.
// Extracted from App::run() so the same logic can be
// reused by both the in-process runtime and a future window-agent.
class WindowRuntime
{
   public:
    WindowRuntime(Backend& backend, Renderer& renderer, FigureRegistry& registry);

    // Advance animations, build ImGui UI, compute layout for one window.
    void update(WindowUIContext& ui_ctx,
                FrameState&      fs,
                FrameScheduler&  scheduler,
                bool             allow_animation_tick,
                float            animation_dt,
                FrameProfiler*   profiler = nullptr
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                ,
                WindowManager* window_mgr = nullptr
#endif
    );

    // Render one window: begin_frame, render pass, figure content, ImGui, end_frame.
    // Returns true if the frame was successfully presented.
    bool render(WindowUIContext& ui_ctx, FrameState& fs, FrameProfiler* profiler = nullptr);

    // Work that must run every loop iteration, also while the window is idle
    // and update() is skipped: the autosave debounce, and the plugins'
    // background ticks (live data for the figures on screen).  Cheap when
    // nothing is due.  Returns true when the window must be drawn again because
    // live data or a link state changed.
    static bool background_tick(WindowUIContext& ui_ctx, Figure* active_figure);

    // The figures this window shows: `active_figure` first, then the other
    // split panes, each once.
    static std::vector<Figure*> shown_figures(WindowUIContext& ui_ctx, Figure* active_figure);

   private:
    // Gives `figure` the size of the active window.
    void fit_to_window(Figure& figure) const;

    Backend&        backend_;
    Renderer&       renderer_;
    FigureRegistry& registry_;
};

}   // namespace spectra
