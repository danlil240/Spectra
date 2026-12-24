// command_groups.hpp — Forward declarations for per-category command factories.

#pragma once

#include <spectra/fwd.hpp>

#include <functional>
#include <vector>

namespace spectra
{

struct CommandContext;
struct CommandDescriptor;
class FigureManager;
class DocumentSession;
namespace ui
{
class ToastQueue;
}

// (ImGui builds only.)  Closes figure @p id the way Ctrl+W does: asks Save / Don't Save / Cancel
// when it has unsaved changes, and closing the last figure leaves the start
// page instead of the window.  Used by figure.close and the pane tab close
// button, middle click and "Close" context menu item.  @p close_window
// (optional) is asked first for the last figure; true means it closes the
// whole window instead (a second window, see
// WindowManager::close_window_with_last_figure).
void request_close_figure(FigureManager&               fig_mgr,
                          DocumentSession&             document,
                          ui::ToastQueue&              toasts,
                          FigureId                     id,
                          const std::function<bool()>& close_window = {});
// The same for several tabs at once ("Close Others", "Close to the Right" of
// the tab @p stays): one question for all, and they close after the frame.
void request_close_figures(FigureManager&        fig_mgr,
                           DocumentSession&      document,
                           std::vector<FigureId> ids,
                           FigureId              stays);

// Closes figure @p id.  One that shows data can be brought back: the toast
// "<verb> <title>" offers it.
void close_figure_reopenable(FigureManager&  fig_mgr,
                             ui::ToastQueue& toasts,
                             FigureId        id,
                             const char*     verb = "Closed");

// Each function returns a list of descriptors for its category.
std::vector<CommandDescriptor> make_view_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_edit_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_file_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_figure_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_series_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_animation_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_panel_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_theme_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_tools_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_data_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_plot_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_app_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_style_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_axes_style_commands(CommandContext& ctx);
std::vector<CommandDescriptor> make_axes_commands(CommandContext& ctx);

}   // namespace spectra
