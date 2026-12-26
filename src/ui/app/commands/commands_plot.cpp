// commands_plot.cpp — Reference lines and function plot commands.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <utility>

#include "ui/app/window_ui_context.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/overlay/plot_overlay_dialog.hpp"
#include "ui/plot/plot_annotations.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/input/input.hpp"
    #include "ui/theme/icons.hpp"
#endif

namespace spectra
{

std::vector<CommandDescriptor> make_plot_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto&  ui_ctx        = ctx.ui_ctx;
    auto*& active_figure = *ctx.active_figure;
    auto&  imgui_ui      = ui_ctx.imgui_ui;
    auto&  input_handler = ui_ctx.input_handler;
    auto&  undo_mgr      = ui_ctx.undo_mgr;

    auto resolve_target_axes = [&input_handler, &active_figure]() -> Axes*
    {
        Axes* ax = input_handler.active_axes();
        if (!ax && active_figure)
        {
            Axes* last = input_handler.last_pressed_axes();
            if (last)
            {
                for (const auto& a : active_figure->axes())
                {
                    if (a.get() == last)
                    {
                        ax = last;
                        break;
                    }
                }
            }
        }
        if (!ax && active_figure)
            ax = first_plot(*active_figure);
        return ax;
    };

    // The open figure that owns @p ax (the undo step is recorded on it).
    auto figure_of = [&imgui_ui](Axes* ax) -> Figure*
    {
        if (!imgui_ui || !ax)
            return nullptr;
        const series_ops::Host&   host = imgui_ui->series_ops_host();
        const series_ops::AxesRef ref  = series_ops::find_axes(host, ax);
        return ref.axes && host.figure ? host.figure(ref.figure) : nullptr;
    };
    // A reference line at 0 as one undo step by node ID.
    auto add_zero_line = [&undo_mgr, figure_of](Axes* ax, bool horizontal, const std::string& desc)
    {
        if (!ax)
            return;
        const auto add = [&](StructureChange&)
        {
            if (horizontal)
                ui::add_horizontal_reference_line(*ax, 0.0, "y = 0");
            else
                ui::add_vertical_reference_line(*ax, 0.0, "x = 0");
        };
        if (Figure* fig = figure_of(ax))
            edit_structure(&undo_mgr, *fig, desc, add);
        else
        {
            StructureChange none;
            add(none);
        }
    };

    cmds.push_back({"plot.hline_zero",
                    "Add Y = 0 Line",
                    "",
                    "Plot",
                    0,
                    [resolve_target_axes, add_zero_line]()
                    { add_zero_line(resolve_target_axes(), true, "Add Y = 0 line"); }});

    cmds.push_back({"plot.vline_zero",
                    "Add X = 0 Line",
                    "",
                    "Plot",
                    0,
                    [resolve_target_axes, add_zero_line]()
                    { add_zero_line(resolve_target_axes(), false, "Add X = 0 line"); }});

    cmds.push_back({"plot.hline",
                    "Add Horizontal Line...",
                    "",
                    "Plot",
                    0,
                    [&imgui_ui, &undo_mgr, figure_of, resolve_target_axes]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Axes* ax = resolve_target_axes();
                        if (ax)
                            imgui_ui->plot_overlay_dialog().open(
                                figure_of(ax),
                                ax,
                                ui::PlotOverlayDialog::Mode::HorizontalLine,
                                &undo_mgr);
                    }});

    cmds.push_back({"plot.vline",
                    "Add Vertical Line...",
                    "",
                    "Plot",
                    0,
                    [&imgui_ui, &undo_mgr, figure_of, resolve_target_axes]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Axes* ax = resolve_target_axes();
                        if (ax)
                            imgui_ui->plot_overlay_dialog().open(
                                figure_of(ax),
                                ax,
                                ui::PlotOverlayDialog::Mode::VerticalLine,
                                &undo_mgr);
                    }});

    cmds.push_back({"plot.function",
                    "Plot Function...",
                    "",
                    "Plot",
                    0,
                    [&imgui_ui, &undo_mgr, figure_of, resolve_target_axes]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Axes* ax = resolve_target_axes();
                        if (ax)
                            imgui_ui->plot_overlay_dialog().open(
                                figure_of(ax),
                                ax,
                                ui::PlotOverlayDialog::Mode::Function,
                                &undo_mgr);
                    }});

    // Plot as Line / Scatter / Bar / Histogram / States (S2-38): the selected series,
    // else the only series of the current plot (as the Transforms menu).
    static constexpr std::pair<PlotKind, ui::Icon> PLOT_AS[] = {
        {PlotKind::Line, ui::Icon::ChartLine},
        {PlotKind::Scatter, ui::Icon::ScatterChart},
        {PlotKind::Bar, ui::Icon::BarChart},
        {PlotKind::Histogram, ui::Icon::BarChart},
        {PlotKind::States, ui::Icon::List},
    };
    for (const auto& item : PLOT_AS)
    {
        const PlotKind kind = item.first;
        cmds.push_back({plot_as_command_id(kind),
                        plot_as_command_label(kind),
                        "",
                        "Plot",
                        static_cast<uint16_t>(item.second),
                        [&imgui_ui, kind]()
                        {
                            if (imgui_ui && imgui_ui->is_initialized())
                                imgui_ui->plot_targets_as(kind);
                        }});
    }
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
