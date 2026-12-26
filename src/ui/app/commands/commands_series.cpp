// commands_series.cpp — Series command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "ui/app/window_ui_context.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/subplot_ops.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/icons.hpp"
#endif

#include <memory>
#include <string>

namespace spectra
{

std::vector<CommandDescriptor> make_series_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto&  ui_ctx        = ctx.ui_ctx;
    auto*& active_figure = *ctx.active_figure;
    auto&  imgui_ui      = ui_ctx.imgui_ui;
    auto&  fig_mgr       = *ui_ctx.fig_mgr;

    auto& data_interaction = ui_ctx.data_interaction;

    // Tab and Shift+Tab: the next and the previous series of the figure, from the
    // selected one, else from the plot under the pointer or pressed last.
    const auto select_next = [&](bool back)
    {
        Figure* current_fig = fig_mgr.active_figure();
        if (!current_fig)
            current_fig = active_figure;
        if (!current_fig || !imgui_ui || !imgui_ui->is_initialized())
            return;
        const auto& sel   = imgui_ui->selection_context();
        AxesBase*   start = nullptr;
        if (sel.figure == current_fig && sel.type == ui::SelectionType::Axes)
            start =
                sel.axes_base.get() ? sel.axes_base.get() : static_cast<AxesBase*>(sel.axes.get());
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (!start)
            start = ui_ctx.input_handler.active_axes_base();
        if (!start)
            start = ui_ctx.input_handler.last_pressed_axes();
    #endif
        Series* next = series_ops::next_series(
            *current_fig,
            sel.type == ui::SelectionType::Series ? sel.series.get() : nullptr,
            start,
            back);
        if (next && imgui_ui->select_only_series(*current_fig, next))
            imgui_ui->set_inspector_section_series();
    };
    cmds.push_back(
        {"series.cycle_selection", "Cycle Series Selection", "Tab", "Series", 0, [select_next]() {
             select_next(false);
         }});
    cmds.push_back({"series.cycle_selection_back",
                    "Cycle Series Selection Backwards",
                    "Shift+Tab",
                    "Series",
                    0,
                    [select_next]() { select_next(true); }});

    // Copy / cut / delete work on the selection after checking every entry
    // against the open figures (series_ops::live_selection): a series or
    // axes removed since it was selected is skipped instead of being read.
    cmds.push_back(
        {"series.copy",
         "Copy Series",
         "Ctrl+C",
         "Series",
         static_cast<uint16_t>(ui::Icon::Copy),
         [&]()
         {
             if (!imgui_ui || !imgui_ui->is_initialized() || !imgui_ui->series_clipboard())
                 return;
             auto&      sel  = imgui_ui->selection_context();
             const auto live = series_ops::live_selection(imgui_ui->series_ops_host(), sel);
             if (live.empty())
             {
                 if (sel.type == ui::SelectionType::Series)
                     sel.clear();   // only stale entries were left
                 return;
             }
             std::vector<const Series*> list;
             for (const auto& ref : live)
                 list.push_back(ref.series);
             SPECTRA_LOG_INFO("clipboard",
                              "series.copy: copying " + std::to_string(list.size()) + " series");
             imgui_ui->series_clipboard()->copy_multi(list);
             ui_ctx.toasts.info_replacing(
                 "series.copy",
                 list.size() > 1 ? "Copied " + std::to_string(list.size()) + " series"
                 : list.front()->label().empty() ? std::string("Copied series")
                                                 : "Copied " + list.front()->label());
         }});

    cmds.push_back(
        {"series.cut",
         "Cut Series",
         "Ctrl+X",
         "Series",
         static_cast<uint16_t>(ui::Icon::Edit),
         [&]()
         {
             if (!imgui_ui || !imgui_ui->is_initialized() || !imgui_ui->series_clipboard())
                 return;
             auto& sel  = imgui_ui->selection_context();
             auto  live = series_ops::live_selection(imgui_ui->series_ops_host(), sel);
             sel.clear();
             // Only types the clipboard can hold are cut; the rest stay put.
             std::erase_if(live,
                           [](const series_ops::SeriesRef& r)
                           { return !series_ops::can_snapshot(*r.series); });
             if (live.empty())
                 return;
             std::vector<const Series*> list;
             for (const auto& ref : live)
                 list.push_back(ref.series);
             imgui_ui->series_clipboard()->cut_multi(list);
             series_ops::remove_series(
                 imgui_ui->series_ops_host(),
                 live,
                 list.size() > 1 ? "Cut " + std::to_string(list.size()) + " series" : "Cut series");
         }});

