#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <utility>

    #include "ui/shell/panel.hpp"

namespace spectra::ui::shell
{
// ImGuiDir a panel with this default slot docks towards in the main window's
// dock space, or -1 when it does not dock (Floating; Center stays the canvas).
int dock_dir_for(DockSlot slot);

// Share of the dock space the slot's node takes when it is first split off
// (0 for slots that do not dock).
float dock_ratio_for(DockSlot slot);

// Keeps room for the canvas between the panels docked at the sides of the main window.
//
// When the window gets narrower, or a side is new, the sides give way until the canvas has
// its minimum; when it gets wider they go back to the widths they had.  A side that the user
// drags stays where he puts it.
class CanvasRoom
{
   public:
    static constexpr float MIN_CANVAS = 320.0f;
    static constexpr float MIN_SIDE   = 80.0f;

    // The widths for two sides that want `left` and `right` in a window of `total`; a side
    // that is not there wants 0.
    static std::pair<float, float> widths(float total, float left, float right);

    // Before ImGui::DockSpace(), in every frame.
    void apply(unsigned int dockspace_id, float width);

   private:
    struct Side
    {
        unsigned int node   = 0;
        float        wanted = 0.0f;
        float        given  = 0.0f;
    };
    Side  sides_[2];
    float width_ = 0.0f;
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
