#pragma once

// typesupport_compat.hpp — rclcpp typesupport handle lookup across ROS2 distros.
//
// Humble: get_typesupport_handle.  Jazzy (rclcpp >= 28) adds
// get_message_typesupport_handle; Lyrical removes the old name.

#include <string>

#include <rclcpp/typesupport_helpers.hpp>
#include <rclcpp/version.h>
#include <rcpputils/shared_library.hpp>

namespace spectra::adapters::ros2::detail
{
inline const rosidl_message_type_support_t* get_message_ts_handle(const std::string& type_name,
                                                                  const std::string& ts_id,
                                                                  rcpputils::SharedLibrary& lib)
{
#if defined(RCLCPP_VERSION_MAJOR) && RCLCPP_VERSION_MAJOR >= 28
    return rclcpp::get_message_typesupport_handle(type_name, ts_id, lib);
#else
    return rclcpp::get_typesupport_handle(type_name, ts_id, lib);
#endif
}
}   // namespace spectra::adapters::ros2::detail
