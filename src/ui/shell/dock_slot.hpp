#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/panel.hpp"

namespace spectra::ui::shell
{
// ImGuiDir a panel with this default slot docks towards in the main window's
// dock space, or -1 when it does not dock (Floating; Center stays the canvas).
int dock_dir_for(DockSlot slot);

// Share of the dock space the slot's node takes when it is first split off
// (0 for slots that do not dock).
float dock_ratio_for(DockSlot slot);
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
