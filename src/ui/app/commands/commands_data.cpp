// commands_data.cpp — Data export and accessibility command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "ui/app/window_ui_context.hpp"
#include "ui/accessibility/accessible_summary.hpp"
#include "ui/accessibility/sonification.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/data/clipboard_export.hpp"
#include "ui/data/html_table_export.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "ui/overlay/toast_queue.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/app/csv_follow_host.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "io/write_file.hpp"
    #include "ui/overlay/csv_export_dialog.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/marker_actions.hpp"
    #include "ui/overlay/marker_table.hpp"
    #include "ui/theme/icons.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI
namespace
{
// The local clock time, "12:01:03": when a spectrum snapshot was taken.
std::string clock_now()
{
    const std::time_t t = std::time(nullptr);
    std::tm           tm{};
    #ifdef _WIN32
    localtime_s(&tm, &t);
    #else
    localtime_r(&t, &tm);
    #endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

bool follows_all(const WindowUIContext& ui, const std::vector<std::string>& files)
{
    return !files.empty()
           && std::ranges::all_of(files,
                                  [&](const std::string& path)
                                  { return ui.csv_follow->follows(path); });
}

}   // namespace
#endif

std::vector<CommandDescriptor> make_data_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto*& active_figure = *ctx.active_figure;
    auto&  imgui_ui      = ctx.ui_ctx.imgui_ui;
    auto&  toasts        = ctx.ui_ctx.toasts;

