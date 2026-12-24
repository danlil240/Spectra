#pragma once

// nav_request.hpp — ImGui focus requests and input that still need a frame.

#include <algorithm>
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

// Frames still to draw for input that ImGui held back, asked after NewFrame():
// a press and a release that arrived together are handled in two frames, and a
// menu the release opens is measured in one more before it is seen.
inline int frames_due_after_input(const ImGuiContext& g, int due)
{
    constexpr int FRAMES = 3;
    return g.InputEventsQueue.Size > 0 ? FRAMES : std::max(0, due - 1);
}

}   // namespace spectra::ui