    cmds.push_back(
        {"series.paste",
         "Paste Series",
         "Ctrl+V",
         "Series",
         static_cast<uint16_t>(ui::Icon::Duplicate),
         [&]()
         {
             if (!imgui_ui || !imgui_ui->is_initialized())
                 return;
             if (!imgui_ui->series_clipboard() || !imgui_ui->series_clipboard()->has_data())
             {
                 SPECTRA_LOG_DEBUG("clipboard", "series.paste: no clipboard or no data");
                 return;
             }
             Figure* current_fig = fig_mgr.active_figure();
             if (!current_fig)
                 current_fig = active_figure;
             if (!current_fig)
             {
                 SPECTRA_LOG_DEBUG("clipboard", "series.paste: no active figure");
                 return;
             }
             const auto& host = imgui_ui->series_ops_host();
             AxesBase*   target =
                 series_ops::paste_target(*current_fig,
                                          imgui_ui->selection_context(),
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                                          {
                                              ui_ctx.input_handler.last_pressed_axes(),
                                                  ui_ctx.input_handler.active_axes_base()
                                          }
    #else
                                          {}
    #endif
                 );
             if (!target)
                 return;
             constexpr size_t kMaxSeriesPerAxes = 200;
             if (target->series().size() >= kMaxSeriesPerAxes)
             {
                 SPECTRA_LOG_WARN("clipboard",
                                  "series.paste: axes already has {} series (max {})",
                                  target->series().size(),
                                  kMaxSeriesPerAxes);
                 ui_ctx.toasts.warning("Series not pasted",
                                       "This plot already has "
                                           + std::to_string(target->series().size())
                                           + " series, the most a plot takes this way");
                 return;
             }
             const auto snaps = imgui_ui->series_clipboard()->peek_all();
             const auto made  = series_ops::add_series(
                 host,
                 series_ops::find_axes(host, target),
                 snaps,
                 snaps.size() > 1 ? "Paste " + std::to_string(snaps.size()) + " series"
                                   : "Paste series");
             SPECTRA_LOG_INFO("clipboard",
                              "series.paste: pasted " + std::to_string(made.size()) + " series");
             if (!made.empty())
                 ui_ctx.toasts.info_replacing(
                     "series.copy",
                     made.size() > 1 ? "Pasted " + std::to_string(made.size()) + " series"
                                     : "Pasted " + made.front()->label());
         }});

