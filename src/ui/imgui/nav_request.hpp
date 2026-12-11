#pragma once

// nav_request.hpp — ImGui keyboard-focus requests that still need a frame.

#include <imgui.h>
#include <imgui_internal.h>

namespace spectra::ui
{

// True while a keyboard-focus / activation request made during the last frame
// (ImGui::SetKeyboardFocusHere(), e.g. a dialog focusing its text field when
// it appears) is still to be applied: ImGui applies it at the next NewFrame.
// An idle app renders no frame until the next input event, so the request
// would land in the frame of that input: a click on a button then activates
// the text field instead and is lost.  The frame loop keeps rendering while
// this is true.
inline bool nav_request_pending(const ImGuiContext& g)
{
    return g.NavMoveSubmitted || g.NavMoveScoringItems || g.NavNextActivateId != 0;
}

}   // namespace spectra::ui
