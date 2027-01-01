#include "window_ui_context_runtime.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>

    #include <spectra/figure.hpp>
    #include <spectra/figure_registry.hpp>
    #include <spectra/series.hpp>

    #include "session_runtime.hpp"
    #include "window_ui_context.hpp"

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        #include "ui/window/window_manager.hpp"
    #endif

namespace spectra
{

namespace
{

// Takes a figure out of its pane.  The focus stays in that pane, or goes to the
// one that takes its room: the next active figure is one that can be seen.
void leave_pane(WindowUIContext& ui, FigureId id)
{
    DockSystem& dock = ui.dock_system;
    SplitPane*  pane = dock.is_split() ? dock.split_view().pane_for_figure(id) : nullptr;
    if (!pane)
        return;
    const bool active = ui.fig_mgr && ui.fig_mgr->active_index() == id;
    FigureId   next   = INVALID_FIGURE_ID;
    if (pane->figure_count() > 1)
    {
        pane->remove_figure(id);
        next = pane->figure_index();
    }
    else
    {
        dock.close_split(id);
        next = dock.active_figure_index();
    }
    if (active && next != id)
        ui.fig_mgr->switch_to(next);
}

// True when the timeline of @p ui is the clock of an animation it shows, other than
// @p id: in front, or in a pane beside a figure that has none.
bool drives_another_animation(const WindowUIContext& ui, FigureId id)
{
    if (ui.timeline_figure_id != INVALID_FIGURE_ID && ui.timeline_figure_id != id)
        return true;
    if (!ui.fig_mgr || !ui.dock_system.is_split())
        return false;
    const auto panes = ui.dock_system.get_pane_infos();
    return std::any_of(panes.begin(),
                       panes.end(),
                       [&](const auto& pane)
                       {
                           const Figure* shown = pane.figure_index != id
                                                     ? ui.fig_mgr->get_figure(pane.figure_index)
                                                     : nullptr;
                           return shown && shown->has_animation();
                       });
}

}   // namespace

MovedFigure begin_figure_move(WindowUIContext& from, FigureId id, const Figure* figure)
{
    MovedFigure moved;
    moved.document = from.document.hand_over_figure(id);
    if (figure && from.data_interaction)
        moved.overlays = from.data_interaction->capture_overlay_snapshot(*figure);
    if (from.ops_undo)
        moved.undo = from.ops_undo->take_figure(from.undo_mgr, id, figure);
    // The timeline of a window without an animation in front stands still for that
    // reason; its recorded data (a log) is not the figure's.
    const TimelineEditor& timeline = from.timeline_editor;
    if (figure && figure->has_animation() && !timeline.recorded()
        && (from.timeline_figure_id != INVALID_FIGURE_ID
            || timeline.playback_state() != PlaybackState::Stopped))
        moved.playback = timeline.playback();
    leave_pane(from, id);
    return moved;
}

void finish_figure_move(WindowUIContext* from,
                        WindowUIContext* to,
                        FigureId         id,
                        Figure*          figure,
                        MovedFigure      moved)
{
    if (from)
    {
        // The old window must not keep data tips or legend state of a figure
        // it no longer shows (and that the new window may destroy).
        if (figure && from->data_interaction)
            from->data_interaction->clear_figure_cache(figure);
        from->document.hand_over_done();
    }
    if (to)
    {
        if (figure && to->data_interaction)
            to->data_interaction->append_overlay_snapshot(moved.overlays, *figure);
        to->document.adopt_figure(id, std::move(moved.document));
        if (to->ops_undo)
            to->ops_undo->adopt_figure(to->undo_mgr, std::move(moved.undo));
        // A window that shows another animation has one clock for both: its own.
        if (moved.playback && !to->timeline_editor.recorded() && !drives_another_animation(*to, id))
            to->timeline_editor.set_playback(*moved.playback);
    }
}

namespace
{

void queue_figure_detach(SessionRuntime& session,
                         FigureRegistry& registry,
                         FigureManager&  fig_mgr,
                         FigureId        figure_id,
                         float           screen_x,
                         float           screen_y)
{
    Figure* fig = registry.get(figure_id);
    if (!fig)
        return;

    const uint32_t    win_w = fig->width() > 0 ? fig->width() : 800;
    const uint32_t    win_h = fig->height() > 0 ? fig->height() : 600;
    const std::string title = fig_mgr.get_title(figure_id);
    session.queue_detach(
        {figure_id, win_w, win_h, title, static_cast<int>(screen_x), static_cast<int>(screen_y)});
}

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
void wire_input_handler_from_figure(WindowUIContext& ui_ctx, Figure* figure)
{
    if (!figure)
        return;

    ui_ctx.input_handler.set_figure(figure);
    if (figure->axes().empty() || !figure->axes()[0])
        return;

    ui_ctx.input_handler.set_active_axes(figure->axes()[0].get());
    const auto& vp = figure->axes()[0]->viewport();
    ui_ctx.input_handler.set_viewport(vp.x, vp.y, vp.w, vp.h);
}
    #endif

}   // namespace

void wire_timeline_from_figure(WindowUIContext& ui_ctx, Figure* figure, bool has_animation)
{
    if (!figure)
        return;

    if (figure->anim_duration() > 0.0f)
        ui_ctx.timeline_editor.set_duration(figure->anim_duration());
    else if (has_animation)
        ui_ctx.timeline_editor.set_duration(60.0f);

    if (figure->anim_loop())
        ui_ctx.timeline_editor.set_loop_mode(LoopMode::Loop);

    if (figure->anim_fps() > 0.0f)
        ui_ctx.timeline_editor.set_fps(figure->anim_fps());

    if (has_animation)
        ui_ctx.timeline_editor.play();
}

void wire_window_ui_runtime(const WindowUIContextRuntimeWireOptions& options)
{
    if (!options.ui_ctx || !options.registry || !options.session || !options.ui_ctx->fig_mgr)
        return;

    auto& ui_ctx   = *options.ui_ctx;
    auto& fig_mgr  = *ui_ctx.fig_mgr;
    auto& session  = *options.session;
    auto& registry = *options.registry;

    wire_timeline_from_figure(ui_ctx, options.active_figure, options.has_animation);

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (options.window_manager)
    {
        // Always assign WindowManager — tab drag needs it for preview windows and
        // cross-window hit testing even when drop callbacks were wired by the builder.
        ui_ctx.tab_drag_controller.set_window_manager(options.window_manager);

        wire_input_handler_from_figure(ui_ctx, options.active_figure);
    }
    #endif

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (!options.tab_drag_already_wired && options.window_manager)
    {
        auto* window_mgr = options.window_manager;
        ui_ctx.tab_drag_controller.set_on_drop_outside(
            [&fig_mgr, &session, &registry](FigureId index, float screen_x, float screen_y)
            { queue_figure_detach(session, registry, fig_mgr, index, screen_x, screen_y); });

        ui_ctx.tab_drag_controller.set_on_drop_on_window(
            [&session, window_mgr](FigureId index,
                                   uint32_t target_window_id,
                                   float /*screen_x*/,
                                   float /*screen_y*/)
            {
                int      zone   = 0;
                float    lx     = 0.0f;
                float    ly     = 0.0f;
                FigureId anchor = INVALID_FIGURE_ID;
                if (window_mgr)
                {
                    const auto info = window_mgr->cross_window_drop_info();
                    zone            = info.zone;
                    lx              = info.hx;
                    ly              = info.hy;
                    anchor          = info.target_figure_id;
                }
                // The figure under the cursor anchors the drop (its pane gets
                // the tab or the split), not the target's active figure.
                session.queue_move({index, target_window_id, zone, lx, ly, anchor});
            });
    }
    #endif

    if (ui_ctx.imgui_ui)
    {
        ui_ctx.imgui_ui->set_pane_tab_detach_cb(
            [&fig_mgr, &session, &registry](FigureId index, float screen_x, float screen_y)
            { queue_figure_detach(session, registry, fig_mgr, index, screen_x, screen_y); });
    }

    ui_ctx.cmd_palette.set_body_font(nullptr);
    ui_ctx.cmd_palette.set_heading_font(nullptr);

    capture_figure_home_limits(registry, fig_mgr);
}

void capture_figure_home_limits(FigureRegistry& registry, FigureManager& fig_mgr)
{
    for (const auto id : registry.all_ids())
    {
        Figure* fig_ptr = registry.get(id);
        if (!fig_ptr)
            continue;

        auto& vm = fig_mgr.state(id);
        for (auto& ax : fig_ptr->axes_mut())
        {
            if (ax)
                vm.set_home_limit(ax.get(),
                                  {ax->x_limits(),
                                   ax->y_limits(),
                                   !ax->explicit_xlim().has_value(),
                                   !ax->explicit_ylim().has_value(),
                                   ax->is_presented_buffer_following()});
        }
        for (auto& ax_base : fig_ptr->all_axes_mut())
        {
            if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                vm.set_home_camera(ax3d, ax3d->camera());
        }
    }
}

}   // namespace spectra

#endif

// Not ImGui-specific: animation targets are resolved through the registry.
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>

namespace spectra
{

std::function<void(float)> make_series_anim_callback(const FigureRegistry&               registry,
                                                     FigureId                            figure_id,
                                                     const Series*                       series,
                                                     std::function<void(Series&, float)> apply)
{
    return [&registry, figure_id, series, apply = std::move(apply)](float v)
    {
        Figure* fig = registry.get(figure_id);
        if (!fig || !series)
            return;
        auto find_in = [series](const auto& axes_list) -> Series*
        {
            for (const auto& ax : axes_list)
            {
                if (!ax)
                    continue;
                for (const auto& s : ax->series())
                    if (s.get() == series)
                        return s.get();
            }
            return nullptr;
        };
        Series* live = find_in(fig->axes());
        if (!live)
            live = find_in(fig->all_axes());
        if (live)
            apply(*live, v);
    };
}

}   // namespace spectra
