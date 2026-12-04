#pragma once

// First placement of a floating tool window.

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

namespace spectra::adapters::ros2
{

// Call right after ImGui::Begin().  The default dock layout registers every tool
// window, which leaves one that was never opened at the corner of the screen, on
// top of the menu bar, with a size of its own.  Such a window gets a position and
// `size`; one that the user placed, or that is docked, is left alone.
inline void place_new_floating_window(ImVec2 size)
{
    if (!ImGui::IsWindowAppearing() || ImGui::IsWindowDocked())
        return;
    const ImVec2 origin = ImGui::GetMainViewport()->Pos;
    const ImVec2 pos    = ImGui::GetWindowPos();
    if (pos.x > origin.x + 1.0f || pos.y > origin.y + 1.0f)
        return;
    ImGui::SetWindowPos(ImVec2(origin.x + 80.0f, origin.y + 80.0f));
    ImGui::SetWindowSize(size);
}

}   // namespace spectra::adapters::ros2

#endif
