#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <spectra/math3d.hpp>

#include "scene/scene_geometry.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <nav_msgs/msg/occupancy_grid.hpp>
#endif

namespace spectra::adapters::ros2
{

struct OccupancyGridFrame
{
    std::string        topic;
    std::string        frame_id;
    uint64_t           stamp_ns{0};
    uint32_t           width{0};
    uint32_t           height{0};
    double             resolution{0.05};
    spectra::Transform origin{};   // of cell (0, 0)'s outer corner in the message frame
    std::shared_ptr<const SceneImageData> image;   // null for an empty map
};

// Cells (-1 unknown, 0 free .. 100 occupied) as a picture.  Missing cells are
// unknown.
inline std::shared_ptr<const SceneImageData> colorize_occupancy(const std::vector<int8_t>& cells,
                                                                uint32_t                   width,
                                                                uint32_t                   height)
{
    if (width == 0 || height == 0 || cells.empty())
        return nullptr;

    auto image    = std::make_shared<SceneImageData>();
    image->width  = width;
    image->height = height;
    image->rgba.resize(static_cast<size_t>(width) * height * 4u);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i)
    {
        const int8_t value = i < cells.size() ? cells[i] : int8_t{-1};
        uint8_t*     out   = &image->rgba[i * 4u];
        if (value < 0)
        {
            out[0] = 80;
            out[1] = 80;
            out[2] = 100;
            out[3] = 180;
            continue;
        }
        const float free = 1.0f - std::min(1.0f, static_cast<float>(value) / 100.0f);
        out[0]           = static_cast<uint8_t>(240.0f * free);
        out[1]           = static_cast<uint8_t>(240.0f * free);
        out[2]           = static_cast<uint8_t>(240.0f * free + 255.0f * (1.0f - free));
        out[3]           = 255;
    }
    return image;
}

#ifdef SPECTRA_USE_ROS2
inline uint64_t occupancy_stamp_ns(const builtin_interfaces::msg::Time& stamp)
{
    return static_cast<uint64_t>(stamp.sec) * 1'000'000'000ULL
           + static_cast<uint64_t>(stamp.nanosec);
}

inline OccupancyGridFrame decode_occupancy_grid(const nav_msgs::msg::OccupancyGrid& msg,
                                                const std::string&                  topic)
{
    const auto& position    = msg.info.origin.position;
    const auto& orientation = msg.info.origin.orientation;

    OccupancyGridFrame frame;
    frame.topic              = topic;
    frame.frame_id           = msg.header.frame_id;
    frame.stamp_ns           = occupancy_stamp_ns(msg.header.stamp);
    frame.width              = msg.info.width;
    frame.height             = msg.info.height;
    frame.resolution         = msg.info.resolution;
    frame.origin.translation = {position.x, position.y, position.z};
    const spectra::quat rotation{static_cast<float>(orientation.x),
                                 static_cast<float>(orientation.y),
                                 static_cast<float>(orientation.z),
                                 static_cast<float>(orientation.w)};
    if (spectra::quat_length(rotation) > 1e-3)   // all zero in a map without one
        frame.origin.rotation = spectra::quat_normalize(rotation);
    frame.image = colorize_occupancy(msg.data, frame.width, frame.height);
    return frame;
}
#endif

}   // namespace spectra::adapters::ros2
