#pragma once

// dialog.hpp — the frame that all dialogs share.
//
// A title bar with the name at the left and a close button at the right, a border and the
// same colors and padding.  The close button and Esc do what Cancel does; both are handled
// here.  The buttons below are widgets::dialog_buttons().

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>

namespace spectra::ui
{

struct DialogOptions
{
    ImGuiWindowFlags flags         = ImGuiWindowFlags_AlwaysAutoResize;
    bool             escape_closes = true;   // false while Esc belongs to something in it
};

// A dialog beside which the app can be used.  It opens in the middle, unless the caller has
// set a place.  @p title may end in "###id".
//
//     bool closed = false;
//     if (begin_dialog("Fit###fit", closed))
//     {
//         ...
//         end_dialog();
//     }
//     if (closed) ...
//
// @p closed is set when the close button or Esc was pressed; the result is false then.
bool begin_dialog(const char* title, bool& closed, const DialogOptions& options = {});
void end_dialog();

// The same for a question that has to be answered first.  ImGui::OpenPopup(title) opens it
// and ImGui::CloseCurrentPopup() closes it, which the close button and Esc do themselves.
bool begin_modal_dialog(const char* title, bool& closed, const DialogOptions& options = {});
void end_modal_dialog();

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