    cmds.push_back({"data.copy_to_clipboard",
                    "Copy Data to Clipboard (TSV)",
                    "Ctrl+Shift+D",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::Copy),
                    [&]()
                    {
                        if (!active_figure)
                            return;
                        // The selection when there is one, else every series;
                        // only what is on screen when zoomed in.  Reports what
                        // was copied (or why not) in a toast.
                        CsvExportOptions options;
                        options.visible_range_only = figure_is_x_zoomed(*active_figure);
                        if (imgui_ui)
                        {
                            for (const auto& e : imgui_ui->selection_context().selected_series)
                            {
                                const Series* s = e.series;
                                if (s && s->visible())
                                    options.only_series.push_back(s);
                            }
                        }
                        CsvExportDialog::copy_table(*active_figure,
                                                    options,
                                                    imgui_ui ? imgui_ui->toast_queue() : nullptr,
                                                    [](const char* text)
                                                    { ImGui::SetClipboardText(text); });
                    }});

    // The CSV files of the figure's curves, as "Follow" in the Data panel.
    cmds.push_back({"data.follow_files",
                    "Follow CSV Files",
                    "",
                    "Data",
                    0,
                    [&ui = ctx.ui_ctx, &active_figure]()
                    {
                        if (!active_figure || !ui.csv_follow)
                            return;
                        const auto files = ui.csv_follow->files_of(*active_figure);
                        const bool all   = follows_all(ui, files);
                        for (const std::string& path : files)
                            ui.csv_follow->choose(path, !all);
                        if (files.empty())
                            return;
                        const std::string name =
                            files.size() == 1 ? std::filesystem::path(files[0]).filename().string()
                                              : std::to_string(files.size()) + " files";
                        if (all)
                            ui.toasts.info("Following " + name + " ended");
                        else
                            ui.toasts.success("Following " + name,
                                              "New rows show as they are written");
                    },
                    [&ui = ctx.ui_ctx, &active_figure]()
                    {
                        return active_figure && ui.csv_follow
                               && follows_all(ui, ui.csv_follow->files_of(*active_figure));
                    }});

    // A table of n, min, max, mean, median, std, RMS and percentiles per
    // series (S5-27).  "Statistics" so the palette finds it for "stats".
    cmds.push_back({"data.statistics",
                    "Statistics...",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::ChartLine),
                    [&]()
                    {
                        if (imgui_ui)
                            imgui_ui->open_statistics();
                    }});

    cmds.push_back({"data.fit",
                    "Fit Curve...",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::Function),
                    [&]()
                    {
                        if (!imgui_ui)
                            return;
                        const auto live = series_ops::live_selection(imgui_ui->series_ops_host(),
                                                                     imgui_ui->selection_context());
                        imgui_ui->open_fit(live.empty() ? nullptr : live.front().series);
                    }});

    // Spectrum / spectrogram of the selected series, in a new figure.
    auto& ui_ctx = ctx.ui_ctx;
    // The samples of every spectrum tab, so Spectrum Options can redraw it.
    // Figure ids are never reused; entries of closed figures are dropped.
    auto sources     = std::make_shared<std::map<FigureId, SpectrumSource>>();
    auto hook_redraw = [&ui_ctx, sources](ImGuiIntegration& imgui)
    {
        imgui.set_spectrum_redraw_handler(
            [&ui_ctx, sources](const SpectrumSettings& settings)
            {
                if (!ui_ctx.fig_mgr)
                    return false;
                const FigureId id  = ui_ctx.fig_mgr->active_index();
                Figure*        fig = ui_ctx.fig_mgr->get_figure(id);
                if (!fig)
                    return false;
                const auto it = sources->find(id);
                if (it == sources->end())
                {
                    // A spectrum from a file or the workspace: its source link
                    // only exists in the session that made it.
                    if (fig->spectrum())
                        ui_ctx.toasts.error(
                            "Spectrum not redrawn",
                            "The source of this spectrum is not open in this session");
                    return false;
                }
                std::string error;
                if (!redraw_spectrum(&ui_ctx.undo_mgr,
                                     *fig,
                                     it->second,
                                     settings,
                                     "Spectrum options",
                                     error))
                {
                    ui_ctx.toasts.error("Spectrum not redrawn", error);
                    return false;
                }
                it->second.drawn = spectrum_revisions(*fig);
                return true;
            },
            [&ui_ctx]()
            {
                if (!ui_ctx.fig_mgr)
                    return false;
                const Figure* fig = ui_ctx.fig_mgr->get_figure(ui_ctx.fig_mgr->active_index());
                return fig && fig->spectrum().has_value();
            },
            [&ui_ctx]() -> std::optional<SpectrumSettings>
            {
                if (!ui_ctx.fig_mgr)
                    return std::nullopt;
                const Figure* fig = ui_ctx.fig_mgr->get_figure(ui_ctx.fig_mgr->active_index());
                if (!fig || !fig->spectrum())
                    return std::nullopt;
                return spectrum_settings_of(*fig->spectrum());
            });
    };
    auto open_spectrum = [&ui_ctx, sources, hook_redraw](SpectrumView view)
    {
        auto* imgui = ui_ctx.imgui_ui.get();
        if (!imgui || !ui_ctx.fig_mgr)
            return;
        hook_redraw(*imgui);
        // The target of the transforms: of several selected series the first.
        const SeriesTransformTargets targets = imgui->transform_targets();
        const char* what = view == SpectrumView::Spectrum ? "spectrum" : "spectrogram";
        if (targets.targets.empty() || targets.needs_selection())
        {
            // A hint, not a failure: an info toast that goes away by itself.
            ui_ctx.toasts.info(std::string("No ") + what, "Select a line or scatter series first");
            return;
        }
        // x in the unit picked in the axes menu, else the one its axis label names.
        const Series*          series   = targets.targets.front().series;
        const Axes*            src_axes = targets.targets.front().axes;
        const SpectrumTimeUnit unit     = x_time_unit(src_axes, imgui->spectrum_time_unit());
        std::string            error;
        SpectrumSource         source;
        if (!spectrum_source(*series, view, unit, source, error, spectrum_range(src_axes, *series)))
        {
            ui_ctx.toasts.error(std::string("No ") + what, error);
            return;
        }
        const std::string name = source.name;
        // A live plot keeps growing: the spectrum is a snapshot and says so
        // (Refresh Spectrum reads the series again).  S5-32.
        source.live       = src_axes && src_axes->has_presented_buffer();
        source.taken      = clock_now();
        const FigureId id = show_spectrum(*ui_ctx.fig_mgr,
                                          *sources,
                                          std::move(source),
                                          imgui->spectrum_settings(),
                                          &ui_ctx.undo_mgr,
                                          error);
        if (id == INVALID_FIGURE_ID)
        {
            ui_ctx.toasts.error(std::string("No ") + what, error);
            return;
        }
        if (targets.targets.size() > 1)
            ui_ctx.toasts.info(
                (view == SpectrumView::Spectrum ? "Spectrum of " : "Spectrogram of ") + name,
                "It takes one curve at a time, and " + std::to_string(targets.targets.size())
                    + " are selected");
    };

    cmds.push_back({"data.show_spectrum",
                    "Show Spectrum",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::LineChart),
                    [open_spectrum]() { open_spectrum(SpectrumView::Spectrum); }});

    cmds.push_back({"data.show_spectrogram",
                    "Show Spectrogram",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::Heatmap),
                    [open_spectrum]() { open_spectrum(SpectrumView::Spectrogram); }});

    // Reads the source series of the active spectrum tab again: a live
    // series has new samples since the snapshot (S5-32).
    cmds.push_back(
        {"data.refresh_spectrum",
         "Refresh Spectrum",
         "",
         "Data",
         static_cast<uint16_t>(ui::Icon::LineChart),
         [&ui_ctx, sources]()
         {
             auto* imgui = ui_ctx.imgui_ui.get();
             if (!imgui || !ui_ctx.fig_mgr)
                 return;
             const FigureId id  = ui_ctx.fig_mgr->active_index();
             Figure*        fig = ui_ctx.fig_mgr->get_figure(id);
             if (!fig || !fig->spectrum())
             {
                 ui_ctx.toasts.error("Spectrum not refreshed", "The active tab is not a spectrum");
                 return;
             }
             const auto it = sources->find(id);
             if (it == sources->end())
             {
                 ui_ctx.toasts.error("Spectrum not refreshed",
                                     "The source of this spectrum is not open in this session");
                 return;
             }
             // The source series only while it is still plotted somewhere.
             bool plotted = false;
             for (FigureId fid : ui_ctx.fig_mgr->figure_ids())
             {
                 const Figure* f = ui_ctx.fig_mgr->get_figure(fid);
                 if (!f)
                     continue;
                 f->for_each_axes(
                     [&](const AxesBase* ax)
                     {
                         for (const auto& s : ax->series())
                             plotted =
                                 plotted
                                 || (s.get() && s.get()->instance_id() == it->second.series_id);
                     });
             }
             std::string    error;
             SpectrumSource fresh = it->second;
             if (!plotted)
                 error = "its source series is no longer plotted";
             bool built = false;
             if (plotted && refresh_spectrum_source(fresh, clock_now(), error))
             {
                 // The figure's own settings; the app's last ones only when
                 // its record has none.
                 const SpectrumSettings settings = fig->spectrum()
                                                       ? spectrum_settings_of(*fig->spectrum())
                                                       : imgui->spectrum_settings();
                 built                           = redraw_spectrum(&ui_ctx.undo_mgr,
                                         *fig,
                                         fresh,
                                         settings,
                                         "Refresh spectrum",
                                         error);
             }
             if (!plotted || !built)
             {
                 ui_ctx.toasts.error("Spectrum not refreshed", error);
                 return;
             }
             fresh.drawn = spectrum_revisions(*fig);
             it->second  = std::move(fresh);
         }});

    cmds.push_back({"data.spectrum_options",
                    "Spectrum Options...",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::LineChart),
                    [&ui_ctx, hook_redraw]()
                    {
                        auto* imgui = ui_ctx.imgui_ui.get();
                        if (!imgui)
                            return;
                        hook_redraw(*imgui);
                        imgui->open_spectrum_options();
                    }});

    // Both write a file the user names in a save dialog (default: the figure's
    // export name, in the export folder) and report the full path.
    auto export_stem = [&ui_ctx](const char* fallback)
    {
        std::string stem = ui_ctx.export_dialog.default_stem();
        return stem.empty() ? std::string(fallback) : stem;
    };

    cmds.push_back(
        {"data.export_html_table",
         "Export Accessible HTML Table...",
         "",
         "Data",
         static_cast<uint16_t>(ui::Icon::Export),
         [&, export_stem]()
         {
             if (!active_figure)
                 return;
             ask_save_path_async(
                 "Export Accessible HTML Table",
                 export_stem("spectra_data") + ".html",
                 {"*.html"},
                 "HTML Table",
                 ui_ctx.export_start_dir(),
                 [&](const std::string& chosen)
                 {
                     if (!active_figure)
                         return;
                     std::string path = chosen;
                     if (std::filesystem::path(path).extension().empty())
                         path += ".html";
                     const std::string name = std::filesystem::path(path).filename().string();
                     std::vector<std::string> left_out;
                     if (figure_to_html_table_file(*active_figure, path, &left_out))
                     {
                         SPECTRA_LOG_INFO("accessibility", "HTML table exported to '{}'", path);
                         ui_ctx.remember_export_dir(path);
                         toasts.success(
                             "Exported " + name,
                             ui::ToastQueue::folder_detail(path)
                                 + ui::ToastQueue::names_detail(". No table for: ", left_out));
                     }
                     else
                     {
                         SPECTRA_LOG_WARN("accessibility",
                                          "Failed to write HTML table to '{}'",
                                          path);
                         toasts.error("Could not export HTML table", "Cannot write " + path);
                     }
                 });
         }});

    const auto data_tips = [&](char sep) -> std::string
    {
        const DataInteraction* di = ui_ctx.data_interaction.get();
        if (!di || !active_figure)
            return {};
        return marker_table(di->markers(),
                            figure_marker_indices(di->markers(), *active_figure),
                            sep);
    };
    cmds.push_back({"data.copy_data_tips",
                    "Copy Data Tips",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::Copy),
                    [&, data_tips]()
                    {
                        const std::string table = data_tips('\t');
                        if (table.empty() || !ImGui::GetCurrentContext())
                            return;
                        ImGui::SetClipboardText(table.c_str());
                        toasts.success("Copied the data tips");
                    }});
    cmds.push_back({"data.export_data_tips",
                    "Export Data Tips...",
                    "",
                    "Data",
                    static_cast<uint16_t>(ui::Icon::Export),
                    [&, export_stem, data_tips]()
                    {
                        ask_save_path_async(
                            "Export Data Tips",
                            export_stem("spectra") + "_tips.csv",
                            {"*.csv"},
                            "CSV File",
                            ui_ctx.export_start_dir(),
                            // As they are now, whatever tab is open when it is answered.
                            [&, table = data_tips(',')](const std::string& chosen)
                            {
                                std::string path = chosen;
                                if (std::filesystem::path(path).extension().empty())
                                    path += ".csv";
                                if (!io::write_file(path, table))
                                {
                                    toasts.error("Could not export the data tips",
                                                 io::write_error(path, table.size()));
                                    return;
                                }
                                ui_ctx.remember_export_dir(path);
                                toasts.success(
                                    "Exported " + std::filesystem::path(path).filename().string(),
                                    ui::ToastQueue::folder_detail(path));
                            });
                    }});

    cmds.push_back({"accessibility.copy_summary",
                    "Copy Accessible Figure Summary",
                    "",
                    "Accessibility",
                    static_cast<uint16_t>(ui::Icon::Copy),
                    [&]()
                    {
                        if (!active_figure)
                            return;
                        SummaryOptions all;
                        all.max_axes_in_summary   = std::numeric_limits<int>::max();
                        all.max_series_in_summary = std::numeric_limits<int>::max();
                        const std::string summary = accessible_figure_summary(*active_figure, all);
                        if (summary.empty())
                            return;
                        // ImGui's clipboard works with every window backend.
                        if (ImGui::GetCurrentContext())
                        {
                            ImGui::SetClipboardText(summary.c_str());
                            toasts.success("Copied accessible summary",
                                           "Figure description copied to clipboard");
                        }
                        else
                        {
                            SPECTRA_LOG_INFO("accessibility", "{}", summary);
                            toasts.info("Accessible summary", "Written to application log");
                        }
                    }});

    cmds.push_back(
        {"accessibility.sonify_series",
         "Sonify Active Series (Export WAV)...",
         "",
         "Accessibility",
         0,
         [&, export_stem]()
         {
             if (!active_figure)
                 return;
             // The selected line or scatter series, else the first one of the
             // current plot, else of the figure.
             const Series* series = nullptr;
             if (const auto* imgui = ui_ctx.imgui_ui.get())
             {
                 const SeriesTransformTargets targets = imgui->transform_targets();
                 if (targets.from_selection)
                     series = targets.targets.front().series;
             }
             const auto first_of = [&](const Axes* ax)
             {
                 if (ax && !series)
                     series = sonified_series(*ax);
                 if (ax && !series && ax->twin())
                     series = sonified_series(*ax->twin());
             };
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
             // Through ui_ctx, not ctx: ctx lives only while commands are
             // registered, so reading it here would read freed stack memory.
             const Axes* current = ui_ctx.input_handler.active_axes();
             if (!current)
                 current = ui_ctx.input_handler.last_pressed_axes();
             // Both pointers can be stale or belong to another figure.
             for (const auto& ax : active_figure->axes())
                 if (ax.get() == current)
                     first_of(ax.get());
    #endif
             for (const auto& ax : active_figure->axes())
                 first_of(ax.get());
             if (!series)
             {
                 toasts.warning("Nothing to sonify",
                                "No visible line or scatter series with values on this figure");
                 return;
             }
             const std::string label =
                 series->label().empty() ? std::string("the unnamed series") : series->label();
             ask_save_path_async(
                 "Export Sonification of " + label,
                 export_stem("spectra_sonify") + ".wav",
                 {"*.wav"},
                 "WAV Audio",
                 ui_ctx.export_start_dir(),
                 // The series is looked up again once the path is chosen: the
                 // figure can change (or close) while the dialog is open.
                 [&, label, fig = active_figure, id = series->instance_id()](
                     const std::string& chosen)
                 {
                     if (!active_figure || active_figure != fig)
                         return;
                     const Axes*   owner = nullptr;
                     const Series* found = nullptr;
                     fig->for_each_axes(
                         [&](const AxesBase* ax)
                         {
                             for (const auto& s : ax->series())
                             {
                                 if (s && s->instance_id() == id)
                                 {
                                     owner = dynamic_cast<const Axes*>(ax);
                                     found = s.get();
                                 }
                             }
                         });
                     if (!owner)
                         return;
                     std::string path = chosen;
                     if (std::filesystem::path(path).extension().empty())
                         path += ".wav";
                     const std::string name = std::filesystem::path(path).filename().string();
                     const auto        pcm  = sonify_axes(*owner, {}, found);
                     if (pcm.empty())
                     {
                         toasts.warning("Nothing to sonify", label + " has no values");
                     }
                     else if (write_wav(path, pcm, SonificationParams{}.sample_rate))
                     {
                         SPECTRA_LOG_INFO("accessibility",
                                          "Sonification of '{}' exported to '{}'",
                                          label,
                                          path);
                         ui_ctx.remember_export_dir(path);
                         toasts.success(
                             "Exported " + name,
                             "Sound of " + label + "\n" + ui::ToastQueue::folder_detail(path));
                     }
                     else
                     {
                         SPECTRA_LOG_WARN("accessibility",
                                          "Failed to write sonification WAV to '{}'",
                                          path);
                         toasts.error("Could not export sonification WAV", "Cannot write " + path);
                     }
                 });
         }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
