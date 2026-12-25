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

// ImGui::BeginMenu() / EndMenu() for a menu whose other rows are Selectables
// @p row_h high: the submenu's row is as high (BeginMenu() makes it as high as
// its text), and so are the plain rows in the submenu.
bool begin_row_menu(const char* label, float row_h, bool enabled = true);
void end_row_menu(float row_h);

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
