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

MovedFigure begin_figure_move(WindowUIContext& from, FigureId id, const Figure* figure)
{
    MovedFigure moved;
    moved.document = from.document.hand_over_figure(id);
    if (figure && from.data_interaction)
        moved.overlays = from.data_interaction->capture_overlay_snapshot(*figure);
    if (from.ops_undo)
        moved.undo = from.ops_undo->take_figure(from.undo_mgr, id, figure);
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

void wire_tab_split_callbacks(TabBar&        tabs,
                              DockSystem&    dock_system,
                              FigureManager& fig_mgr,
                              TabSplitMode   mode)
{
    if (mode == TabSplitMode::DuplicateThenSplit)
    {
        tabs.set_tab_split_right_callback(
            [&dock_system, &fig_mgr](size_t pos)
            {
                if (pos >= fig_mgr.figure_ids().size())
                    return;
                const FigureId id      = fig_mgr.figure_ids()[pos];
                const FigureId new_fig = fig_mgr.duplicate_figure(id);
                if (new_fig == INVALID_FIGURE_ID)
                    return;
                dock_system.split_figure_right(id, new_fig);
                dock_system.set_active_figure_index(id);
            });

        tabs.set_tab_split_down_callback(
            [&dock_system, &fig_mgr](size_t pos)
            {
                if (pos >= fig_mgr.figure_ids().size())
                    return;
                const FigureId id      = fig_mgr.figure_ids()[pos];
                const FigureId new_fig = fig_mgr.duplicate_figure(id);
                if (new_fig == INVALID_FIGURE_ID)
                    return;
                dock_system.split_figure_down(id, new_fig);
                dock_system.set_active_figure_index(id);
            });
        return;
    }

    tabs.set_tab_split_right_callback(
        [&dock_system, &fig_mgr](size_t pos)
        {
            if (pos >= fig_mgr.figure_ids().size())
                return;
            const FigureId id   = fig_mgr.figure_ids()[pos];
            auto*          pane = dock_system.split_view().root()
                                      ? dock_system.split_view().root()->find_by_figure(id)
                                      : nullptr;
            if (!pane || pane->figure_count() < 2)
                return;
            auto* new_pane = dock_system.split_figure_right(id, id);
            if (!new_pane)
                return;
            auto* parent = new_pane->parent();
            if (parent && parent->first())
                parent->first()->remove_figure(id);
            dock_system.set_active_figure_index(id);
        });

    tabs.set_tab_split_down_callback(
        [&dock_system, &fig_mgr](size_t pos)
        {
            if (pos >= fig_mgr.figure_ids().size())
                return;
            const FigureId id   = fig_mgr.figure_ids()[pos];
            auto*          pane = dock_system.split_view().root()
                                      ? dock_system.split_view().root()->find_by_figure(id)
                                      : nullptr;
            if (!pane || pane->figure_count() < 2)
                return;
            auto* new_pane = dock_system.split_figure_down(id, id);
            if (!new_pane)
                return;
            auto* parent = new_pane->parent();
            if (parent && parent->first())
                parent->first()->remove_figure(id);
            dock_system.set_active_figure_index(id);
        });
}

}   // namespace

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

    if (options.enable_window_tab_callbacks && ui_ctx.figure_tabs)
    {
        wire_tab_split_callbacks(*ui_ctx.figure_tabs,
                                 ui_ctx.dock_system,
                                 fig_mgr,
                                 options.tab_split_mode);

        ui_ctx.figure_tabs->set_tab_detach_callback(
            [&fig_mgr, &session, &registry](size_t pos, float screen_x, float screen_y)
            {
                if (pos >= fig_mgr.figure_ids().size())
                    return;
                const FigureId id = fig_mgr.figure_ids()[pos];
                if (fig_mgr.count() <= 1)
                    return;
                queue_figure_detach(session, registry, fig_mgr, id, screen_x, screen_y);
            });
    }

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
