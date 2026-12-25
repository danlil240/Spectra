#pragma once

// Rows of controls that wrap in a narrow (docked) panel.

#ifdef SPECTRA_USE_IMGUI
    #include <algorithm>
    #include <imgui.h>

namespace spectra::adapters::ros2
{

// Call between two controls: puts the next one, `width` wide, on the line of the last
// one when it fits there, otherwise it starts a new line.  `spacing` < 0: the style's.
inline bool same_line_if_fits(float width, float spacing = -1.0f)
{
    const float gap   = spacing < 0.0f ? ImGui::GetStyle().ItemSpacing.x : spacing;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + gap + width > right)
        return false;
    ImGui::SameLine(0.0f, gap);
    return true;
}

inline float button_width(const char* label)
{
    return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

// Of a checkbox or a radio button.
inline float checkbox_width(const char* label)
{
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x
           + ImGui::CalcTextSize(label).x;
}

// Where SameLine() puts a control of `width` at the right end of a row that starts at the
// cursor with `label`.  Call it before the row's Selectable, which needs
// ImGuiSelectableFlags_AllowOverlap so that the control gets its clicks.
inline float row_end_x(const char* label, float width)
{
    const float x = ImGui::GetCursorPosX();
    return std::max(x + ImGui::GetContentRegionAvail().x - width,
                    x + ImGui::CalcTextSize(label).x + ImGui::GetStyle().ItemSpacing.x);
}

}   // namespace spectra::adapters::ros2

#endif
