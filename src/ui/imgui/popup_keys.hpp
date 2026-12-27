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

// Whether a list or menu had the keys when this frame began.  ImGui closes it on Esc before
// the frame is drawn, and the dialog behind it would take the same Esc for itself.
inline bool& list_had_keys()
{
    static bool had = false;
    return had;
}

// Esc for the dialog being drawn: not when a list or a question opened from it is on top.
inline bool dialog_escape_pressed()
{
    return ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !list_had_keys()
           && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)
           && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
}

// Call after the ImGui::Begin() of a dialog.  While it has the focus its controls can be used
// with the keyboard, and the keys belong to it: Delete or G does not act on the plot behind it.
inline void use_keyboard_in_dialog()
{
    ImGuiWindow* window = ImGui::GetCurrentWindow()->RootWindow;
    window->StateStorage.SetBool(ImHashStr("##keyboard_dialog"), true);
    // No frame around a control before the first Tab: until then Enter is the dialog's.
    if (window->Appearing)
        ImGui::SetNavCursorVisible(false);
}

// A dialog has the keys: a modal popup on top, or a focused window that called
// use_keyboard_in_dialog().
inline bool dialog_has_keys()
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx)
        return false;
    if (!ctx->OpenPopupStack.empty())
    {
        const ImGuiWindow* top = ctx->OpenPopupStack.back().Window;
        return top && (top->Flags & ImGuiWindowFlags_Modal) != 0;
    }
    const ImGuiWindow* window = ctx->NavWindow ? ctx->NavWindow->RootWindow : nullptr;
    return window && (window->Active || window->WasActive)
           && window->StateStorage.GetBool(ImHashStr("##keyboard_dialog"));
}

// Enter or Space on the control drawn last, for one that acts on ImGui::IsItemClicked().
inline bool item_pressed_with_key()
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    return ctx->LastItemData.ID != 0 && ctx->NavActivateId == ctx->LastItemData.ID;
}

// The list or menu being drawn was opened with a key: the frame is on its first row at once, and
// the row under the resting mouse pointer is not the chosen one.
inline void show_keyboard_choice()
{
    ImGuiContext& g            = *ImGui::GetCurrentContext();
    g.NavCursorVisible         = true;
    g.NavHighlightItemUnderNav = true;
}

// The rows follow the keyboard, not the mouse, until the mouse moves.
inline bool choosing_with_keyboard()
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    return ctx->NavCursorVisible && ctx->NavHighlightItemUnderNav;
}

// Enter for the default button of a dialog.  When a control has the keyboard's frame, Enter
// presses that control instead.
inline bool default_button_key_pressed()
{
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    return !(ctx->NavCursorVisible && ctx->NavId != 0)
           && (ImGui::IsKeyPressed(ImGuiKey_Enter, false)
               || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
}

// Enter for the main button of the window being drawn, also out of a field in which something
// is typed.  Call it before the widgets, which take the key for themselves.
inline bool dialog_enter_pressed()
{
    // Not in the first frame: the Enter that opened it (command palette) is still down then.
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::IsWindowAppearing()
        || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
        return false;
    if (ImGui::GetIO().WantTextInput)
        return ImGui::IsKeyPressed(ImGuiKey_Enter, false)
               || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    return default_button_key_pressed();
}

// Call before ImGui::NewFrame(): Tab, the arrow keys, Enter and Escape work in an open list or
// menu, in a dialog and in a panel that got the keyboard with F6 (@p in_panel).  Elsewhere they
// are the plot's, and a click into a panel must not take them from it.
inline void update_popup_navigation(bool in_panel = false)
{
    ImGuiIO& io     = ImGui::GetIO();
    list_had_keys() = list_or_menu_open();
    if (list_had_keys() || dialog_has_keys() || in_panel)
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