    cmds.push_back({"series.delete",
                    "Delete Series",
                    "Delete",
                    "Series",
                    static_cast<uint16_t>(ui::Icon::Trash),
                    [&]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        auto& sel = imgui_ui->selection_context();
                        if (sel.type != ui::SelectionType::Series)
                            return;
                        const auto& host = imgui_ui->series_ops_host();
                        const auto  live = series_ops::live_selection(host, sel);
                        sel.clear();
                        series_ops::remove_series(
                            host,
                            live,
                            live.size() > 1 ? "Delete " + std::to_string(live.size()) + " series"
                                            : "Delete series");
                    }});

    // Palette entries for the property edits people search for ("line
    // width", "marker", "title", "label"): they open the inspector on the
    // selected (else the first) series, or on the last clicked axes.
    cmds.push_back({"series.edit_style",
                    "Edit Series Style (Label, Color, Line Width, Marker)...",
                    "",
                    "Series",
                    static_cast<uint16_t>(ui::Icon::Palette),
                    [&]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Figure* fig =
                            fig_mgr.active_figure() ? fig_mgr.active_figure() : active_figure;
                        if (!fig)
                            return;
                        Series*     target = nullptr;
                        const auto& sel    = imgui_ui->selection_context();
                        const auto  live =
                            series_ops::live_selection(imgui_ui->series_ops_host(), sel);
                        if (!live.empty() && sel.figure == fig)
                            target = live.front().series;
                        for (const auto& ab : fig->all_axes())
                            if (!target && ab && !ab->series().empty())
                                target = ab->series().front().get();
                        for (const auto& ax : fig->axes())
                            if (!target && ax && !ax->series().empty())
                                target = ax->series().front().get();
                        if (!target)
                        {
                            ui_ctx.toasts.info("No series to edit", "Plot some data first");
                            return;
                        }
                        imgui_ui->show_series_in_inspector(*fig, target);
                    }});

    cmds.push_back({"series.limits",
                    "Limits and Alarms...",
                    "",
                    "Series",
                    0,
                    [&]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        const auto live = series_ops::live_selection(imgui_ui->series_ops_host(),
                                                                     imgui_ui->selection_context());
                        imgui_ui->open_limits(live.empty() ? nullptr : live.front().series);
                    }});

    cmds.push_back({"events.find",
                    "Find Events...",
                    "Ctrl+F",
                    "Tools",
                    static_cast<uint16_t>(ui::Icon::Search),
                    [&]()
                    {
                        if (imgui_ui)
                            imgui_ui->events_panel().open(ui::EventsPanel::Tab::Find);
                    }});
    cmds.push_back({"events.next",
                    "Next Event",
                    "F3",
                    "Tools",
                    0,
                    [&]()
                    {
                        if (imgui_ui)
                            imgui_ui->events_panel().step(1);
                    }});
    cmds.push_back({"events.previous",
                    "Previous Event",
                    "Shift+F3",
                    "Tools",
                    0,
                    [&]()
                    {
                        if (imgui_ui)
                            imgui_ui->events_panel().step(-1);
                    }});
    cmds.push_back({"events.marked",
                    "Marked Events",
                    "",
                    "Tools",
                    0,
                    [&]()
                    {
                        if (imgui_ui)
                            imgui_ui->events_panel().open(ui::EventsPanel::Tab::Marked);
                    }});
    cmds.push_back(
        {"events.keep_range",
         "Keep Range as Event...",
         "",
         "Tools",
         0,
         [&]()
         {
             if (!imgui_ui || !data_interaction || !active_figure)
                 return;
             if (const auto roi = data_interaction->region_range())
                 imgui_ui->events_panel().ask_to_keep(*roi->axes, roi->x_min, roi->x_max);
             else if (const auto range = data_interaction->cursor_range(*active_figure);
                      range && !range->axes.empty())
                 imgui_ui->events_panel().ask_to_keep(*range->axes.front(),
                                                      range->x.lo,
                                                      range->x.hi);
         }});
    cmds.push_back({"series.shift_in_time",
                    "Shift in Time...",
                    "",
                    "Series",
                    0,
                    [&]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        const auto live = series_ops::live_selection(imgui_ui->series_ops_host(),
                                                                     imgui_ui->selection_context());
                        imgui_ui->open_time_shift(live.empty() ? nullptr : live.front().series);
                    }});

    cmds.push_back({"axes.edit_properties",
                    "Edit Axes Properties (Title, Axis Labels, Limits)...",
                    "",
                    "Axes",
                    static_cast<uint16_t>(ui::Icon::Edit),
                    [&]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        Figure* fig =
                            fig_mgr.active_figure() ? fig_mgr.active_figure() : active_figure;
                        if (!fig || fig->axes().empty())
                            return;
                        // The last clicked axes of this figure, else its first.
                        int         idx     = -1;
                        const Axes* pressed = ui_ctx.input_handler.last_pressed_axes();
                        for (size_t i = 0; i < fig->axes().size(); ++i)
                            if (fig->axes()[i] && (idx < 0 || fig->axes()[i].get() == pressed))
                                idx = static_cast<int>(i);
                        if (idx < 0)
                            return;
                        Axes* ax  = fig->axes_mut()[static_cast<size_t>(idx)].get();
                        auto& sel = imgui_ui->selection_context();
                        sel.select_axes(fig, ax, idx);
                        sel.axes_base = ax;
                        imgui_ui->set_inspector_section_axes();
                        imgui_ui->open_inspector_panel();
                    }});

    cmds.push_back({"series.deselect",
                    "Deselect Series",
                    "",
                    "Series",
                    0,
                    [&]()
                    {
                        if (!imgui_ui || !imgui_ui->is_initialized())
                            return;
                        imgui_ui->deselect_series();
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
