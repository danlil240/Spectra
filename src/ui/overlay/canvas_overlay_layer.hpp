#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/series.hpp>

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

// The part of the window in which `figure` is shown: its pane without the tab
// strip.  A page of plots that scrolls has plots partly or wholly outside it.  Set
// every frame for the figures on screen; the whole window when it was never set.
void set_figure_area(const void* figure, const Rect& area);
Rect figure_area(const void* figure);

// The common part of two rectangles; no width or height when there is none.
Rect intersect(const Rect& a, const Rect& b);

// Cuts what the current window has drawn so far to `area`.  Call it just before
// ImGui::End(): it includes the background and border drawn by ImGui::Begin().
void clip_current_window(const Rect& area);

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
