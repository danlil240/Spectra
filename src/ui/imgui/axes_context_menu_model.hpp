#pragma once

// axes_context_menu_model.hpp — ImGui-free description of the items shown in
// the right-click context menu of a plot axes.  The ImGui layer renders the
// list returned by build_axes_context_menu(); keeping the model separate lets
// unit tests check which actions are offered without a GPU or ImGui context.

#include <cstddef>
#include <string>
#include <vector>

namespace spectra
{

class CommandRegistry;

enum class AxesMenuItemKind
{
    Separator,
    Command,          // Run command_id from the CommandRegistry
    AxesProperties,   // Select this axes and show the inspector's Axes section
    LinkX,
    LinkY,
    LinkBoth,
    Link3D,
    LinkGroupsInfo,   // Read-only list of link groups this axes belongs to
    UnlinkThis,
    UnlinkAll,
    CopySeries,
    CutSeries,
    DeleteSeries,
    PasteSeries,
    Submenu,            // Opens `children`
    XScale,             // Set the x scale to `value` (0 = linear, 1 = log)
    YScale,             // Set the y scale to `value` (0 = linear, 1 = log)
    LegendVisible,      // Show / hide the figure legend
    LegendPosition,     // Move the legend to LegendPosition(`value`)
    SpectrumTimeUnit,   // Read x in SpectrumTimeUnit(`value`) for spectra
};

struct AxesMenuItem
{
    AxesMenuItemKind          kind = AxesMenuItemKind::Separator;
    std::string               label;
    std::string               shortcut;
    std::string               command_id;        // Only for AxesMenuItemKind::Command
    bool                      danger  = false;   // Destructive action (drawn in red)
    int                       value   = 0;       // Argument of a submenu choice
    bool                      checked = false;   // Current choice (drawn with a check mark)
    std::string               blocked{};         // Why it cannot run (greyed, as a tooltip)
    std::vector<AxesMenuItem> children{};        // Only for AxesMenuItemKind::Submenu
};

struct AxesContextMenuState
{
    bool   is_3d                = false;
    bool   has_multiple_axes    = false;   // More than one axes (2D or 3D) in the figure
    bool   is_linked            = false;   // This (2D) axes is in at least one link group
    size_t selected_series      = 0;       // Number of selected series
    size_t clipboard_series     = 0;       // Number of series in the series clipboard
    bool   has_series_clipboard = false;   // A SeriesClipboard is wired
    bool   has_inspector        = true;    // The app shows the inspector (its Axes section)
    bool   x_log                = false;   // 2D: the x axis has a log scale
    bool   y_log                = false;   // 2D: the y axis has a log scale
    bool   shows_dates          = false;   // 2D: the x or the y axis shows dates
    bool   legend_visible       = true;    // Figure legend shown
    int    legend_position      = -1;      // LegendPosition as int, -1 = unknown
    // One line or scatter series is selected and the app shows new figures:
    // offer its spectrum and spectrogram.
    bool spectrum_views = false;
    // The x unit spectra use, as SpectrumTimeUnit (0 = Auto), and the symbol
    // Auto stands for with this series' axis label ("ms").
    int         spectrum_time_unit = 0;
    std::string spectrum_auto_unit = "s";
    // The other form of the plot: planes of a 3D plot (FlatPlane, also on a 2D plot made of
    // one), and 3D for a 2D plot with a third coordinate or enough curves.  With why it
    // cannot be done now.
    bool        show_2d = false;
    std::string show_2d_blocked;
    int         flat_plane = -1;   // the plane a 2D plot shows, -1: none
    bool        show_3d    = false;
    std::string show_3d_blocked;
    // The figure is a spectrum / spectrogram tab: offer Spectrum Options...
    bool spectrum_figure = false;
    // The menu opened on a series (its own items are drawn above the list):
    // the subplot's items go into one submenu with this label ("Subplot 1"),
    // so the series menu fits the window.  Empty: the plain subplot menu.
    std::string subplot_submenu;
};

// Builds the ordered item list for the axes context menu.  Command items are
// only added when `registry` has the command; their label and shortcut come
// from the registry so the menu matches the command palette and keymap.
// Separators are never leading, trailing or doubled.
std::vector<AxesMenuItem> build_axes_context_menu(const AxesContextMenuState& state,
                                                  const CommandRegistry*      registry);

}   // namespace spectra
