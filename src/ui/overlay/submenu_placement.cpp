#include "submenu_placement.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <cstring>

    #include <imgui.h>
    #include <imgui_internal.h>

namespace spectra::ui
{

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
