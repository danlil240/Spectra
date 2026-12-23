// floating_panel.hpp — where floating panels first appear.

#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <imgui.h>

    #include "ui/layout/layout_manager.hpp"

namespace spectra::ui::shell
{

// First position of a floating panel: over the plot, clear of the menu bar,
// the figure tabs and the navigation rail.  Panels with another @p slot are
// shifted, so that the title bar of each stays visible.
inline ImVec2 floating_panel_pos(int slot)
{
    const ImVec2 origin = ImGui::GetMainViewport()->WorkPos;
    const float  scale  = ImGui::GetStyle().FontScaleMain;   // the UI scale
    const float  shift  = 16.0f + 40.0f * static_cast<float>(slot);
    const float  x      = LayoutManager::NAV_RAIL_COLLAPSED_WIDTH + shift;
    const float  y      = LayoutManager::COMMAND_BAR_HEIGHT + LayoutManager::TAB_BAR_HEIGHT + shift;
    return {origin.x + x * scale, origin.y + y * scale};
}

// Where a window of @p size at @p pos goes so that all of it shows on a screen
// of @p display; its upper left corner when it does not fit.
inline ImVec2 keep_on_screen(ImVec2 pos, ImVec2 size, ImVec2 display)
{
    const auto inside = [](float at, float extent, float room)
    { return std::max(0.0f, std::min(at, room - extent)); };
    return {inside(pos.x, size.x, display.x), inside(pos.y, size.y, display.y)};
}

}   // namespace spectra::ui::shell

#endif   // SPECTRA_USE_IMGUI
