#pragma once

#include <cstdint>
#include <cstring>
#include <exception>
#include <span>

#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>

namespace spectra::adapters::ros2
{

// False when the bytes are not a message of this type.
template <typename MsgT>
bool deserialize_cdr(std::span<const uint8_t> cdr, MsgT& out)
{
    if (cdr.size() < 4)
        return false;
    try
    {
        rclcpp::SerializedMessage serialized(cdr.size());
        auto&                     raw = serialized.get_rcl_serialized_message();
        std::memcpy(raw.buffer, cdr.data(), cdr.size());
        raw.buffer_length = cdr.size();
        rclcpp::Serialization<MsgT>().deserialize_message(&serialized, &out);
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

}   // namespace spectra::adapters::ros2
