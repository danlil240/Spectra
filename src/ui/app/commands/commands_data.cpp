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
#include "ui/data/clipboard_export.hpp"
#include "ui/data/html_table_export.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "ui/overlay/toast_queue.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/icons.hpp"
#endif

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#endif

#include <string>
#include <vector>

namespace spectra
{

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
                        std::vector<const Series*> to_export;
                        if (imgui_ui)
                        {
                            const auto& sel = imgui_ui->selection_context();
                            if (!sel.selected_series.empty())
                            {
                                for (const auto& e : sel.selected_series)
                                {
                                    if (e.series && e.series->visible())
                                        to_export.push_back(e.series);
                                }
                            }
                        }
                        if (to_export.empty())
                        {
                            for (auto& ax : active_figure->axes_mut())
                            {
                                if (!ax)
                                    continue;
                                for (const auto& sp : ax->series())
                                {
                                    if (sp && sp->visible())
                                        to_export.push_back(sp.get());
                                }
                            }
                        }
                        std::string tsv = series_to_tsv(to_export);
                        if (!tsv.empty())
                        {
    #ifdef SPECTRA_USE_GLFW
                            constexpr size_t kMaxClipboardBytes = 4 * 1024 * 1024;
                            if (tsv.size() <= kMaxClipboardBytes)
                            {
                                glfwSetClipboardString(nullptr, tsv.c_str());
                            }
                            else
                            {
                                SPECTRA_LOG_WARN("clipboard",
                                                 "TSV too large for clipboard ({} bytes, max {})",
                                                 tsv.size(),
                                                 kMaxClipboardBytes);
                            }
    #endif
                        }
                    }});

    // Spectrum / spectrogram of the selected series, in a new figure.  Not where the canvas is
    // hidden (spectra-ros, spectra-px4): a new figure would not be seen there.
    auto& ui_ctx        = ctx.ui_ctx;
    auto  open_spectrum = [&ui_ctx](SpectrumView view)
    {
        auto* imgui = ui_ctx.imgui_ui.get();
        if (!imgui || !imgui->is_canvas_visible() || !ui_ctx.fig_mgr)
            return;
        const auto&   sel    = imgui->selection_context();
        const Series* series = !sel.selected_series.empty() ? sel.selected_series.front().series
                               : sel.type == ui::SelectionType::Series ? sel.series
                                                                       : nullptr;
        const char*   what   = view == SpectrumView::Spectrum ? "spectrum" : "spectrogram";
        if (!series)
        {
            ui_ctx.toasts.error(std::string("No ") + what, "Select a line or scatter series first");
            return;
        }
        std::string error;
        if (open_spectrum_figure(*ui_ctx.fig_mgr, *series, view, error) == INVALID_FIGURE_ID)
            ui_ctx.toasts.error(std::string("No ") + what, error);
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

    cmds.push_back(
        {"data.export_html_table",
         "Export Accessible HTML Table",
         "",
         "Data",
         static_cast<uint16_t>(ui::Icon::Export),
         [&]()
         {
             if (!active_figure)
                 return;
             const std::string path = "spectra_data.html";
             if (figure_to_html_table_file(*active_figure, path))
             {
                 SPECTRA_LOG_INFO("accessibility", "HTML table exported to '{}'", path);
                 toasts.success("Exported HTML table", path);
             }
             else
             {
                 SPECTRA_LOG_WARN("accessibility", "Failed to write HTML table to '{}'", path);
                 toasts.error("Could not export HTML table", path);
             }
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
                        const std::string summary = accessible_figure_summary(*active_figure);
                        if (summary.empty())
                            return;
    #ifdef SPECTRA_USE_GLFW
                        glfwSetClipboardString(nullptr, summary.c_str());
                        toasts.success("Copied accessible summary",
                                       "Figure description copied to clipboard");
    #else
                        SPECTRA_LOG_INFO("accessibility", "{}", summary);
                        toasts.info("Accessible summary", "Written to application log");
    #endif
                    }});

    cmds.push_back(
        {"accessibility.sonify_series",
         "Sonify Active Series (Export WAV)",
         "",
         "Accessibility",
         0,
         [&]()
         {
             if (!active_figure)
                 return;
             Axes* target_ax = nullptr;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
             target_ax = ctx.ui_ctx.input_handler.active_axes();
             if (!target_ax)
                 target_ax = ctx.ui_ctx.input_handler.last_pressed_axes();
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
             const std::string path = "spectra_sonify.wav";
             if (sonify_axes_to_wav(*target_ax, path))
             {
                 SPECTRA_LOG_INFO("accessibility", "Sonification WAV exported to '{}'", path);
                 toasts.success("Exported sonification WAV", path);
             }
             else
             {
                 SPECTRA_LOG_WARN("accessibility",
                                  "Failed to sonify axes or write WAV to '{}'",
                                  path);
                 toasts.error("Could not export sonification WAV", path);
             }
         }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
