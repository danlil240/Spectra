// commands_plot.cpp — Reference lines and function plot commands.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <utility>

#include "ui/app/window_ui_context.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/undo_manager.hpp"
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
        if (!ax && active_figure && !active_figure->axes().empty())
            ax = active_figure->axes_mut()[0].get();
        return ax;
    };

    auto push_ref_line_undo = [&undo_mgr](Axes* ax, Series* created, const std::string& desc)
    {
        if (!ax || !created)
            return;
        auto         snap    = SeriesClipboard::snapshot(*created);
        const double x_off   = created->x_offset();
        const double y_off   = created->y_offset();
        auto         cur_ptr = std::make_shared<Series*>(created);
        undo_mgr.push(UndoAction{desc,
                                 [ax, cur_ptr]()
                                 {
                                     if (!*cur_ptr)
                                         return;
                                     const auto& sv = ax->series();
                                     for (size_t i = 0; i < sv.size(); ++i)
                                     {
                                         if (sv[i].get() == *cur_ptr)
                                         {
                                             ax->remove_series(i);
                                             *cur_ptr = nullptr;
                                             break;
                                         }
                                     }
                                 },
                                 [ax, cur_ptr, snap, x_off, y_off]()
                                 {
                                     Series* s = SeriesClipboard::paste_to(*ax, snap);
                                     if (s)
                                     {
                                         s->x_offset(x_off);
                                         s->y_offset(y_off);
                                         s->set_reference_line(true);
                                         s->set_excluded_from_autoscale(true);
                                         s->set_show_in_legend(false);
                                     }
                                     *cur_ptr = s;
                                 }});
    };

    cmds.push_back({"plot.hline_zero",
                    "Add Y = 0 Line",
                    "",
                    "Plot",
                    0,
                    [resolve_target_axes, push_ref_line_undo]()
                    {
                        Axes* ax = resolve_target_axes();
                        if (ax)
                        {
                            Series* s = &ui::add_horizontal_reference_line(*ax, 0.0, "y = 0");
                            push_ref_line_undo(ax, s, "Add Y = 0 line");
                        }
                    }});

    cmds.push_back({"plot.vline_zero",
                    "Add X = 0 Line",
                    "",
                    "Plot",
                    0,
                    [resolve_target_axes, push_ref_line_undo]()
                    {
                        Axes* ax = resolve_target_axes();
                        if (ax)
                        {
                            Series* s = &ui::add_vertical_reference_line(*ax, 0.0, "x = 0");
                            push_ref_line_undo(ax, s, "Add X = 0 line");
                        }
                    }});

    cmds.push_back({"plot.hline",
                    "Add Horizontal Line...",
                    "",
                    "Plot",
                    0,
                    [&imgui_ui, &undo_mgr, resolve_target_axes]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Axes* ax = resolve_target_axes();
                        if (ax)
                            imgui_ui->plot_overlay_dialog().open(
                                ax,
                                ui::PlotOverlayDialog::Mode::HorizontalLine,
                                &undo_mgr);
                    }});

    cmds.push_back({"plot.vline",
                    "Add Vertical Line...",
                    "",
                    "Plot",
                    0,
                    [&imgui_ui, &undo_mgr, resolve_target_axes]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Axes* ax = resolve_target_axes();
                        if (ax)
                            imgui_ui->plot_overlay_dialog().open(
                                ax,
                                ui::PlotOverlayDialog::Mode::VerticalLine,
                                &undo_mgr);
                    }});

    cmds.push_back({"plot.function",
                    "Plot Function...",
                    "",
                    "Plot",
                    0,
                    [&imgui_ui, &undo_mgr, resolve_target_axes]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Axes* ax = resolve_target_axes();
                        if (ax)
                            imgui_ui->plot_overlay_dialog().open(
                                ax,
                                ui::PlotOverlayDialog::Mode::Function,
                                &undo_mgr);
                    }});

    // Plot as Line / Scatter / Bar / Histogram (S2-38): the selected series,
    // else the only series of the current plot (as the Transforms menu).
    static constexpr std::pair<PlotKind, ui::Icon> PLOT_AS[] = {
        {PlotKind::Line, ui::Icon::ChartLine},
        {PlotKind::Scatter, ui::Icon::ScatterChart},
        {PlotKind::Bar, ui::Icon::BarChart},
        {PlotKind::Histogram, ui::Icon::BarChart},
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
