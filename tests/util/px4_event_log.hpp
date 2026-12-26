#pragma once

// PX4 events for tests: a small dictionary in the format of PX4's all_events.json, and the
// messages that put it and events into a ULogBuilder.

#include "ulog_builder.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace px4_test
{

inline uint32_t crc32(std::string_view data)
{
    uint32_t c = ~0u;
    for (const char b : data)
    {
        c ^= static_cast<uint8_t>(b);
        for (int bit = 0; bit < 8; ++bit)
            c = (c >> 1) ^ ((c & 1u) != 0 ? 0xEDB88320u : 0u);
    }
    return ~c;
}

template <typename T>
void append(std::string& out, T value)
{
    char bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));   // little-endian hosts only, as the ULog writers
    out.append(bytes, sizeof(T));
}

// A number of an xz header: 7 bits in each byte.
inline std::string xz_number(uint64_t v)
{
    std::string out;
    for (; v >= 0x80; v >>= 7)
        out.push_back(static_cast<char>(v | 0x80));
    out.push_back(static_cast<char>(v));
    return out;
}

// How xz_file() departs from a proper file.
struct XzFaults
{
    char        check{1};          // 1: CRC32
    std::string sizes{};           // of the block, in its header: two numbers
    std::string filters{"\x21"};   // LZMA2
    uint64_t    index_unpacked{0};
};

// An .xz file with one block around `lzma2`, which decodes to `data`.
inline std::string xz_file(const std::string& lzma2,
                           const std::string& data,
                           const XzFaults&    faults = {})
{
    std::string       out("\xFD"
                          "7zXZ\0",
                    6);
    const std::string flags{'\0', faults.check};
    out += flags;
    append(out, crc32(flags));

    std::string header;
    header.push_back('\0');   // its size, below
    header.push_back(static_cast<char>(static_cast<int>(faults.filters.size()) - 1
                                       + (faults.sizes.empty() ? 0 : 0xC0)));
    header += faults.sizes;
    for (const char filter : faults.filters)
    {
        header.push_back(filter);
        header.push_back(1);
        header.push_back(16);   // a dictionary of 1 MB
    }
    while (header.size() % 4 != 0)
        header.push_back('\0');
    header[0] = static_cast<char>(header.size() / 4);
    append(header, crc32(header));
    out += header;
    out += lzma2;
    const size_t unpadded = header.size() + lzma2.size() + 4;
    while (out.size() % 4 != 0)
        out.push_back('\0');
    append(out, crc32(data));

    std::string index(1, '\0');
    index += xz_number(1) + xz_number(unpadded) + xz_number(data.size() + faults.index_unpacked);
    while (index.size() % 4 != 0)
        index.push_back('\0');
    append(index, crc32(index));
    out += index;
    std::string footer;
    append(footer, static_cast<uint32_t>(index.size() / 4 - 1));
    footer += flags;
    append(out, crc32(footer));
    return out + footer + "YZ";
}

// `data` as LZMA2 chunks that are not compressed.
inline std::string lzma2_stored(std::string_view data)
{
    std::string out;
    for (size_t at = 0; at < data.size();)
    {
        const size_t n = data.size() - at < 0x10000 ? data.size() - at : size_t{0x10000};
        out.push_back(at == 0 ? 1 : 2);
        out.push_back(static_cast<char>((n - 1) >> 8));
        out.push_back(static_cast<char>((n - 1) & 0xFF));
        out += data.substr(at, n);
        at += n;
    }
    out.push_back('\0');
    return out;
}

inline std::string xz_stored(const std::string& data)
{
    return xz_file(lzma2_stored(data), data);
}

// Ids of events in kEvents: the component (1) in the highest byte.
constexpr uint32_t kSummary         = 0x01000001;   // the head of a report of checks
constexpr uint32_t kNoGcs           = 0x01000002;   // (modes, checks)
constexpr uint32_t kLowBattery      = 0x01000003;   // (modes, checks, float)
constexpr uint32_t kFlightTime      = 0x01000004;   // of the health group
constexpr uint32_t kFailsafe        = 0x01000010;   // (action, cause, seconds)
constexpr uint32_t kLowBatteryLevel = 0x01000011;
constexpr uint32_t kReturn          = 0x01000012;   // (int32 metres, float metres)
constexpr uint32_t kSensors         = 0x01000013;   // (bit field, float)
constexpr uint32_t kTypes           = 0x01000014;   // one of each number
constexpr uint32_t kMarkup          = 0x01000015;
constexpr uint32_t kStrange         = 0x01000016;   // (uint8, a type nobody knows, uint8)
constexpr uint32_t kOtherComponent  = 0x02000010;

