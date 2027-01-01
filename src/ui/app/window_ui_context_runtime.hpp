#pragma once

#include <functional>
#include <optional>
#include <spectra/fwd.hpp>

#ifdef SPECTRA_USE_IMGUI
    #include "ui/animation/timeline_editor.hpp"
    #include "ui/commands/ops_undo.hpp"
    #include "ui/workspace/document_session.hpp"
    #include "ui/workspace/overlay_snapshot.hpp"
#endif

namespace spectra
{

class FigureRegistry;
class SessionRuntime;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
class WindowManager;
#endif

struct WindowUIContextRuntimeWireOptions
{
    WindowUIContext* ui_ctx        = nullptr;
    FigureRegistry*  registry      = nullptr;
    SessionRuntime*  session       = nullptr;
    Figure*          active_figure = nullptr;
    bool             has_animation = false;

    // When true, skip on_drop_outside/on_drop_on_window (builder or WindowManager
    // already wired them). WindowManager pointer is always assigned when provided.
    bool tab_drag_already_wired = false;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    WindowManager* window_manager = nullptr;
#endif
};

// Animation callback that drives `series` of figure `figure_id` only while
// both still exist: the timeline outlives figures and series (closing the
// figure or deleting the series while it plays must not touch freed memory),
// so every call re-resolves the target through the registry and is a no-op
// once it is gone.
std::function<void(float)> make_series_anim_callback(const FigureRegistry&               registry,
                                                     FigureId                            figure_id,
                                                     const Series*                       series,
                                                     std::function<void(Series&, float)> apply);

#ifdef SPECTRA_USE_IMGUI
// What a figure takes along to another window besides its FigureState: its
// unsaved state (and file), undo steps, data tips, notes, dragged legends and
// whether its animation plays.
struct MovedFigure
{
    DocumentSession::HandedFigure document;
    OverlaySnapshot               overlays;
    OpsUndo::FigureSteps          undo;
    // None: the old window's timeline says nothing about this figure.
    std::optional<TimelineEditor::Playback> playback;
};
// Call before the figure leaves @p from ...
MovedFigure begin_figure_move(WindowUIContext& from, FigureId id, const Figure* figure);
// ... and when @p to shows it (either may be null).
void finish_figure_move(WindowUIContext* from,
                        WindowUIContext* to,
                        FigureId         id,
                        Figure*          figure,
                        MovedFigure      moved);

// The timeline of a window is the clock of its animations: takes duration, rate
// and loop from @p figure, and plays if it is animated.
void wire_timeline_from_figure(WindowUIContext& ui_ctx, Figure* figure, bool has_animation);
void wire_window_ui_runtime(const WindowUIContextRuntimeWireOptions& options);
void capture_figure_home_limits(FigureRegistry& registry, FigureManager& fig_mgr);
#endif

}   // namespace spectra
