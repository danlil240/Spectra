#pragma once

// RosPlotsPanel — the "Live Plots" panel: the time window and history of this
// window's live ROS plots, and the scale and offset of each line.

#include <functional>
#include <vector>

namespace spectra
{
class Figure;
}

namespace spectra::adapters::ros2
{

class RosLivePlots;

class RosPlotsPanel
{
   public:
    // `figures` lists the window's figures.
    RosPlotsPanel(RosLivePlots& plots, std::function<std::vector<Figure*>()> figures);

    // Called when the user changed a setting.
    void set_on_change(std::function<void()> fn) { on_change_ = std::move(fn); }

    // Inside an ImGui frame; a no-op without ImGui.
    void draw(bool* p_open);

   private:
    void draw_time_settings();
    void draw_lines();

    RosLivePlots&                         plots_;
    std::function<std::vector<Figure*>()> figures_;
    std::function<void()>                 on_change_;
};

}   // namespace spectra::adapters::ros2
