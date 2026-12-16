#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <functional>

    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/input/input.hpp"

namespace spectra
{

// The window callbacks drop a pointer move while ImGui wants the mouse, and
// ImGui judges that from the previous frame's hover.  So the move that takes
// the pointer off a window (a dialog's button, a menu, the legend) onto the
// plot is dropped, and the hover tooltip and readout wait for the next move.
// Called once a frame after the frame's UI is built, so this frame's hover
// decides: gives a dropped move to the plot once ImGui no longer wants the
// mouse (the frame the move asked for, not one later).
// `before_move` lets the caller pick the figure under the pointer (split
// view).  Returns true when the move was replayed.
inline bool replay_pending_pointer_move(bool&                                      pending,
                                        double                                     x,
                                        double                                     y,
                                        bool                                       palette_open,
                                        ImGuiIntegration&                          ui,
                                        InputHandler&                              input,
                                        const std::function<void(double, double)>& before_move = {})
{
    if (!pending || palette_open || ui.wants_capture_mouse_this_frame() || ui.is_tab_interacting()
        || input.is_any_drag_active())
        return false;
    pending = false;
    if (before_move)
        before_move(x, y);
    input.on_mouse_move(x, y);
    return true;
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
