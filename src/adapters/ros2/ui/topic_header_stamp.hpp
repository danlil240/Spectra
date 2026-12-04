#pragma once

// Message latency from a header stamp, for the Topic Statistics panel.
//
// A stamped message type (sensor_msgs/Imu, nav_msgs/Odometry, ...) starts with a
// std_msgs/Header, whose stamp is the first thing in the serialized bytes: after the 4-byte CDR
// encapsulation header come int32 sec and uint32 nanosec.  So the latency of a message is the
// wall clock at arrival minus that stamp, and it can be read without deserializing the message.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "message_introspector.hpp"

namespace spectra::adapters::ros2
{

// True when the first field of the message is a `header` with a `stamp` (sec, nanosec), the
// layout of every stamped ROS message.  A header that is not the first field is not handled.
inline bool schema_starts_with_header_stamp(const MessageSchema& schema)
{
    if (schema.fields.empty())
        return false;
    const FieldDescriptor& first = schema.fields.front();
    if (first.name != "header" || first.type != FieldType::Message)
        return false;
    for (const FieldDescriptor& child : first.children)
    {
        if (child.name == "stamp" && child.type == FieldType::Message)
        {
            bool sec = false;
            bool ns  = false;
            for (const FieldDescriptor& t : child.children)
            {
                sec = sec || t.name == "sec";
                ns  = ns || t.name == "nanosec";
            }
            return sec && ns;
        }
    }
    return false;
}

// The stamp at the start of a serialized (CDR) message of a type for which
// schema_starts_with_header_stamp() holds, in nanoseconds since the epoch.  nullopt when the
// bytes are too short or not plain CDR (big or little endian).
inline std::optional<int64_t> cdr_leading_header_stamp_ns(std::span<const uint8_t> cdr)
{
    constexpr size_t kEncapsulation = 4;
    if (cdr.size() < kEncapsulation + 8)
        return std::nullopt;
    // Encapsulation id 0x0000 = CDR big endian, 0x0001 = CDR little endian.
    if (cdr[0] != 0x00 || cdr[1] > 0x01)
        return std::nullopt;
    const bool little = cdr[1] == 0x01;

    auto u32 = [&](size_t at) -> uint32_t
    {
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i)
        {
            const uint32_t b = cdr[at + (little ? i : 3 - i)];
            v |= b << (8 * i);
        }
        return v;
    };
    const auto sec  = static_cast<int32_t>(u32(kEncapsulation));
    const auto nsec = u32(kEncapsulation + 4);
    if (nsec >= 1'000'000'000u)
        return std::nullopt;
    return static_cast<int64_t>(sec) * 1'000'000'000LL + static_cast<int64_t>(nsec);
}

// Latency in microseconds of a message stamped `stamp_ns` that arrived at `now_ns`, or -1 when
// the stamp says nothing about transport delay: no stamp (0), a stamp in the future, or one
// more than an hour old (simulation time, replayed data).
inline int64_t header_latency_us(int64_t now_ns, int64_t stamp_ns)
{
    constexpr int64_t kMaxPlausibleNs = 3'600'000'000'000LL;
    if (stamp_ns <= 0)
        return -1;
    const int64_t diff = now_ns - stamp_ns;
    if (diff < 0 || diff > kMaxPlausibleNs)
        return -1;
    return diff / 1000;
}

}   // namespace spectra::adapters::ros2
