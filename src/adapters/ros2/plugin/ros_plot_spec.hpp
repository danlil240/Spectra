#pragma once

// RosPlotSpec — what one ROS line shows: which field, and how its values are
// scaled.

#include <string>

namespace spectra::adapters::ros2
{

struct RosPlotSpec
{
    std::string topic;
    std::string field;        // empty: the topic's default field, not known yet
    double      scale{1.0};   // shown value = field * scale + offset
    double      offset{0.0};

    bool operator==(const RosPlotSpec&) const = default;
};

// A scale a line can have: finite and not zero.
bool valid_scale(double scale, double offset);

// "/imu/linear_acceleration.x x 2 + 1": the name of a new line.
std::string plot_label(const RosPlotSpec& spec);

}   // namespace spectra::adapters::ros2
