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

    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/overlay/csv_export_dialog.hpp"
    #include "ui/theme/icons.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <format>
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
        const auto&   sel    = imgui->selection_context();
        const Series* series = !sel.selected_series.empty() ? sel.selected_series.front().series
                               : sel.type == ui::SelectionType::Series ? sel.series
                                                                       : nullptr;
        const char*   what   = view == SpectrumView::Spectrum ? "spectrum" : "spectrogram";
        if (!series)
        {
            // A hint, not a failure: an info toast that goes away by itself.
            ui_ctx.toasts.info(std::string("No ") + what, "Select a line or scatter series first");
            return;
        }
        // x in the unit picked in the axes menu, else the one its axis label names.
        SpectrumTimeUnit unit = imgui->spectrum_time_unit();
        if (unit == SpectrumTimeUnit::Auto)
        {
            const Axes* axes =
                !sel.selected_series.empty() ? sel.selected_series.front().axes : sel.axes;
            unit = guess_spectrum_time_unit(axes ? axes->xlabel() : std::string());
        }
        std::string    error;
        SpectrumSource source;
        if (!spectrum_source(*series, view, unit, source, error))
        {
            ui_ctx.toasts.error(std::string("No ") + what, error);
            return;
        }
        // A live plot keeps growing: the spectrum is a snapshot and says so
        // (Refresh Spectrum reads the series again).  S5-32.
        const Axes* src_axes =
            !sel.selected_series.empty() ? sel.selected_series.front().axes : sel.axes;
        source.live       = src_axes && src_axes->has_presented_buffer();
        source.taken      = clock_now();
        const FigureId id = open_spectrum_figure(*ui_ctx.fig_mgr,
                                                 std::move(source),
                                                 error,
                                                 imgui->spectrum_settings(),
                                                 &source);
        if (id == INVALID_FIGURE_ID)
        {
            ui_ctx.toasts.error(std::string("No ") + what, error);
            return;
        }
        std::erase_if(*sources,
                      [&](const auto& entry) { return !ui_ctx.fig_mgr->get_figure(entry.first); });
        (*sources)[id] = std::move(source);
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
                 for (const auto& ax : f->axes())
                 {
                     if (!ax)
                         continue;
                     for (const auto& s : ax->series())
                         plotted =
                             plotted || (s.get() && s.get()->instance_id() == it->second.series_id);
                 }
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
             it->second = std::move(fresh);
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
                         std::string detail = ui::ToastQueue::folder_detail(path);
                         if (!left_out.empty())
                         {
                             detail += ". No table for: " + left_out[0];
                             for (size_t i = 1; i < std::min<size_t>(left_out.size(), 3); ++i)
                                 detail += ", " + left_out[i];
                             if (left_out.size() > 3)
                                 detail += std::format(" and {} more", left_out.size() - 3);
                         }
                         toasts.success("Exported " + name, detail);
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
             Axes* target_ax = nullptr;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
             // Through ui_ctx, not ctx: ctx lives only while commands are
             // registered, so reading it here would read freed stack memory.
             target_ax = ui_ctx.input_handler.active_axes();
             if (!target_ax)
                 target_ax = ui_ctx.input_handler.last_pressed_axes();
             // Both pointers can be stale or belong to another figure.
             bool on_active_figure = false;
             for (auto& ax_ptr : active_figure->axes_mut())
                 on_active_figure = on_active_figure || ax_ptr.get() == target_ax;
             if (!on_active_figure)
                 target_ax = nullptr;
    #endif
             if (!target_ax || target_ax->series().empty())
             {
                 for (auto& ax_ptr : active_figure->axes_mut())
                 {
                     if (ax_ptr && !ax_ptr->series().empty())
                     {
                         target_ax = ax_ptr.get();
                         break;
                     }
                 }
             }
             if (!target_ax)
             {
                 toasts.warning("Nothing to sonify", "No visible 2D series on the active figure");
                 return;
             }
             // The axes is looked up again once the path is chosen: the
             // figure can change (or close) while the dialog is open.
             Figure*      fig     = active_figure;
             const size_t ax_slot = [&]()
             {
                 const auto& axes = fig->axes_mut();
                 for (size_t i = 0; i < axes.size(); ++i)
                     if (axes[i].get() == target_ax)
                         return i;
                 return size_t{0};
             }();
             ask_save_path_async(
                 "Export Sonification",
                 export_stem("spectra_sonify") + ".wav",
                 {"*.wav"},
                 "WAV Audio",
                 ui_ctx.export_start_dir(),
                 [&, fig, ax_slot](const std::string& chosen)
                 {
                     if (!active_figure || active_figure != fig || ax_slot >= fig->axes_mut().size()
                         || !fig->axes_mut()[ax_slot])
                         return;
                     std::string path = chosen;
                     if (std::filesystem::path(path).extension().empty())
                         path += ".wav";
                     const std::string name = std::filesystem::path(path).filename().string();
                     if (sonify_axes_to_wav(*fig->axes_mut()[ax_slot], path))
                     {
                         SPECTRA_LOG_INFO("accessibility",
                                          "Sonification WAV exported to '{}'",
                                          path);
                         ui_ctx.remember_export_dir(path);
                         toasts.success("Exported " + name, ui::ToastQueue::folder_detail(path));
                     }
                     else
                     {
                         SPECTRA_LOG_WARN("accessibility",
                                          "Failed to sonify axes or write WAV to '{}'",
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
