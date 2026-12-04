#pragma once

// Message types that are large by nature: images, point clouds, maps.  Subscribing to one
// only to measure its rate pulls the whole stream over the network, so the app never does
// that by itself.

#include <array>
#include <string_view>

namespace spectra::adapters::ros2
{

inline bool is_large_message_type(std::string_view type_name)
{
    const auto             slash = type_name.rfind('/');
    const std::string_view leaf =
        slash == std::string_view::npos ? type_name : type_name.substr(slash + 1);

    // Image, CompressedImage, DisparityImage, ...; PointCloud, PointCloud2, ...
    if (leaf.ends_with("Image") || leaf.starts_with("PointCloud"))
        return true;

    constexpr std::array<std::string_view, 13> kLargeLeaves{
        "OccupancyGrid",           // nav_msgs
        "OccupancyGridUpdate",     // map_msgs
        "Costmap",                 // nav2_msgs
        "VoxelGrid",               // nav2_msgs
        "GridMap",                 // grid_map_msgs
        "Octomap",                 // octomap_msgs
        "Mesh",                    // shape_msgs
        "CompressedVideo",         // foxglove_msgs
        "FFMPEGPacket",            // ffmpeg_image_transport_msgs
        "VelodyneScan",            // velodyne_msgs
        "PacketMsg",               // ouster_ros
        "CustomMsg",               // livox_ros_driver2
        "CompressedPointCloud2",   // point_cloud_interfaces
    };
    for (const std::string_view large : kLargeLeaves)
    {
        if (leaf == large)
            return true;
    }
    return false;
}

}   // namespace spectra::adapters::ros2
