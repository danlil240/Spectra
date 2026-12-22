#pragma once

// RosPlotsPanel — the "Live Plots" panel: the time window, history and clock of
// this window's live ROS plots, the scale and offset of each line, and new XY
// plots.

#include <functional>
#include <vector>

#include "ros_plot_spec.hpp"

namespace spectra
{
class Figure;
}

namespace spectra::adapters::ros2
{

class RosCore;
class RosLivePlots;

class RosPlotsPanel
{
   public:
    struct Actions
    {
        std::function<std::vector<Figure*>()>   figures;   // of the window
        std::function<void(TimeSource)>         set_time_source;
        std::function<void(const RosPlotSpec&)> plot;      // in a plot of its own
        std::function<void()>                   changed;   // a setting; may be empty
    };
    RosPlotsPanel(RosCore& core, RosLivePlots& plots, Actions actions);

    // Inside an ImGui frame; a no-op without ImGui.
    void draw(bool* p_open);

   private:
    void draw_time_settings();
    void draw_lines();
    void draw_new_xy();
    void changed()
    {
        if (actions_.changed)
            actions_.changed();
    }

    RosCore&      core_;
    RosLivePlots& plots_;
    Actions       actions_;
    RosPlotSpec   xy_;   // being put together
};

}   // namespace spectra::adapters::ros2
