// commands_view.cpp — View command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include "core/axes_data_extent.hpp"
#include "core/axis_scale.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/camera/view_presets.hpp"
#include "ui/commands/undoable_property.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/docking/dock_arrange.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/overlay/live_status.hpp"
#include "ui/overlay/marker_actions.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/theme/icons.hpp"
#endif

#ifdef SPECTRA_USE_GLFW
    #include "ui/input/input.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{

std::vector<CommandDescriptor> make_view_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto&  ui_ctx           = ctx.ui_ctx;
    auto*& active_figure    = *ctx.active_figure;
    auto&  imgui_ui         = ui_ctx.imgui_ui;
    auto&  data_interaction = ui_ctx.data_interaction;
    auto&  dock_system      = ui_ctx.dock_system;
    auto&  undo_mgr         = ui_ctx.undo_mgr;
    auto&  fig_mgr          = *ui_ctx.fig_mgr;
    auto&  input_handler    = ui_ctx.input_handler;
    auto&  anim_controller  = ui_ctx.anim_controller;
    auto&  axis_link_mgr    = ui_ctx.axis_link_mgr;

    // ─── Reset View ──────────────────────────────────────────────────────
    cmds.push_back({"view.reset",
                    "Fit All Axes",
                    "R",
                    "View",
                    static_cast<uint16_t>(ui::Icon::Home),
                    [&]()
                    {
                        if (!active_figure)
                            return;
                        // 2D: one view-history entry (and undo step) with the
                        // animation targets; 3D: its own undo step, grouped.
                        const ViewState before2d =
                            InputHandler::capture_figure_view(*active_figure);
                        ViewState after2d = before2d;
                        auto      before  = capture_figure_axes(*active_figure);
                        before.entries.clear();
                        for (auto& ax : active_figure->axes_mut())
                        {
                            if (!ax)
                                continue;
                            auto old_xlim = ax->x_limits();
                            auto old_ylim = ax->y_limits();
                            ax->auto_fit();
                            AxisLimits target_x = ax->x_limits();
                            AxisLimits target_y = ax->y_limits();
                            ax->xlim(old_xlim.min, old_xlim.max);
                            ax->ylim(old_ylim.min, old_ylim.max);
                            anim_controller.animate_axis_limits(*ax,
                                                                target_x,
                                                                target_y,
                                                                0.25f,
                                                                ease::ease_out);
                            set_axes_view(after2d, ax.get(), target_x, target_y);
                        }
                        for (auto& ax_base : active_figure->all_axes_mut())
                        {
                            if (!ax_base)
                                continue;
                            if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                                ax3d->auto_fit();
                        }
                        auto after = capture_figure_axes(*active_figure);
                        after.entries.clear();
                        undo_mgr.begin_group("Reset view");
                        input_handler.record_view_change(active_figure,
                                                         "Reset view",
                                                         before2d,
                                                         std::move(after2d));
                        if (!before.entries3d.empty())
                            undo_mgr.push(UndoAction{"Reset 3D view",
                                                     [before]() { restore_figure_axes(before); },
                                                     [after]() { restore_figure_axes(after); }});
                        undo_mgr.end_group();
                    }});

    // ─── Auto-Fit ────────────────────────────────────────────────────────
    cmds.push_back({"view.autofit",
                    "Fit Active Axes",
                    "A",
                    "View",
                    0,
                    [&]()
                    {
                        if (auto* ax3d = dynamic_cast<Axes3D*>(input_handler.keyboard_axes_base()))
                        {
                            const auto   before_x   = ax3d->x_limits();
                            const auto   before_y   = ax3d->y_limits();
                            const auto   before_z   = ax3d->z_limits();
                            const Camera before_cam = ax3d->camera();
                            ax3d->auto_fit();
                            axis_link_mgr.propagate_from_3d(ax3d);
                            const auto   after_x   = ax3d->x_limits();
                            const auto   after_y   = ax3d->y_limits();
                            const auto   after_z   = ax3d->z_limits();
                            const Camera after_cam = ax3d->camera();
                            Axes3D*      ax        = ax3d;
                            undo_mgr.push(
                                UndoAction{"Auto-fit 3D axes",
                                           [ax, before_x, before_y, before_z, before_cam]()
                                           {
                                               ax->xlim(before_x.min, before_x.max);
                                               ax->ylim(before_y.min, before_y.max);
                                               ax->zlim(before_z.min, before_z.max);
                                               ax->camera() = before_cam;
                                               ax->camera().update_position_from_orbit();
                                           },
                                           [ax, after_x, after_y, after_z, after_cam]()
                                           {
                                               ax->xlim(after_x.min, after_x.max);
                                               ax->ylim(after_y.min, after_y.max);
                                               ax->zlim(after_z.min, after_z.max);
                                               ax->camera() = after_cam;
                                               ax->camera().update_position_from_orbit();
                                           }});
                        }
                        else if (auto* ax = input_handler.keyboard_axes())
                        {
                            auto before = input_handler.capture_view(ax);
                            ax->auto_fit();
                            axis_link_mgr.propagate_limits(ax, ax->x_limits(), ax->y_limits());
                            input_handler.record_view_change(nullptr,
                                                             "Auto-fit axes",
                                                             std::move(before),
                                                             input_handler.capture_view(ax));
                        }
                    }});

    // The 2D axes a menu or palette command acts on: the hovered / right-
    // clicked one, else the last one clicked, else the figure's first.
    auto command_axes = [&]() -> Axes*
    {
        if (!active_figure)
            return nullptr;
        auto owned = [&](const Axes* ax)
        {
            if (!ax)
                return false;
            for (const auto& a : active_figure->axes())
            {
                if (a.get() == ax)
                    return true;
            }
            return false;
        };
        if (owned(input_handler.active_axes()))
            return input_handler.active_axes();
        if (owned(input_handler.last_pressed_axes()))
            return input_handler.last_pressed_axes();
        for (auto& a : active_figure->axes_mut())
        {
            if (a)
                return a.get();
        }
        return nullptr;
    };

    // ─── X axis as date/time ─────────────────────────────────────────────
    cmds.push_back({"axes.toggle_x_datetime",
                    "X Axis as Date/Time",
                    "",
                    "Axes",
                    static_cast<uint16_t>(ui::Icon::Clock),
                    [&, command_axes]()
                    {
                        Axes* target = command_axes();
                        if (!target)
                            return;
                        // Subplots that share their x axis switch together.
                        std::vector<Axes*> axes;
                        if (active_figure->share_x() != ShareAxes::None)
                        {
                            for (auto& a : active_figure->axes_mut())
                            {
                                if (a)
                                    axes.push_back(a.get());
                            }
                        }
                        else
                        {
                            axes.push_back(target);
                        }
                        const bool on    = !target->xaxis_datetime();
                        auto       apply = [axes](bool value) { set_x_axis_datetime(axes, value); };
                        apply(on);
                        undo_mgr.push(UndoAction{on ? "X axis as date/time" : "X axis as seconds",
                                                 [apply, on]() { apply(!on); },
                                                 [apply, on]() { apply(on); }});
                    }});

    // ─── Add subplot ─────────────────────────────────────────────────────
    cmds.push_back({"figure.add_subplot_below",
                    "Add Subplot Below",
                    "",
                    "Figure",
                    static_cast<uint16_t>(ui::Icon::Plus),
                    [&, command_axes]()
                    {
                        if (active_figure)
                            add_subplot(*active_figure, command_axes(), false);
                    }});
    cmds.push_back({"figure.add_subplot_right",
                    "Add Subplot Right",
                    "",
                    "Figure",
                    static_cast<uint16_t>(ui::Icon::Plus),
                    [&, command_axes]()
                    {
                        if (active_figure)
                            add_subplot(*active_figure, command_axes(), true);
                    }});

    // ─── Toggle Grid ─────────────────────────────────────────────────────
    cmds.push_back(
        {"view.toggle_grid",
         "Toggle Grid",
         "G",
         "View",
         static_cast<uint16_t>(ui::Icon::Grid),
         [&]()
         {
             if (!active_figure)
                 return;
             Figure* fig = active_figure;
             undo_mgr.begin_group("Toggle grid");
             undoable_toggle_grid_all(&undo_mgr, *fig);
             for (auto& ax_base : fig->all_axes_mut())
             {
                 if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                 {
                     auto old_planes = ax3d->grid_planes();
                     bool was_on     = (old_planes != Axes3D::GridPlane::None);
                     auto new_planes = was_on ? Axes3D::GridPlane::None : Axes3D::GridPlane::All;
                     ax3d->grid_planes(new_planes);
                     Axes3D* ax = ax3d;
                     undo_mgr.push(UndoAction{was_on ? "Hide 3D grid" : "Show 3D grid",
                                              [ax, old_planes]() { ax->grid_planes(old_planes); },
                                              [ax, new_planes]() { ax->grid_planes(new_planes); },
                                              fig});
                 }
             }
             undo_mgr.end_group();
         }});

    // ─── Toggle Crosshair ────────────────────────────────────────────────
    cmds.push_back({"view.toggle_crosshair",
                    "Toggle Crosshair",
                    "C",
                    "View",
                    static_cast<uint16_t>(ui::Icon::Crosshair),
                    [&]()
                    {
                        if (data_interaction)
                        {
                            bool old_val = data_interaction->crosshair_active();
                            data_interaction->toggle_crosshair();
                            bool new_val = data_interaction->crosshair_active();
                            undo_mgr.push(
                                UndoAction{new_val ? "Show crosshair" : "Hide crosshair",
                                           [&data_interaction, old_val]()
                                           {
                                               if (data_interaction)
                                                   data_interaction->set_crosshair(old_val);
                                           },
                                           [&data_interaction, new_val]()
                                           {
                                               if (data_interaction)
                                                   data_interaction->set_crosshair(new_val);
                                           }});
                        }
                    }});

    // ─── 3D spike lines (hover guides to the back panes) ─────────────────
    cmds.push_back({"view.toggle_spikes_3d",
                    "Toggle 3D Spike Lines",
                    "",
                    "View",
                    static_cast<uint16_t>(ui::Icon::Crosshair),
                    [&]()
                    {
                        if (!data_interaction)
                            return;
                        const bool old_val = data_interaction->spikes3d_active();
                        const bool new_val = !old_val;
                        data_interaction->set_spikes3d(new_val);
                        undo_mgr.push(
                            UndoAction{new_val ? "Show 3D spike lines" : "Hide 3D spike lines",
                                       [&data_interaction, old_val]()
                                       {
                                           if (data_interaction)
                                               data_interaction->set_spikes3d(old_val);
                                       },
                                       [&data_interaction, new_val]()
                                       {
                                           if (data_interaction)
                                               data_interaction->set_spikes3d(new_val);
                                       }});
                    }});

    // ─── Compare at X (crosshair readout of every series) ────────────────
    cmds.push_back({"view.toggle_compare_at_x",
                    "Toggle Compare-at-X Readout",
                    "Shift+C",
                    "View",
                    static_cast<uint16_t>(ui::Icon::Crosshair),
                    [&, brought_crosshair = std::make_shared<bool>(false)]()
                    {
                        if (!data_interaction)
                            return;
                        // Turning it on also shows the crosshair it rides on;
                        // turning it off hides a crosshair this command showed
                        // (one that was already on stays).
                        if (!data_interaction->crosshair_active())
                        {
                            data_interaction->set_crosshair(true);
                            data_interaction->set_compare_enabled(true);
                            *brought_crosshair = true;
                            return;
                        }
                        const bool on = !data_interaction->compare_enabled();
                        data_interaction->set_compare_enabled(on);
                        if (!on && *brought_crosshair)
                            data_interaction->set_crosshair(false);
                        *brought_crosshair = false;
                    }});

    // ─── Remove all data tips and the measurement ────────────────────────
    cmds.push_back({"view.clear_data_tips",
                    "Remove All Data Tips and Measurements",
                    "Shift+Escape",
                    "View",
                    0,
                    [&]()
                    {
                        input_handler.dismiss_tool_results();
                        if (data_interaction && active_figure)
                            clear_figure_markers_undoable(*data_interaction,
                                                          *active_figure,
                                                          &undo_mgr,
                                                          [&active_figure]()
                                                          { return active_figure; });
                    }});

    cmds.push_back({"view.compare_toggle_nearest",
                    "Compare at X: Toggle Nearest Sample / Interpolate",
                    "",
                    "View",
                    0,
                    [&]()
                    {
                        if (!data_interaction)
                            return;
                        data_interaction->set_compare_mode(data_interaction->compare_mode()
                                                                   == probe::ProbeMode::Interpolate
                                                               ? probe::ProbeMode::Nearest
                                                               : probe::ProbeMode::Interpolate);
                    }});

    cmds.push_back({"view.compare_toggle_sort",
                    "Compare at X: Toggle Sort by Value / Legend Order",
                    "",
                    "View",
                    0,
                    [&]()
                    {
                        if (!data_interaction)
                            return;
                        data_interaction->set_compare_sort(
                            data_interaction->compare_sort() == probe::CompareSort::ValueDescending
                                ? probe::CompareSort::Legend
                                : probe::CompareSort::ValueDescending);
                    }});

    // ─── Toggle Legend ───────────────────────────────────────────────────
    cmds.push_back({"view.toggle_legend",
                    "Toggle Legend",
                    "L",
                    "View",
                    static_cast<uint16_t>(ui::Icon::Eye),
                    [&]()
                    {
                        if (!active_figure)
                            return;
                        undoable_toggle_legend(&undo_mgr, *active_figure);
                    }});

    // ─── Toggle Border ───────────────────────────────────────────────────
    cmds.push_back({"view.toggle_border",
                    "Toggle Border",
                    "B",
                    "View",
                    0,
                    [&]()
                    {
                        if (!active_figure)
                            return;
                        Figure* fig = active_figure;
                        undo_mgr.begin_group("Toggle border");
                        undoable_toggle_border_all(&undo_mgr, *fig);
                        for (auto& ax_base : fig->all_axes_mut())
                        {
                            if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                            {
                                bool old_val = ax3d->show_bounding_box();
                                bool new_val = !old_val;
                                ax3d->show_bounding_box(new_val);
                                Axes3D* ax = ax3d;
                                undo_mgr.push(UndoAction{
                                    new_val ? "Show 3D bounding box" : "Hide 3D bounding box",
                                    [ax, old_val]() { ax->show_bounding_box(old_val); },
                                    [ax, new_val]() { ax->show_bounding_box(new_val); },
                                    fig});
                            }
                        }
                        undo_mgr.end_group();
                    }});

    // ─── Toggle Fullscreen ───────────────────────────────────────────────
    // F gives the canvas to the active figure: side panels and the nav rail
    // hide, and a split canvas shows only the active pane (the other panes'
    // figures become its tabs).  F again puts back exactly what was there.
    // A view toggle, so it never goes on the undo stack.
    {
        struct Fullscreen
        {
            bool                                      active = false;
            std::vector<std::pair<std::string, bool>> panels;
            bool                                      nav_rail  = true;
            bool                                      inspector = false;   // no-shell path
            bool                                      maximized = false;   // the canvas was split
            dock_arrange::Snapshot                    before;
            dock_arrange::Snapshot                    after;
        };
        auto state = std::make_shared<Fullscreen>();
        cmds.push_back(
            {"view.fullscreen",
             "Toggle Fullscreen Canvas",
             "F",
             "View",
             static_cast<uint16_t>(ui::Icon::Fullscreen),
             [&, state]()
             {
                 static constexpr const char* k_panel_ids[] = {"core.inspector",
                                                               "core.data",
                                                               "core.timeline",
                                                               "core.curve_editor",
                                                               "core.topics",
                                                               "core.logs",
                                                               "core.plugins"};
                 auto*       shell = ui_ctx.app_shell.get();
                 Fullscreen& fs    = *state;
                 if (!fs.active)
                 {
                     fs.active = true;
                     fs.panels.clear();
                     if (shell)
                     {
                         for (const char* pid : k_panel_ids)
                         {
                             const bool vis = shell->panel_visible(pid);
                             fs.panels.emplace_back(pid, vis);
                             if (vis)
                                 shell->set_panel_visible(pid, false);
                         }
                     }
                     else if (imgui_ui)
                     {
                         fs.inspector = imgui_ui->get_layout_manager().is_inspector_visible();
                         imgui_ui->get_layout_manager().set_inspector_visible(false);
                     }
                     if (imgui_ui)
                     {
                         fs.nav_rail = imgui_ui->is_nav_rail_visible();
                         imgui_ui->set_nav_rail_visible(false);
                     }
                     fs.maximized = dock_system.is_split();
                     if (fs.maximized)
                     {
                         fs.before = dock_arrange::capture(dock_system);
                         dock_arrange::Snapshot one;
                         auto leaf     = std::make_shared<dock_arrange::Node>();
                         leaf->figures = {fs.before.active};
                         leaf->active  = fs.before.active;
                         one.root      = leaf;
                         one.active    = fs.before.active;
                         // Every other figure becomes a tab of the one pane.
                         dock_arrange::restore(dock_system, one, fig_mgr.figure_ids());
                         fs.after = dock_arrange::capture(dock_system);
                     }
                     ui_ctx.toasts.info_replacing("view.fullscreen",
                                                  "Fullscreen canvas",
                                                  "Press F to restore the layout");
                     return;
                 }
                 fs.active = false;
                 if (shell)
                 {
                     for (const auto& [pid, vis] : fs.panels)
                         if (shell->panel_visible(pid) != vis)
                             shell->set_panel_visible(pid, vis);
                 }
                 else if (imgui_ui)
                 {
                     imgui_ui->get_layout_manager().set_inspector_visible(fs.inspector);
                 }
                 if (imgui_ui)
                     imgui_ui->set_nav_rail_visible(fs.nav_rail);
                 // The panes come back unless the layout was changed meanwhile.
                 if (fs.maximized && dock_arrange::capture(dock_system) == fs.after)
                 {
                     dock_arrange::restore(dock_system, fs.before, fig_mgr.figure_ids());
                     if (fig_mgr.get_figure(dock_system.active_figure_index()))
                         fig_mgr.queue_switch(dock_system.active_figure_index());
                 }
                 fs.maximized = false;
             }});
    }

    // ─── Home ────────────────────────────────────────────────────────────
    cmds.push_back(
        {"view.home",
         "Original View",
         "Home",
         "View",
         static_cast<uint16_t>(ui::Icon::Home),
         [&]()
         {
             if (!active_figure)
                 return;
             const ViewState before2d = InputHandler::capture_figure_view(*active_figure);
             auto            before   = capture_figure_axes(*active_figure);
             before.entries.clear();
             auto& active_vm = fig_mgr.active_state();
             for (auto& ax : active_figure->axes_mut())
             {
                 if (!ax)
                     continue;
                 auto it = active_vm.home_limits().find(ax.get());
                 if (it != active_vm.home_limits().end())
                 {
                     ax->xlim(it->second.x.min, it->second.x.max);
                     ax->ylim(it->second.y.min, it->second.y.max);
                 }
                 else
                 {
                     ax->auto_fit();
                 }
             }
             for (auto& ax_base : active_figure->all_axes_mut())
             {
                 if (ax_base)
                 {
                     if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                     {
                         // Fit the framing, then turn the camera back to
                         // the view the axes started with.
                         ax3d->auto_fit();
                         active_vm.restore_home_camera(*ax3d);
                     }
                 }
             }
             auto after = capture_figure_axes(*active_figure);
             after.entries.clear();
             undo_mgr.begin_group("Restore original view");
             input_handler.record_view_change(active_figure,
                                              "Restore original view",
                                              before2d,
                                              InputHandler::capture_figure_view(*active_figure));
             if (!before.entries3d.empty())
                 undo_mgr.push(UndoAction{"Restore original 3D view",
                                          [before]() { restore_figure_axes(before); },
                                          [after]() { restore_figure_axes(after); }});
             undo_mgr.end_group();
         }});

    // ─── Zoom helper ─────────────────────────────────────────────────────
    // Zoom by `factor` (new span / old span) about the centre of the visible
    // data of every 2D series type (detail::data_center), falling back to the
    // view centre.  Works in axis space (log axes zoom by ratios) and in
    // double precision (epoch-scale limits).
    // A selected data tip on the axes is the centre instead, so = / - zoom
    // in on the value being read.
    auto zoom_about_data_center =
        [&data_interaction](Axes& ax, double factor) -> std::pair<AxisLimits, AxisLimits>
    {
        // No data: NaN centre keeps the current view centre.
        double cx = std::numeric_limits<double>::quiet_NaN();
        double cy = cx;
        if (!data_interaction || !data_interaction->selected_tip_position(ax, cx, cy))
            detail::data_center(ax, cx, cy);
        return {zoom_limits_centered(ax.xscale(), ax.x_limits(), cx, factor),
                zoom_limits_centered(ax.yscale(), ax.y_limits(), cy, factor)};
    };

    // ─── Keyboard view change ────────────────────────────────────────────
    // Set ax's limits, move every axes linked to it the way a mouse drag does
    // (AxisLinkManager), and record one view-history entry (and undo step)
    // covering all of them.
    auto set_view_limits =
        [&input_handler,
         &axis_link_mgr](Axes& ax, AxisLimits new_x, AxisLimits new_y, const char* label)
    {
        auto before = input_handler.capture_view(&ax);
        ax.xlim(new_x.min, new_x.max);
        ax.ylim(new_y.min, new_y.max);
        axis_link_mgr.propagate_limits(&ax, ax.x_limits(), ax.y_limits());
        input_handler.record_view_change(nullptr,
                                         label,
                                         std::move(before),
                                         input_handler.capture_view(&ax));
    };

    // Pan by `fx` / `fy` of the visible span, in axis space: a log axis moves
    // by a ratio (never to zero or below), like a mouse drag.
    auto pan_view =
        [&input_handler, &axis_link_mgr, &undo_mgr, set_view_limits](double fx, double fy)
    {
        if (auto* ax3d = dynamic_cast<Axes3D*>(input_handler.keyboard_axes_base()))
        {
            const auto& vp       = ax3d->viewport();
            const float vp_w     = vp.w > 1.0f ? vp.w : 800.0f;
            const float vp_h     = vp.h > 1.0f ? vp.h : 600.0f;
            const auto  before_x = ax3d->x_limits();
            const auto  before_y = ax3d->y_limits();
            const auto  before_z = ax3d->z_limits();
            ax3d->pan_limits(static_cast<float>(-fx * vp_w),
                             static_cast<float>(fy * vp_h),
                             vp_w,
                             vp_h);
            axis_link_mgr.propagate_from_3d(ax3d);
            const auto after_x = ax3d->x_limits();
            const auto after_y = ax3d->y_limits();
            const auto after_z = ax3d->z_limits();
            Axes3D*    ax      = ax3d;
            undo_mgr.push(UndoAction{"Pan 3D",
                                     [ax, before_x, before_y, before_z]()
                                     {
                                         ax->xlim(before_x.min, before_x.max);
                                         ax->ylim(before_y.min, before_y.max);
                                         ax->zlim(before_z.min, before_z.max);
                                     },
                                     [ax, after_x, after_y, after_z]()
                                     {
                                         ax->xlim(after_x.min, after_x.max);
                                         ax->ylim(after_y.min, after_y.max);
                                         ax->zlim(after_z.min, after_z.max);
                                     }});
            return;
        }
        auto* ax = input_handler.keyboard_axes();
        if (!ax)
            return;
        set_view_limits(*ax,
                        pan_limits(ax->xscale(), ax->x_limits(), fx),
                        pan_limits(ax->yscale(), ax->y_limits(), fy),
                        "Pan view");
    };

    // ─── Zoom In ─────────────────────────────────────────────────────────
    cmds.push_back({"view.zoom_in",
                    "Zoom In",
                    "=",
                    "View",
                    static_cast<uint16_t>(ui::Icon::ZoomIn),
                    [&, zoom_about_data_center, set_view_limits]()
                    {
                        if (auto* ax3d = dynamic_cast<Axes3D*>(input_handler.keyboard_axes_base()))
                        {
                            const auto before_x = ax3d->x_limits();
                            const auto before_y = ax3d->y_limits();
                            const auto before_z = ax3d->z_limits();
                            ax3d->zoom_limits(0.75f);
                            axis_link_mgr.propagate_from_3d(ax3d);
                            const auto after_x = ax3d->x_limits();
                            const auto after_y = ax3d->y_limits();
                            const auto after_z = ax3d->z_limits();
                            Axes3D*    ax      = ax3d;
                            undo_mgr.push(UndoAction{"Zoom in 3D",
                                                     [ax, before_x, before_y, before_z]()
                                                     {
                                                         ax->xlim(before_x.min, before_x.max);
                                                         ax->ylim(before_y.min, before_y.max);
                                                         ax->zlim(before_z.min, before_z.max);
                                                     },
                                                     [ax, after_x, after_y, after_z]()
                                                     {
                                                         ax->xlim(after_x.min, after_x.max);
                                                         ax->ylim(after_y.min, after_y.max);
                                                         ax->zlim(after_z.min, after_z.max);
                                                     }});
                        }
                        else if (auto* ax = input_handler.keyboard_axes())
                        {
                            const auto [new_x, new_y] = zoom_about_data_center(*ax, 0.75);
                            set_view_limits(*ax, new_x, new_y, "Zoom in");
                        }
                    }});

    // ─── Zoom Out ────────────────────────────────────────────────────────
    cmds.push_back({"view.zoom_out",
                    "Zoom Out",
                    "-",
                    "View",
                    0,
                    [&, zoom_about_data_center, set_view_limits]()
                    {
                        if (auto* ax3d = dynamic_cast<Axes3D*>(input_handler.keyboard_axes_base()))
                        {
                            const auto before_x = ax3d->x_limits();
                            const auto before_y = ax3d->y_limits();
                            const auto before_z = ax3d->z_limits();
                            ax3d->zoom_limits(1.25f);
                            axis_link_mgr.propagate_from_3d(ax3d);
                            const auto after_x = ax3d->x_limits();
                            const auto after_y = ax3d->y_limits();
                            const auto after_z = ax3d->z_limits();
                            Axes3D*    ax      = ax3d;
                            undo_mgr.push(UndoAction{"Zoom out 3D",
                                                     [ax, before_x, before_y, before_z]()
                                                     {
                                                         ax->xlim(before_x.min, before_x.max);
                                                         ax->ylim(before_y.min, before_y.max);
                                                         ax->zlim(before_z.min, before_z.max);
                                                     },
                                                     [ax, after_x, after_y, after_z]()
                                                     {
                                                         ax->xlim(after_x.min, after_x.max);
                                                         ax->ylim(after_y.min, after_y.max);
                                                         ax->zlim(after_z.min, after_z.max);
                                                     }});
                        }
                        else if (auto* ax = input_handler.keyboard_axes())
                        {
                            const auto [new_x, new_y] = zoom_about_data_center(*ax, 1.25);
                            set_view_limits(*ax, new_x, new_y, "Zoom out");
                        }
                    }});

    // ─── Pan commands ────────────────────────────────────────────────────
    // Left / Right step the selected data tip(s) along their series when
    // there are any (Esc deselects), and pan the view otherwise.  With Shift
    // (also bound) a tip steps 10 samples.
    cmds.push_back({"view.pan_left",
                    "Pan Left",
                    "Left",
                    "View",
                    0,
                    [pan_view, &data_interaction]()
                    {
                        if (data_interaction && data_interaction->step_selected_markers(-1))
                            return;
                        pan_view(-0.1, 0.0);
                    }});

    cmds.push_back({"view.pan_right",
                    "Pan Right",
                    "Right",
                    "View",
                    0,
                    [pan_view, &data_interaction]()
                    {
                        if (data_interaction && data_interaction->step_selected_markers(1))
                            return;
                        pan_view(0.1, 0.0);
                    }});

    // Ctrl+Left / Ctrl+Right: selected data tips jump to the previous / next
    // peak or trough of their series.
    cmds.push_back({"view.tip_prev_extremum",
                    "Data Tip: Previous Peak or Trough",
                    "Ctrl+Left",
                    "View",
                    0,
                    [&data_interaction]()
                    {
                        if (data_interaction)
                            data_interaction->step_selected_markers(-1, true);
                    }});
    cmds.push_back({"view.tip_next_extremum",
                    "Data Tip: Next Peak or Trough",
                    "Ctrl+Right",
                    "View",
                    0,
                    [&data_interaction]()
                    {
                        if (data_interaction)
                            data_interaction->step_selected_markers(1, true);
                    }});

    // D: pin a data tip from the keyboard, on the selected series (Tab), else
    // the first one, at the sample nearest the view centre.  It is selected,
    // so the arrows step it and = / - zoom about it.
    cmds.push_back({"view.add_data_tip",
                    "Add Data Tip at View Centre",
                    "D",
                    "View",
                    0,
                    [&]()
                    {
                        Axes* ax = input_handler.keyboard_axes();
                        if (!data_interaction || !ax)
                            return;
                        const Series* preferred = nullptr;
                        if (imgui_ui && imgui_ui->is_initialized())
                        {
                            const auto& sel = imgui_ui->selection_context();
                            if (sel.type == ui::SelectionType::Series)
                                preferred = sel.series;
                        }
                        const AxisLimits xl = ax->x_limits();
                        const ScaleType  xs = ax->xscale();
                        const double     cx = from_axis_space(
                            xs,
                            0.5 * (to_axis_space(xs, xl.min) + to_axis_space(xs, xl.max)));
                        data_interaction->add_tip_near_x(*ax, preferred, cx);
                    }});

    cmds.push_back(
        {"view.pan_up", "Pan Up", "Up", "View", 0, [pan_view]() { pan_view(0.0, 0.1); }});

    cmds.push_back(
        {"view.pan_down", "Pan Down", "Down", "View", 0, [pan_view]() { pan_view(0.0, -0.1); }});

    // ─── 3D camera views ─────────────────────────────────────────────────
    // Apply `fn` to the 3D axes under the cursor, or else to every 3D axes
    // of the active figure, as one undo step.
    auto for_target_axes3d = [&](const char* group, auto&& fn)
    {
        if (auto* ax3d = dynamic_cast<Axes3D*>(input_handler.active_axes_base()))
        {
            fn(ax3d);
            return;
        }
        if (!active_figure)
            return;
        undo_mgr.begin_group(group);
        for (auto& ax_base : active_figure->all_axes_mut())
        {
            if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                fn(ax3d);
        }
        undo_mgr.end_group();
    };

    for (const ViewPresetInfo& info : VIEW_PRESETS)
    {
        const Camera::ViewPreset preset = info.preset;
        cmds.push_back({info.command_id,
                        info.label,
                        info.shortcut,
                        "View",
                        0,
                        [&, for_target_axes3d, preset]()
                        {
                            for_target_axes3d(
                                "3D view preset",
                                [&](Axes3D* ax)
                                { input_handler.apply_axes3d_view_preset(ax, preset); });
                        }});
    }

    cmds.push_back({"view.3d_toggle_projection",
                    "3D View: Toggle Perspective / Orthographic",
                    "Alt+0",
                    "View",
                    0,
                    [&, for_target_axes3d]()
                    {
                        for_target_axes3d("Toggle 3D projection",
                                          [&](Axes3D* ax)
                                          { input_handler.toggle_axes3d_projection(ax); });
                    }});

    cmds.push_back({"view.3d_equal_aspect",
                    "3D View: Toggle Equal Aspect (Axis Equal)",
                    "",
                    "View",
                    0,
                    [&, for_target_axes3d]()
                    {
                        for_target_axes3d("Toggle 3D equal aspect",
                                          [&](Axes3D* ax)
                                          {
                                              const bool old_val = ax->equal_aspect();
                                              const bool new_val = !old_val;
                                              ax->equal_aspect(new_val);
                                              undo_mgr.push(UndoAction{
                                                  new_val ? "Equal 3D aspect" : "Free 3D aspect",
                                                  [ax, old_val]() { ax->equal_aspect(old_val); },
                                                  [ax, new_val]() { ax->equal_aspect(new_val); }});
                                          });
                    }});

    // ─── View history (Back / Forward) ───────────────────────────────────
    // Walk the view states of the figure under the pointer (else the active
    // one).  Not undo steps themselves; see ui/input/view_history.hpp.
    auto history_figure = [&input_handler, &active_figure]() -> Figure*
    { return input_handler.figure() ? input_handler.figure() : active_figure; };
    cmds.push_back({"view.back",
                    "Back (Previous View)",
                    "Alt+Left",
                    "View",
                    static_cast<uint16_t>(ui::Icon::ArrowLeft),
                    [&input_handler, history_figure]()
                    { input_handler.view_back(history_figure()); }});
    cmds.push_back({"view.forward",
                    "Forward (Next View)",
                    "Alt+Right",
                    "View",
                    static_cast<uint16_t>(ui::Icon::ArrowRight),
                    [&input_handler, history_figure]()
                    { input_handler.view_forward(history_figure()); }});
    // ─── Live follow ─────────────────────────────────────────────────────
    // End: every live (presented-buffer) axes of the figure follows new data
    // again, like clicking its "Paused" pill.
    cmds.push_back({"view.follow_live",
                    "Follow Live Data",
                    "End",
                    "View",
                    0,
                    [&]()
                    {
                        if (!active_figure)
                            return;
                        for (auto& ax : active_figure->axes_mut())
                            if (ax && ax->has_presented_buffer())
                                ui::resume_live_follow(*ax);
                    }});

    // ─── Split commands ──────────────────────────────────────────────────
    // Every command below is one undo step: the whole pane tree (tabs of each
    // pane, sizes, active pane) is captured before and after, and a figure
    // the command created for a new pane is closed again by undo.
    struct DockStep
    {
        dock_arrange::Snapshot before;
        dock_arrange::Snapshot after;
        std::vector<FigureId>  created;
    };
    auto figures_without = [&fig_mgr](const std::vector<FigureId>& drop)
    {
        std::vector<FigureId> ids;
        for (FigureId id : fig_mgr.figure_ids())
            if (std::find(drop.begin(), drop.end(), id) == drop.end())
                ids.push_back(id);
        return ids;
    };
    auto dock_step =
        [&, figures_without](const std::string& description, std::function<void()> action)
    {
        auto run = [&fig_mgr, &dock_system, action](DockStep& step)
        {
            const std::vector<FigureId> ids_before = fig_mgr.figure_ids();
            step.before                            = dock_arrange::capture(dock_system);
            action();
            step.after = dock_arrange::capture(dock_system);
            step.created.clear();
            for (FigureId id : fig_mgr.figure_ids())
                if (std::find(ids_before.begin(), ids_before.end(), id) == ids_before.end())
                    step.created.push_back(id);
        };
        auto step = std::make_shared<DockStep>();
        run(*step);
        if (step->created.empty() && step->before == step->after)
            return;
        undo_mgr.push(UndoAction{
            description,
            [&fig_mgr, &dock_system, step, figures_without]()
            {
                dock_arrange::restore(dock_system, step->before, figures_without(step->created));
                for (FigureId id : step->created)
                    fig_mgr.queue_close_keep_window(id);
                if (fig_mgr.get_figure(dock_system.active_figure_index()))
                    fig_mgr.queue_switch(dock_system.active_figure_index());
            },
            [&fig_mgr, &dock_system, step, run, figures_without]()
            {
                if (!step->created.empty())
                {
                    // The figure made for the new pane is gone: make it again.
                    DockStep again;
                    run(again);
                    step->after   = again.after;
                    step->created = again.created;
                    return;
                }
                dock_arrange::restore(dock_system, step->after, figures_without({}));
                if (fig_mgr.get_figure(dock_system.active_figure_index()))
                    fig_mgr.queue_switch(dock_system.active_figure_index());
            }});
    };

    // Tab moves made with the mouse (tab menu, drop on another pane's tabs)
    // are undo steps of the same kind.
    if (imgui_ui)
        imgui_ui->set_dock_step(dock_step);

    // Split the active pane: its ACTIVE tab moves into the new pane (right /
    // below) and stays focused; the pane keeps its other tabs.  A pane with
    // a single tab has nothing to move, so a new figure opens in the new one.
    auto do_split = [&](SplitDirection dir)
    {
        if (!dock_system.can_split())
        {
            ui_ctx.toasts.info(
                "Cannot split further",
                "A window holds at most " + std::to_string(SplitViewManager::MAX_PANES) + " panes");
            return;
        }
        SplitPane* pane = nullptr;
        if (dock_system.is_split())
        {
            pane = dock_system.split_view().active_pane();
        }
        else
        {
            // One pane: it shows every figure of the window (the per-frame
            // sync may not have listed a figure created this frame yet).
            pane = dock_system.split_view().root();
            if (pane)
            {
                for (FigureId id : fig_mgr.figure_ids())
                    if (!pane->has_figure(id))
                        pane->add_figure(id);
                const FigureId active = fig_mgr.active_index();
                for (size_t li = 0; li < pane->figure_indices().size(); ++li)
                    if (pane->figure_indices()[li] == active)
                        pane->set_active_local_index(li);
                dock_system.set_active_figure_index(active);
            }
        }
        if (!pane || !pane->is_leaf() || pane->figure_index() == INVALID_FIGURE_ID)
            return;

        if (pane->figure_count() < 2)
        {
            const FigureId anchor = pane->figure_index();
            dock_system.split_into_new_pane(anchor, fig_mgr.create_figure(), dir);
            return;
        }

        const FigureId moving = pane->figure_index();
        pane->remove_figure(moving);
        const FigureId staying  = pane->figure_index();
        SplitPane*     new_pane = dir == SplitDirection::Horizontal
                                      ? dock_system.split_figure_right(staying, moving)
                                      : dock_system.split_figure_down(staying, moving);
        if (!new_pane)
        {
            // Could not split after all: put the tab back.
            if (SplitPane* back = dock_system.split_view().pane_for_figure(staying))
                back->add_figure(moving);
        }
        dock_system.set_active_figure_index(moving);
        fig_mgr.queue_switch(moving);
    };

    cmds.push_back(
        {"view.split_right", "Split Right", "Ctrl+\\", "View", 0, [&, do_split, dock_step]() {
             dock_step("Split right", [do_split]() { do_split(SplitDirection::Horizontal); });
         }});

    cmds.push_back(
        {"view.split_down", "Split Down", "Ctrl+Shift+\\", "View", 0, [&, do_split, dock_step]() {
             dock_step("Split down", [do_split]() { do_split(SplitDirection::Vertical); });
         }});

    // The pane's tabs move to the neighbouring pane; no figure is closed.
    cmds.push_back({"view.close_split",
                    "Close Pane",
                    "Ctrl+Shift+W",
                    "View",
                    0,
                    [&, dock_step]()
                    {
                        if (!dock_system.is_split())
                            return;
                        dock_step("Close pane",
                                  [&]() {
                                      dock_arrange::close_pane_keep_tabs(
                                          dock_system,
                                          dock_system.active_figure_index());
                                  });
                    }});

    cmds.push_back({"view.reset_splits",
                    "Reset All Splits",
                    "",
                    "View",
                    0,
                    [&, dock_step]()
                    {
                        if (!dock_system.is_split())
                            return;
                        dock_step("Reset all splits", [&]() { dock_system.reset_splits(); });
                    }});

    // ─── Arrange: one equally sized pane per open figure ─────────────────
    auto arrange = [&, dock_step](dock_arrange::Mode mode, const char* description)
    {
        if (fig_mgr.count() < 2)
        {
            ui_ctx.toasts.info("Nothing to arrange", "Arranging needs two or more figures");
            return;
        }
        dock_step(description,
                  [&, mode]() {
                      dock_arrange::arrange(dock_system,
                                            fig_mgr.figure_ids(),
                                            mode,
                                            fig_mgr.active_index());
                  });
    };
    cmds.push_back(
        {"view.arrange_side_by_side", "Arrange Figures Side by Side", "", "View", 0, [arrange]() {
             arrange(dock_arrange::Mode::SideBySide, "Arrange side by side");
         }});
    cmds.push_back({"view.arrange_stacked", "Arrange Figures Stacked", "", "View", 0, [arrange]() {
                        arrange(dock_arrange::Mode::Stacked, "Arrange stacked");
                    }});
    cmds.push_back({"view.arrange_grid", "Arrange Figures in a Grid", "", "View", 0, [arrange]() {
                        arrange(dock_arrange::Mode::Grid, "Arrange in a grid");
                    }});

    cmds.push_back({"view.equalize_splits",
                    "Equalize Pane Sizes",
                    "Ctrl+Alt+=",
                    "View",
                    0,
                    [&, dock_step]()
                    {
                        if (!dock_system.is_split())
                            return;
                        dock_step("Equalize pane sizes",
                                  [&]() { dock_arrange::equalize(dock_system); });
                    }});

    cmds.push_back({"view.focus_next_pane",
                    "Focus Next Split Pane",
                    "Ctrl+Alt+Right",
                    "View",
                    0,
                    [&]()
                    {
                        if (dock_system.focus_adjacent_pane(+1))
                            fig_mgr.switch_to(dock_system.active_figure_index());
                    }});

    cmds.push_back({"view.focus_prev_pane",
                    "Focus Previous Split Pane",
                    "Ctrl+Alt+Left",
                    "View",
                    0,
                    [&]()
                    {
                        if (dock_system.focus_adjacent_pane(-1))
                            fig_mgr.switch_to(dock_system.active_figure_index());
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
