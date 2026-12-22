#pragma once

// RosPlotSpec — what one ROS line shows: a field over time, a field over
// another field of the same topic (XY), or an expression over fields; which
// clock its samples are placed by, and how its values are scaled.

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "expression_series.hpp"
#include "ros_time_source.hpp"

namespace spectra::adapters::ros2
{

struct RosPlotSpec
{
    std::string topic{};
    std::string field{};      // empty: the topic's default field, not known yet
    double      scale{1.0};   // shown value = field * scale + offset
    double      offset{0.0};
    TimeSource  time{TimeSource::Receive};
    std::string x_field{};   // XY: X is this field of `topic`, not time
    // Computed: `topic`, `field` and `x_field` are empty, and `inputs` holds
    // one entry per variable of the expression, in the order it uses them.
    std::string                  expression{};
    std::vector<ExpressionInput> inputs{};

    bool is_xy() const { return !x_field.empty(); }
    bool is_expression() const { return !expression.empty(); }

    // The (topic, field) pairs it reads: X before Y, the inputs in order.
    std::vector<std::pair<std::string, std::string>> fields() const;
    // Its topics, each once.
    std::vector<std::string> topics() const;
};

// A scale a line can have: finite and not zero.
bool valid_scale(double scale, double offset);

// "/imu/linear_acceleration.x x 2 + 1": the name of a new line.
std::string plot_label(const RosPlotSpec& spec);

// The line's source as a data-binding URI, which layouts store
// (Series::data_binding()):
//   ros:///imu?time=header-stamp&scale=2&offset=1#linear_acceleration.x
//   ros:///pose?x=pose.position.x#pose.position.y          (XY)
//   ros://?$a=/imu:angular_velocity.x#abs($a)               (expression)
inline constexpr const char* kPlotBindingScheme = "ros";
std::string                  plot_binding(const RosPlotSpec& spec);
std::optional<RosPlotSpec>   parse_plot_binding(std::string_view uri);

}   // namespace spectra::adapters::ros2
