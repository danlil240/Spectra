#pragma once

// RosStartConfig — what `spectra --addon "ROS 2" ARGS...` asks for.
//
// The options are those of the spectra-ros program, which passes them on.
// Standard library only: spectra-ros checks its command line with this before
// it starts anything.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::adapters::ros2
{

// The add-on's name: its manifest's, and `spectra --addon NAME`.
inline constexpr const char* kRosAddonName = "ROS 2";

// The time window a live plot can show, in seconds.
inline constexpr double kMinViewSeconds     = 1.0;
inline constexpr double kMaxViewSeconds     = 3600.0;
inline constexpr double kDefaultViewSeconds = 30.0;
inline constexpr int    kMaxGridCells       = 16;   // --rows and --cols, each

struct RosStartConfig
{
    std::vector<std::string> topics;   // "topic" (its default field) or "topic:field"
    std::string              bag;      // a storage file or a bag folder
    std::optional<double>    bag_rate;
    std::optional<bool>      bag_loop;
    bool                     sim_time{false};
    std::string              session;   // a .spectra-ros-session file
    bool                     no_restore{false};
    std::string              layout;   // a ros_layout_names() entry; empty = not given
    std::optional<double>    window_s;
    std::string              node_name{"spectra_ros"};
    int                      rows{1};
    int                      cols{1};
    std::vector<std::string> ros_args;   // "--ros-args" and what follows it
};

struct RosStartArgs
{
    RosStartConfig config;
    std::string    error;   // why the arguments are wrong; empty when they are not
    bool           help{false};
};

// `args` without the program's name.  Arguments after a problem are not read.
RosStartArgs parse_ros_start_args(const std::vector<std::string>& args);

// The options, one per line.
std::string ros_start_usage(std::string_view program);

// Names of the panel layouts: --layout and the ROS menu.
const std::vector<std::string>& ros_layout_names();
// The panels a layout shows; empty for "plot-only" and for an unknown name.
std::vector<std::string> ros_layout_panels(std::string_view name);

// A .db3 or .mcap file name, or a folder with a metadata.yaml.
bool looks_like_ros_bag(const std::string& path);

}   // namespace spectra::adapters::ros2
