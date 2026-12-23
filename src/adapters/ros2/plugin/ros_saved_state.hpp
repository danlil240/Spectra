#pragma once

// RosSavedState — a window's ROS state as text: what the plugin stores in
// Spectra files, and the last session.  The text is a .spectra-ros-session
// file (RosSession, any version) with a few more keys, so sessions spectra-ros
// wrote open the same way.
//
// capture_plots() and build_plots() turn a figure's ROS lines into session
// entries and back.

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ros_plot_spec.hpp"
#include "ros_session.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
}   // namespace spectra

namespace spectra::adapters::ros2
{

struct RosSavedState
{
    RosSession              session;        // with the plots of the first figure
    std::vector<RosSession> more_figures;   // only their grids and plots
    // Missing in files of spectra-ros.
    std::optional<TimeSource> time_source;
    std::optional<double>     history_s;   // 0 = no limit
    // The ROS lines of a file that holds its figures itself, by position: what
    // they show (plot_binding()).
    struct Line
    {
        size_t      figure = 0;
        size_t      axes   = 0;
        size_t      series = 0;
        std::string binding;
        bool        right = false;   // on the right y axis of `axes`
    };
    std::vector<Line> lines{};

    // The plots of `figures` after those there are.
    void add_figures(std::vector<RosSession> figures);
};

std::string to_text(const RosSavedState& state);
// False with `error` set for text that is not a session.
bool from_text(const std::string& text, RosSavedState& state, std::string& error);

// The grid and the ROS lines of `figure`, into `session`: those `spec_of`
// knows, and those that only name what they show (plot_binding()): their bag
// was closed, or their topic could not be read.  True when there was one.
using SpecOfFn = std::function<const RosPlotSpec*(const LineSeries&)>;
bool capture_plots(const Figure& figure, const SpecOfFn& spec_of, RosSession& session);

// Makes the session's grid in `figure`, and its lines with `add` (null: the
// line could not be added), with their look.
using AddPlotFn = std::function<LineSeries*(const RosPlotSpec& spec, Axes& ax)>;
void build_plots(const RosSession& session, Figure& figure, const AddPlotFn& add);

}   // namespace spectra::adapters::ros2
