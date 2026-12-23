#pragma once

// Rows of buttons that wrap in a narrow (docked) panel.

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>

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

}   // namespace spectra::px4

#endif
