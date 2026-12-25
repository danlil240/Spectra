#include "submenu_placement.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <cstring>

    #include <imgui.h>
    #include <imgui_internal.h>

namespace spectra::ui
{

namespace
{
// After BeginMenu(), or EndMenu() of an open one: the next row follows a row that is @p extra
// higher than the text.  Not SetCursorPos(): ImGui reports that as an error after a last row.
void end_menu_row(float extra)
{
    ImGui::PopStyleVar();
    ImGuiWindowTempData& dc = ImGui::GetCurrentWindow()->DC;
    dc.CursorPos.y -= 0.5f * extra;
    dc.CursorMaxPos.y =
        std::max(dc.CursorMaxPos.y, dc.CursorPos.y - ImGui::GetStyle().ItemSpacing.y);
}
}   // namespace

bool begin_row_menu(const char* label, float row_h, bool enabled)
{
    const float  extra   = row_h - ImGui::GetTextLineHeight();
    const ImVec2 spacing = ImGui::GetStyle().ItemSpacing;
    ImGui::GetCurrentWindow()->DC.CursorPos.y += 0.5f * extra;
    // A row reaches half the item spacing beyond its text on both sides.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing.x, spacing.y + extra));
    if (ImGui::BeginMenu(label, enabled))
        return true;
    end_menu_row(extra);
    return false;
}

void end_row_menu(float row_h)
{
    ImGui::EndMenu();
    end_menu_row(row_h - ImGui::GetTextLineHeight());
}

void keep_submenus_above_parents()
{
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx)
        return;
    ImGuiContext& g = *ctx;
    // The popup stack is in nesting order: popup n was opened from popup n-1.
    for (int n = 1; n < g.OpenPopupStack.Size; ++n)
    {
        ImGuiWindow* parent = g.OpenPopupStack[n - 1].Window;
        ImGuiWindow* child  = g.OpenPopupStack[n].Window;
        if (!parent || !child || !child->Active)
            continue;
        // Nested submenus are child windows of their menu and drawn with it.
        parent = parent->RootWindow;
        child  = child->RootWindow;
        if (parent == child)
            continue;
        const int ip = ImGui::FindWindowDisplayIndex(parent);
        const int ic = ImGui::FindWindowDisplayIndex(child);
        if (ip < 0 || ic < 0 || ic > ip)
            continue;
        // Put the child just above its parent; the windows in between keep
        // their order and stay below the parent.
        std::memmove(&g.Windows.Data[ic],
                     &g.Windows.Data[ic + 1],
                     static_cast<size_t>(ip - ic) * sizeof(ImGuiWindow*));
        g.Windows.Data[ip] = child;
    }
}

SubmenusBesideScrollbar::SubmenusBesideScrollbar()
{
    window_ = ImGui::GetCurrentWindow();
    if (!window_ || !window_->ScrollbarY)
    {
        window_ = nullptr;
        return;
    }
    // ImGui places a submenu against [parent left + overlap, parent right -
    // overlap - ScrollbarSizes.x], overlap = ItemInnerSpacing.x.  Reading
    // the scrollbar width as -overlap puts the submenu's left edge on the
    // parent's outer edge.  ScrollbarSizes is only read in Begin() (the
    // parent's own, already done this frame) and by submenu placement, and
    // it is restored before the parent's next Begin().
    scrollbar_w_              = window_->ScrollbarSizes.x;
    window_->ScrollbarSizes.x = -ImGui::GetStyle().ItemInnerSpacing.x;
}

SubmenusBesideScrollbar::~SubmenusBesideScrollbar()
{
    if (window_)
        window_->ScrollbarSizes.x = scrollbar_w_;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
