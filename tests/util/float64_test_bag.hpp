#pragma once

// A small sqlite3 ROS 2 bag for tests: one std_msgs/msg/Float64 topic.

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <rosbag2_cpp/writer.hpp>
#include <rosbag2_storage/serialized_bag_message.hpp>
#include <rosbag2_storage/storage_options.hpp>
#include <rosbag2_storage/topic_metadata.hpp>
#include <std_msgs/msg/float64.hpp>
#include <string>
#include <vector>

#include "bag_message_compat.hpp"

namespace float64_test_bag
{

struct Bag
{
    std::string folder;    // the bag directory (metadata.yaml + storage file)
    std::string storage;   // its .db3 file; empty when writing failed
};

// Writes `values` on `topic`, one message every `step_ns` from `start_ns`, into
// a new folder under the temp directory named after `name`.  Nothing is recorded for
// `silence_ns` before the message `silence_before`.  `type_hash` is what Jazzy and later
// store of the definition of the type.
inline Bag write(const std::string&                  name,
                 const std::string&                  topic,
                 const std::vector<double>&          values,
                 int64_t                             start_ns       = 1000LL * 1000000000LL,
                 int64_t                             step_ns        = 100000000LL,
                 int64_t                             silence_ns     = 0,
                 size_t                              silence_before = 0,
                 [[maybe_unused]] const std::string& type_hash      = {})
{
    namespace fs = std::filesystem;
    Bag        bag;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    bag.folder =
        (fs::temp_directory_path() / ("spectra_" + name + "_" + std::to_string(stamp))).string();
    try
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = bag.folder;
        opts.storage_id = "sqlite3";
        {
            rosbag2_cpp::Writer writer;
            writer.open(opts);
            rosbag2_storage::TopicMetadata meta;
            meta.serialization_format = "cdr";
            meta.name                 = topic;
            meta.type                 = "std_msgs/msg/Float64";
#ifdef SPECTRA_ROSBAG2_RECV_TIMESTAMP
            meta.type_description_hash = type_hash;
#endif
            writer.create_topic(meta);

            rclcpp::Serialization<std_msgs::msg::Float64> serializer;
            for (size_t i = 0; i < values.size(); ++i)
            {
                std_msgs::msg::Float64 msg;
                msg.data = values[i];
                rclcpp::SerializedMessage serialized;
                serializer.serialize_message(&msg, &serialized);
                const auto& raw = serialized.get_rcl_serialized_message();

                auto bag_msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
                bag_msg->topic_name = topic;
                spectra::adapters::ros2::bag_compat::set_bag_message_timestamp(
                    *bag_msg,
                    start_ns + static_cast<int64_t>(i) * step_ns
                        + (i >= silence_before ? silence_ns : 0));
                bag_msg->serialized_data =
                    std::shared_ptr<rcutils_uint8_array_t>(new rcutils_uint8_array_t,
                                                           [](rcutils_uint8_array_t* a)
                                                           {
                                                               delete[] a->buffer;
                                                               delete a;
                                                           });
                bag_msg->serialized_data->allocator       = rcutils_get_default_allocator();
                bag_msg->serialized_data->buffer_length   = raw.buffer_length;
                bag_msg->serialized_data->buffer_capacity = raw.buffer_length;
                bag_msg->serialized_data->buffer          = new uint8_t[raw.buffer_length];
                std::memcpy(bag_msg->serialized_data->buffer, raw.buffer, raw.buffer_length);
                writer.write(bag_msg);
            }
        }
        for (const auto& entry : fs::directory_iterator(bag.folder))
        {
            if (entry.path().extension() == ".db3")
                bag.storage = entry.path().string();
        }
    }
    catch (...)
    {
        bag.storage.clear();
    }
    return bag;
}

}   // namespace float64_test_bag
