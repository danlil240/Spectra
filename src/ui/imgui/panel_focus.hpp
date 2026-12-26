#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <string_view>
    #include <vector>

namespace spectra::ui
{

// The panels F6 goes through, as drawn last frame, from left to right and from top to bottom:
// the sidebars, the timeline, and every panel with a title.  Not a dialog, which has the keys
// anyway, and not a panel in an OS window of its own.  Call after ImGui::NewFrame().
inline std::vector<ImGuiWindow*> panels_for_keyboard()
{
    std::vector<ImGuiWindow*> panels;
    const ImGuiContext*       ctx = ImGui::GetCurrentContext();
    if (!ctx)
        return panels;
    constexpr ImGuiWindowFlags NOT_A_PANEL = ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip
                                             | ImGuiWindowFlags_Modal | ImGuiWindowFlags_NoNavInputs
                                             | ImGuiWindowFlags_NoNavFocus;
    for (ImGuiWindow* w : ctx->Windows)
    {
        const std::string_view name   = w->Name;
        const bool             titled = !name.starts_with("##") || name == "##data_sidebar"
                            || name == "##inspector" || name == "##timeline_panel";
        if (!titled || name.starts_with("Debug##") || w->RootWindow != w || !w->WasActive
            || w->Hidden || w->Collapsed || (w->Flags & NOT_A_PANEL) != 0
            || w->Viewport != ImGui::GetMainViewport()
            || w->StateStorage.GetBool(ImHashStr("##keyboard_dialog")))
            continue;
        panels.push_back(w);
    }
    std::stable_sort(panels.begin(),
                     panels.end(),
                     [](const ImGuiWindow* a, const ImGuiWindow* b)
                     { return a->Pos.x != b->Pos.x ? a->Pos.x < b->Pos.x : a->Pos.y < b->Pos.y; });
    return panels;
}

// Gives the keyboard to the panel @p step places after @p current (0 = the plot, which comes
// before the first panel and after the last one).  Returns the panel that has it now, 0 for the
// plot.  Call between ImGui::NewFrame() and the panels' ImGui::Begin().
inline ImGuiID focus_next_panel(ImGuiID current, int step)
{
    const std::vector<ImGuiWindow*> panels = panels_for_keyboard();
    const int                       places = static_cast<int>(panels.size()) + 1;
    int                             at     = 0;
    for (int i = 1; i < places; ++i)
    {
        if (panels[static_cast<size_t>(i - 1)]->ID == current)
            at = i;
    }
    at = ((at + step) % places + places) % places;
    if (at == 0)
    {
        ImGui::FocusWindow(nullptr);
        return 0;
    }
    ImGuiWindow*  panel = panels[static_cast<size_t>(at - 1)];
    ImGuiContext& g     = *ImGui::GetCurrentContext();
    ImGui::FocusWindow(panel);
    if (g.NavWindow != panel)   // a modal keeps the focus
        return 0;
    // On its first control, with the frame around it.
    ImGui::NavInitWindow(panel, true);
    g.NavCursorVisible         = true;
    g.NavHighlightItemUnderNav = true;
    return panel->ID;
}

// Whether the panel that F6 gave the keyboard still has it.  A click ends it: with the mouse in a
// panel the keys are the plot's.  A list or menu opened from the panel does not.
inline bool panel_keeps_keyboard(ImGuiID panel)
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || panel == 0)
        return false;
    for (const bool clicked : ctx->IO.MouseClicked)
    {
        if (clicked)
            return false;
    }
    if (!ctx->OpenPopupStack.empty())
        return true;
    const ImGuiWindow* window = ctx->NavWindow ? ctx->NavWindow->RootWindow : nullptr;
    return window && window->ID == panel && window->WasActive;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
