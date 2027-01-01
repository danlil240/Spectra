// floating_panel.hpp — where floating panels first appear.

#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <imgui.h>
    #include <span>
    #include <spectra/series.hpp>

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

// First place of a tool window of @p size over @p area: the upper right corner, or as far
// left of it as leaves @p taken (the legends, the Cursors window) in view, except for an edge
// of one below.  The left of a plot is where a recording begins.  The corner again when there
// is no room.
inline ImVec2 tool_window_pos(const Rect& area, ImVec2 size, std::span<const Rect> taken)
{
    constexpr float GAP    = 12.0f;
    const float     corner = std::max(area.x, area.x + area.w - size.x);
    float           x      = corner;
    for (bool free = false; !free;)
    {
        free = true;
        for (const Rect& r : taken)
            if (r.x < x + size.x && x < r.x + r.w && r.y + GAP < area.y + size.y
                && area.y < r.y + r.h)
            {
                x    = r.x - GAP - size.x;
                free = false;
            }
    }
    return {x >= area.x ? x : corner, area.y};
}

}   // namespace spectra::ui::shell

#endif   // SPECTRA_USE_IMGUI
