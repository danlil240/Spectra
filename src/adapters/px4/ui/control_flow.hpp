#pragma once

// Rows of buttons that wrap in a narrow (docked) panel.

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>
    #include <imgui_internal.h>

namespace spectra::px4
{

// Keeps the next button or checkbox on this line when it fits.
inline void next_control(const char* label, bool checkbox = false)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    float             width = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f;
    if (checkbox)
        width += ImGui::GetFrameHeight();
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
        ImGui::SameLine();
}

// Opens the popup `id` below the button just drawn, not at the mouse, which is on the button.
inline void open_menu_below(const char* id)
{
    const ImVec2 at(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
    ImGui::OpenPopup(id);
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (!g.OpenPopupStack.empty())
        g.OpenPopupStack.back().OpenPopupPos = at;
}

}   // namespace spectra::px4

#endif
