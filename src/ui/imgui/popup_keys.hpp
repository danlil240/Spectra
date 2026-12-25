#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>
    #include <imgui_internal.h>

namespace spectra::ui
{

// A list or menu is open (a dropdown, a context menu, a menu of the menu bar), and no dialog
// lies over it.  The keys belong to it then, not to the plot behind it.  While a text field is
// edited they belong to that field: Down must not take the focus away from it.
inline bool list_or_menu_open()
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || ctx->OpenPopupStack.empty() || ctx->IO.WantTextInput)
        return false;
    const ImGuiWindow* top = ctx->OpenPopupStack.back().Window;
    return top && (top->Flags & ImGuiWindowFlags_Modal) == 0;
}

inline ImGuiID dialog_keys_id()
{
    return ImHashStr("spectra_dialog_keys");
}

// Call after the ImGui::Begin() of a dialog that is a plain window: while it has the focus the
// keys belong to it, as in a modal one, so Delete or G does not act on the plot behind it.
inline void take_dialog_keys()
{
    ImGui::GetCurrentWindow()->RootWindow->StateStorage.SetBool(dialog_keys_id(), true);
}

// The window with the focus is such a dialog.
inline bool dialog_has_keys()
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->NavWindow)
        return false;
    const ImGuiWindow* root = ctx->NavWindow->RootWindow;
    return (root->Active || root->WasActive) && root->StateStorage.GetBool(dialog_keys_id());
}

// Call before ImGui::NewFrame(): the arrow keys, Enter and Escape work in an open list or
// menu.  Elsewhere they are the plot's, and a click into a panel must not take them from it.
inline void update_popup_navigation()
{
    ImGuiIO& io = ImGui::GetIO();
    if (list_or_menu_open())
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
