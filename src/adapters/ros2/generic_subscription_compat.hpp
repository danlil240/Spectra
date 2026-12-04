#pragma once

// rclcpp generic-subscription callback compatibility for Humble and Jazzy.
//
// Jazzy removed AnySubscriptionCallback support for lambdas taking
//   const std::shared_ptr<rclcpp::SerializedMessage>&  (non-const pointee)
// Both distros accept:
//   const std::shared_ptr<const rclcpp::SerializedMessage>&
//
// Use SerializedMessageCallbackArg in create_generic_subscription lambdas and
// matching on_message() handlers. SerializationBase::deserialize_message()
// already takes const SerializedMessage*.
//
// message_typesupport_handle(): the rclcpp helper was renamed in Jazzy
// (get_typesupport_handle -> get_message_typesupport_handle).

#include <memory>
#include <string>

#include <rclcpp/serialized_message.hpp>
#include <rclcpp/typesupport_helpers.hpp>
#include <rclcpp/version.h>
#include <rcpputils/shared_library.hpp>

namespace spectra::adapters::ros2::sub_compat
{

using SerializedMessageConstPtr    = std::shared_ptr<const rclcpp::SerializedMessage>;
using SerializedMessageCallbackArg = const SerializedMessageConstPtr&;

inline const rosidl_message_type_support_t* message_typesupport_handle(
    const std::string&        type_name,
    const std::string&        ts_id,
    rcpputils::SharedLibrary& lib)
{
#if defined(RCLCPP_VERSION_MAJOR) && RCLCPP_VERSION_MAJOR >= 28
    return rclcpp::get_message_typesupport_handle(type_name, ts_id, lib);
#else
    return rclcpp::get_typesupport_handle(type_name, ts_id, lib);
#endif
}

}   // namespace spectra::adapters::ros2::sub_compat
