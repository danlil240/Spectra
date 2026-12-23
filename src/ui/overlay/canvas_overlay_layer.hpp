#pragma once

#ifdef SPECTRA_USE_IMGUI

struct ImDrawList;

namespace spectra::ui
{

// Draw list for canvas-level overlays: split-pane splitters and the active
// pane outline, dock drop zones, rubber bands, measure lines and similar.
//
// Draws into a transparent, input-less, full-display window that is kept just
// above the canvas-level windows (the ones created with
// ImGuiWindowFlags_NoBringToFrontOnFocus, such as pane headers) and below
// every other window: floating panels, menus, popups, modals and tooltips.
// ImGui::GetForegroundDrawList() would draw over all of those.
//
// Must be called between ImGui::NewFrame() and ImGui::Render(). Calling it
// several times in a frame returns the same draw list.
ImDrawList* canvas_overlay_draw_list();

// Put the current window (call between ImGui::Begin() and ImGui::End()) at
// the canvas overlay level, above the overlays drawn so far this frame: for a
// window that belongs to the plot, such as the ROI stats popup, which must
// cover data tips and other canvas overlays but stay below floating panels,
// menus, popups, modals and tooltips.  A NoBringToFrontOnFocus window is
// otherwise created behind every other window.
void raise_current_window_to_canvas_overlay();

// Whether the mouse can reach what is drawn on the canvas itself and tests the
// raw position (pane tabs, splitters): no modal is open and no menu, popup or
// floating panel is under the pointer.
bool canvas_has_pointer();

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