inline const std::string kEvents = R"json({"version": 1, "components": {
"1": {"namespace": "px4", "enums": {
  "action_t": {"type": "uint8_t", "entries": {
    "0": {"name": "none", "description": ""}, "3": {"name": "rtl", "description": "RTL"}}},
  "cause_t": {"type": "uint8_t", "entries": {
    "2": {"name": "crit", "description": "Critical battery level"}}},
  "sensors_t": {"type": "uint16_t", "is_bitfield": true, "entries": {
    "1": {"name": "a", "description": "accel"}, "2": {"name": "g", "description": "gyro"},
    "256": {"name": "m", "description": "magnetometer"}}}},
 "event_groups": {
  "arming_check": {"events": {
   "1": {"name": "sum", "message": "Arming check summary event", "arguments": [
     {"type": "uint64_t", "name": "error"}]},
   "2": {"name": "gcs", "message": "No connection to the ground control station", "arguments": [
     {"type": "uint32_t", "name": "modes"}, {"type": "uint8_t", "name": "health"}]},
   "3": {"name": "bat", "message": "Low battery ({3:.1} V)", "arguments": [
     {"type": "uint32_t", "name": "modes"}, {"type": "uint8_t", "name": "health"},
     {"type": "float", "name": "volt"}]}}},
  "health": {"events": {
   "4": {"name": "time", "message": "Remaining flight time low", "arguments": [
     {"type": "uint32_t", "name": "modes"}, {"type": "uint8_t", "name": "health"}]}}},
  "default": {"events": {
   "16": {"name": "fs", "message": "{2}: switching to {1} in {3} seconds", "arguments": [
     {"type": "px4::action_t", "name": "action"}, {"type": "cause_t", "name": "cause"},
     {"type": "uint16_t", "name": "delay"}]},
   "17": {"name": "low", "message": "Low battery level, return advised",
     "description": "Land <a href=\"x\">soon</a>."},
   "18": {"name": "ret", "message": "RTL: start return at {1m_v} ({2:.1m_v} above destination)",
     "arguments": [{"type": "int32_t", "name": "alt"}, {"type": "float", "name": "rel"}]},
   "19": {"name": "sens", "message": "Failed: {1}, {2:.2m/s}, {2m^2}, {2:.0C}", "arguments": [
     {"type": "sensors_t", "name": "s"}, {"type": "float", "name": "v"}]},
   "20": {"name": "types", "message": "{1} {2} {3} {4} {5} {6} {7}", "arguments": [
     {"type": "int8_t", "name": "a"}, {"type": "uint8_t", "name": "b"},
     {"type": "int16_t", "name": "c"}, {"type": "uint32_t", "name": "d"},
     {"type": "int64_t", "name": "e"}, {"type": "uint64_t", "name": "f"},
     {"type": "float", "name": "g"}]},
   "21": {"name": "markup", "message": "Set <param>NAV_RCL_ACT</param>\nto \\<5 \\{x\\} {0} {a} a < b"},
   "22": {"name": "strange", "message": "{1} {2} {3}", "arguments": [
     {"type": "uint8_t", "name": "a"}, {"type": "matrix_t", "name": "b"},
     {"type": "uint8_t", "name": "c"}]}}}}},
"2": {"namespace": "gimbal", "event_groups": {"default": {"events": {
   "16": {"name": "x", "message": "Gimbal {1}", "arguments": [
     {"type": "uint8_t", "name": "n"}]}}}}}}})json";

template <typename... T>
std::string event_arguments(T... values)
{
    std::string out;
    (append(out, values), ...);
    return out;
}

// Log levels as PX4 packs them: the one of the log, and the one for the ground station.
constexpr uint8_t event_levels(int in_the_log, int to_the_ground)
{
    return static_cast<uint8_t>(in_the_log << 4 | to_the_ground);
}

constexpr uint16_t kEventMsgId = 900;

// The dictionary in two parts, as PX4 writes it, and the topic `event`.
inline void define_events(ULogBuilder& log, const std::string& dictionary)
{
    const size_t half = dictionary.size() / 2;
    const auto   part = [&](const std::string& bytes, bool continued)
    {
        log.add_info_multi("uint8_t[" + std::to_string(bytes.size()) + "] metadata_events",
                           bytes,
                           continued);
    };
    part(dictionary.substr(0, half), false);
    part(dictionary.substr(half), true);
    log.add_format(
        "event:uint64_t timestamp;uint32_t id;uint16_t event_sequence;uint8_t[25] arguments;"
        "uint8_t log_levels;");
    log.add_subscription(0, kEventMsgId, "event");
}

inline void add_event(ULogBuilder&       log,
                      uint64_t           t_us,
                      uint32_t           id,
                      uint8_t            levels,
                      const std::string& arguments = {})
{
    std::string fields;
    append(fields, id);
    append(fields, uint16_t{0});
    fields += arguments;
    fields.resize(6 + 25, '\0');
    fields.push_back(static_cast<char>(levels));
    log.add_data(kEventMsgId, t_us, reinterpret_cast<const uint8_t*>(fields.data()), fields.size());
}

}   // namespace px4_test
