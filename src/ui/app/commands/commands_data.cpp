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

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/overlay/csv_export_dialog.hpp"
    #include "ui/theme/icons.hpp"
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
                        // The selection when there is one, else every series;
                        // only what is on screen when zoomed in.  Reports what
                        // was copied (or why not) in a toast.
                        CsvExportOptions options;
                        options.visible_range_only = figure_is_x_zoomed(*active_figure);
                        if (imgui_ui)
                        {
                            for (const auto& e : imgui_ui->selection_context().selected_series)
                            {
                                if (e.series && e.series->visible())
                                    options.only_series.push_back(e.series);
                            }
                        }
                        CsvExportDialog::copy_table(*active_figure,
                                                    options,
                                                    imgui_ui ? imgui_ui->toast_queue() : nullptr,
                                                    [](const char* text)
                                                    { ImGui::SetClipboardText(text); });
                    }});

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
