#pragma once

// rosbag2 API shim: Humble uses SerializedBagMessage::time_stamp; Jazzy+ uses
// recv_timestamp/send_timestamp. CMake sets SPECTRA_ROSBAG2_RECV_TIMESTAMP when
// the linked rosbag2_storage provides the newer fields (see CMakeLists.txt).
// Humble also keeps the offered QoS profiles as YAML text and has no type hashes.

#include <cstdint>
#include <exception>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <rclcpp/node_interfaces/node_graph_interface.hpp>
#include <rclcpp/qos.hpp>
#include <rcutils/allocator.h>
#include <rosbag2_storage/serialized_bag_message.hpp>
#include <rosbag2_storage/topic_metadata.hpp>
#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    #include <rosidl_runtime_c/message_type_support_struct.h>
    #include <rosidl_runtime_c/type_hash.h>
#endif

#include "generic_subscription_compat.hpp"

namespace spectra::adapters::ros2::bag_compat
{

inline int64_t bag_message_timestamp_ns(const rosbag2_storage::SerializedBagMessage& msg)
{
#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    return msg.recv_timestamp;
#else
    return msg.time_stamp;
#endif
}

inline void set_bag_message_timestamp(rosbag2_storage::SerializedBagMessage& msg,
                                      int64_t                                timestamp_ns)
{
#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    msg.recv_timestamp = timestamp_ns;
    msg.send_timestamp = timestamp_ns;
#else
    msg.time_stamp = timestamp_ns;
#endif
}

// The profiles as Humble stores them.
inline std::string qos_profiles_yaml(const std::vector<rclcpp::QoS>& profiles)
{
    std::ostringstream yaml;
    const auto         duration = [&yaml](const char* key, const rmw_time_t& time)
    { yaml << "  " << key << ":\n    sec: " << time.sec << "\n    nsec: " << time.nsec << "\n"; };
    for (const rclcpp::QoS& profile : profiles)
    {
        const rmw_qos_profile_t& qos = profile.get_rmw_qos_profile();
        yaml << "- history: " << static_cast<int>(qos.history) << "\n  depth: " << qos.depth
             << "\n  reliability: " << static_cast<int>(qos.reliability)
             << "\n  durability: " << static_cast<int>(qos.durability) << "\n";
        duration("deadline", qos.deadline);
        duration("lifespan", qos.lifespan);
        yaml << "  liveliness: " << static_cast<int>(qos.liveliness) << "\n";
        duration("liveliness_lease_duration", qos.liveliness_lease_duration);
        yaml << "  avoid_ros_namespace_conventions: "
             << (qos.avoid_ros_namespace_conventions ? "true" : "false") << "\n";
    }
    return yaml.str();
}

#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
// "RIHS01_..."; empty when it cannot be written.
inline std::string type_hash_text(const rosidl_type_hash_t& hash)
{
    const rcutils_allocator_t allocator = rcutils_get_default_allocator();
    char*                     text      = nullptr;
    if (rosidl_stringify_type_hash(&hash, allocator, &text) != RCUTILS_RET_OK)
        return {};
    const std::string out = text;
    allocator.deallocate(text, allocator.state);
    return out;
}

// Empty when the publishers do not tell, or do not agree.
inline std::string type_hash_text(const std::vector<rclcpp::TopicEndpointInfo>& publishers)
{
    std::string hash;
    for (const auto& info : publishers)
    {
        if (info.topic_type_hash().version == ROSIDL_TYPE_HASH_VERSION_UNSET)
            continue;
        const std::string offered = type_hash_text(info.topic_type_hash());
        if (offered.empty() || (!hash.empty() && hash != offered))
            return {};
        hash = offered;
    }
    return hash;
}
#endif

// The hash of the definition of a message type that is installed here; empty when the type is
// not installed, or before Jazzy, where ROS has none.
inline std::string installed_type_hash([[maybe_unused]] const std::string& type_name)
{
#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    try
    {
        const auto library = rclcpp::get_typesupport_library(type_name, "rosidl_typesupport_cpp");
        const rosidl_message_type_support_t* type =
            sub_compat::message_typesupport_handle(type_name, "rosidl_typesupport_cpp", *library);
        if (type && type->get_type_hash_func)
            return type_hash_text(*type->get_type_hash_func(type));
    }
    catch (const std::exception&)   // not installed
    {
    }
#endif
    return {};
}

// What the bag stores of the definition of a topic's type; empty before Jazzy.
inline std::string recorded_type_hash([[maybe_unused]] const rosbag2_storage::TopicMetadata& topic)
{
#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    return topic.type_description_hash;
#else
    return {};
#endif
}

// What `ros2 bag record` stores of the publishers of a topic.  `ros2 bag play` publishes with
// the QoS that it finds here.
inline void set_publishers(rosbag2_storage::TopicMetadata&               topic,
                           const std::vector<rclcpp::TopicEndpointInfo>& publishers)
{
    std::vector<rclcpp::QoS> offered;
    for (const auto& info : publishers)
        offered.push_back(info.qos_profile());
#if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    topic.offered_qos_profiles  = std::move(offered);
    topic.type_description_hash = type_hash_text(publishers);
#else
    topic.offered_qos_profiles = qos_profiles_yaml(offered);
#endif
}

}   // namespace spectra::adapters::ros2::bag_compat
