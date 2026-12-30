#include "command_availability.hpp"

#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/style.hpp>

#include <algorithm>
#include <initializer_list>
#include <string>

#include "command_context.hpp"
#include "core/figure_layout.hpp"
#include "core/flat_view.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/camera/view_presets.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/overlay/data_interaction.hpp"
#include "ui/overlay/marker_actions.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/app/csv_follow_host.hpp"
    #include "ui/commands/series_clipboard.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/commands/time_shift.hpp"
    #include "ui/imgui/imgui_integration.hpp"
#endif

namespace spectra
{

void bind_command_availability(CommandRegistry& registry, const CommandContext& ctx)
{
#ifdef SPECTRA_USE_IMGUI
    WindowUIContext* ui     = &ctx.ui_ctx;
    Figure**         active = ctx.active_figure;

    const auto figure = [ui, active]() -> Figure*
    {
        if (*active)
            return *active;
        return ui->fig_mgr ? ui->fig_mgr->active_figure() : nullptr;
    };
    using Reason   = std::string;
    const auto set = [&registry](std::initializer_list<const char*> ids, const auto& check)
    {
        for (const char* id : ids)
            registry.set_unavailable(id, check);
    };

    const auto needs_figure = [figure]()
    { return figure() ? Reason() : Reason("No figure is open"); };
    set({"view.reset",
         "view.autofit",
         "view.home",
         "view.zoom_in",
         "view.zoom_out",
         "view.back",
         "view.forward",
         "view.toggle_grid",
         "view.toggle_legend",
         "view.toggle_border",
         "view.follow_live",
         "view.add_data_tip",
         "view.split_right",
         "view.split_down",
         "file.save",
         "file.save_as",
         "file.save_figure",
         "file.export_dialog",
         "file.export_again",
         "file.export_png",
         "file.export_svg",
         "file.export_pdf",
         "file.export_html",
         "file.export_csv",
         "file.copy_to_clipboard",
         "tools.screenshot_window",
         "figure.close",
         "figure.move_to_window",
         "axes.edit_properties",
         "axes.toggle_x_datetime",
         "axes.toggle_x_log",
         "axes.toggle_y_log",
         "axes.link_x",
         "axes.link_y",
         "axes.link_z",
         "axes.link_all",
         "axes.unlink_all",
         "plot.hline",
         "plot.hline_zero",
         "plot.vline",
         "plot.vline_zero",
         "series.edit_style",
         "series.limits",
         "events.find",
         "events.marked",
         "series.cycle_selection",
         "series.cycle_selection_back",
         "data.copy_to_clipboard",
         "data.export_html_table",
         "data.fit",
         "figure.add_subplot_below",
         "figure.add_subplot_right",
         "figure.next_tab",
         "figure.prev_tab",
         "figure.tab_1",
         "figure.tab_2",
         "figure.tab_3",
         "figure.tab_4",
         "figure.tab_5",
         "figure.tab_6",
         "figure.tab_7",
         "figure.tab_8",
         "figure.tab_9",
         "plot.as_bar",
         "plot.as_histogram",
         "plot.as_line",
         "plot.as_scatter",
         "plot.as_states",
         "view.clear_data_tips",
         "view.compare_toggle_nearest",
         "view.compare_toggle_sort",
         "view.pan_down",
         "view.pan_left",
         "view.pan_right",
         "view.pan_up",
         "view.toggle_compare_at_x",
         "view.toggle_crosshair",
         "accessibility.copy_summary",
         "accessibility.sonify_series"},
        needs_figure);
    for (const std::string& name : style::available())
        registry.set_unavailable("style." + name, needs_figure);

    set({"data.follow_files"},
        [ui, figure]()
        {
            const Figure* fig = figure();
            if (!fig)
                return Reason("No figure is open");
            if (!ui->csv_follow)
                return Reason("Files cannot be followed in this window");
            return ui->csv_follow->files_of(*fig).empty()
                       ? Reason("No curve of the figure is from a CSV file")
                       : Reason();
        });

    set({"view.fit_y_visible", "view.keep_y_fitted"},
        [figure]()
        {
            const Figure* fig = figure();
            if (!fig)
                return Reason("No figure is open");
            return first_plot(*fig) ? Reason() : Reason("This works on 2D plots only");
        });

    set({"axes.time_zone_data", "axes.time_zone_utc", "axes.time_zone_local"},
        [figure]()
        {
            const Figure* fig = figure();
            if (!fig)
                return Reason("No figure is open");
            const bool dates = std::ranges::any_of(
                fig->axes(),
                [](const auto& ax)
                { return ax && (ax->xaxis_datetime() || ax->yaxis_datetime()); });
            return dates ? Reason() : Reason("No axis of the figure shows dates");
        });

    set({"file.data_bindings"},
        [ui]()
        {
            const LayoutSession& layouts = ui->layout_session;
            return layouts.is_visible() || layouts.has_bindings() ? Reason()
                                                                  : Reason("No layout is open");
        });
    set({"file.save_layout"},
        [figure]() { return figure() ? Reason() : Reason("Nothing to export"); });

    set({"view.page_up", "view.page_down"},
        [ui, figure]()
        {
            const Figure* fig = figure();
            if (!fig)
                return Reason("No figure is open");
            return fig->needs_scroll(ui->input_handler.visible_height())
                       ? Reason()
                       : Reason("All plots of the figure are in view");
        });

    set({"tool.box_zoom",
         "tool.select",
         "tool.measure",
         "tool.cursors",
         "tool.annotate",
         "tool.roi"},
        [figure]()
        {
            const Figure* fig = figure();
            return fig && !first_plot(*fig) && first_axes(*fig)
                       ? Reason("This tool works on 2D plots only")
                       : Reason();
        });

    const auto needs_3d = [ui, figure]() -> Reason
    {
        if (dynamic_cast<const Axes3D*>(ui->input_handler.active_axes_base()))
            return {};
        const Figure* fig = figure();
        if (!fig)
            return "No figure is open";
        for (const auto& ax : fig->all_axes())
            if (dynamic_cast<const Axes3D*>(ax.get()))
                return {};
        return "The figure has no 3D plot";
    };
    for (const ViewPresetInfo& info : VIEW_PRESETS)
        registry.set_unavailable(info.command_id, needs_3d);
    set({"view.3d_toggle_projection", "view.3d_equal_aspect"}, needs_3d);

    for (const auto& [id, plane] : {std::pair{"view.show_xy", FlatPlane::XY},
                                    std::pair{"view.show_xz", FlatPlane::XZ},
                                    std::pair{"view.show_yz", FlatPlane::YZ}})
        registry.set_unavailable(id,
                                 [ui, figure, plane]() -> Reason
                                 {
                                     Figure* fig = figure();
                                     if (!fig)
                                         return "No figure is open";
                                     return ui->imgui_ui->show_in_2d_blocked(
                                         *fig,
                                         ui->imgui_ui->dimension_target(*fig, true),
                                         plane);
                                 });
    set({"view.show_3d"},
        [ui, figure]() -> Reason
        {
            Figure* fig = figure();
            if (!fig)
                return "No figure is open";
            return ui->imgui_ui->show_in_3d_blocked(*fig,
                                                    ui->imgui_ui->dimension_target(*fig, false));
        });

    set({"series.copy", "series.cut", "series.delete"},
        [ui]() -> Reason
        {
            if (ui->imgui_ui
                && !series_ops::live_selection(ui->imgui_ui->series_ops_host(),
                                               ui->imgui_ui->selection_context())
                        .empty())
                return {};
            return "No series is selected";
        });
    set({"series.paste"},
        [ui, figure]() -> Reason
        {
            if (!figure())
                return "No figure is open";
            const auto* clip = ui->imgui_ui ? ui->imgui_ui->series_clipboard() : nullptr;
            return clip && clip->has_data() ? Reason() : Reason("No series was copied");
        });

    set({"table.go_to"},
        [ui, figure]()
        {
            const bool file = ui->imgui_ui && !ui->imgui_ui->table_panel().file().empty();
            return file || figure() ? Reason() : Reason("No figure is open");
        });

    set({"series.shift_in_time"},
        [figure]() -> Reason
        {
            const Figure* fig = figure();
            if (!fig)
                return "No figure is open";
            for (const Axes* axes : axes_with_twins(*fig))
                for (const auto& series : axes->series())
                    if (series && can_shift_in_time(*series))
                        return {};
            return "No line or scatter is plotted";
        });

    set({"edit.undo"},
        [ui]() { return ui->undo_mgr.can_undo() ? Reason() : Reason("Nothing to undo"); });
    set({"edit.redo"},
        [ui]() { return ui->undo_mgr.can_redo() ? Reason() : Reason("Nothing to redo"); });

    set({"view.close_split",
         "view.reset_splits",
         "view.equalize_splits",
         "view.focus_next_pane",
         "view.focus_prev_pane"},
        [ui]()
        { return ui->dock_system.is_split() ? Reason() : Reason("The canvas is not split"); });
    set({"view.tip_prev_extremum", "view.tip_next_extremum"},
        [ui, figure]()
        {
            if (ui->data_interaction && ui->data_interaction->selected_marker_count() > 0)
                return Reason();
            const Figure* fig = figure();
            if (ui->input_handler.tool_mode() == ToolMode::Cursors && ui->data_interaction && fig
                && ui->data_interaction->cursors_of(*fig))
                return Reason();
            return Reason("No data tip is selected");
        });
    set({"data.copy_data_tips", "data.export_data_tips"},
        [ui, figure]()
        {
            const Figure* fig = figure();
            return fig && ui->data_interaction
                           && !figure_marker_indices(ui->data_interaction->markers(), *fig).empty()
                       ? Reason()
                       : Reason("The figure has no data tips: click a point to pin one");
        });
    set({"view.clear_cursors"},
        [ui, figure]()
        {
            const Figure* fig = figure();
            return fig && ui->data_interaction && ui->data_interaction->cursors_of(*fig)
                       ? Reason()
                       : Reason("The figure has no cursors: place them with the Cursors tool");
        });
    set({"view.zoom_to_cursors"},
        [ui, figure]()
        {
            const Figure* fig   = figure();
            const auto    range = fig && ui->data_interaction
                                      ? ui->data_interaction->cursor_range(*fig)
                                      : std::nullopt;
            return range && range->x.lo < range->x.hi
                       ? Reason()
                       : Reason("Place both cursors first, with the Cursors tool");
        });

    set({"events.next", "events.previous"},
        [ui, figure]()
        {
            return ui->imgui_ui && ui->imgui_ui->events_panel().can_step(figure())
                       ? Reason()
                       : Reason("Search for events first, with Find Events");
        });
    set({"events.keep_range"},
        [ui, figure]()
        {
            const Figure* fig  = figure();
            const auto*   data = ui->data_interaction.get();
            return fig && data && (data->region_range() || data->cursor_range(*fig))
                       ? Reason()
                       : Reason("Drag a range with the ROI tool, or place two cursors, first");
        });

    // One toast, whatever is pressed how often.
    registry.set_on_unavailable([ui](const Command&, const std::string& reason)
                                { ui->toasts.info_replacing("command_unavailable", reason); });
#else
    (void)registry;
    (void)ctx;
#endif
}

}   // namespace spectra
