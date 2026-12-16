#pragma once

#ifdef SPECTRA_USE_IMGUI

struct ImGuiWindow;

namespace spectra::ui
{

// Draws every open popup above the popup it was opened from.  Clicking a
// submenu row ("Plot as") focuses the menu that holds it, and ImGui then
// brings that menu to the front, over the submenu it just opened; where the
// two overlap (beside a scrollbar) the submenu's first letters were hidden.
//
// Call once per frame after the UI is built and before ImGui::Render().
void keep_submenus_above_parents();

// While alive, a submenu opened from the current window (a popup or menu)
// opens beside the window's outer edge.  ImGui lets a submenu cover the
// parent's vertical scrollbar, so in a menu tall enough to scroll the
// submenu sat over the scrollbar and the parent's right edge.  Create it
// right after BeginPopup()/BeginMenu() and keep it until the matching
// EndPopup()/EndMenu().
class SubmenusBesideScrollbar
{
   public:
    SubmenusBesideScrollbar();
    ~SubmenusBesideScrollbar();
    SubmenusBesideScrollbar(const SubmenusBesideScrollbar&)            = delete;
    SubmenusBesideScrollbar& operator=(const SubmenusBesideScrollbar&) = delete;

   private:
    ImGuiWindow* window_      = nullptr;
    float        scrollbar_w_ = 0.0f;
};

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
