#include "mavlink_codec.hpp"

#include "mavlink_dialect.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

namespace spectra::px4
{

namespace
{

constexpr uint8_t STX_V1 = 0xFE;
constexpr uint8_t STX_V2 = 0xFD;

constexpr uint8_t IFLAG_SIGNED = 0x01;

constexpr uint32_t MSG_HEARTBEAT    = 0;
constexpr uint32_t MSG_COMMAND_LONG = 76;

template <typename T>
double read_as(const uint8_t* p)
{
    T v{};
    std::memcpy(&v, p, sizeof(T));   // MAVLink is little endian, like every target
    return static_cast<double>(v);
}

double read_value(const uint8_t* p, MavFieldType type)
{
    switch (type)
    {
        case MavFieldType::U8:
        case MavFieldType::Char:
            return read_as<uint8_t>(p);
        case MavFieldType::I8:
            return read_as<int8_t>(p);
        case MavFieldType::U16:
            return read_as<uint16_t>(p);
        case MavFieldType::I16:
            return read_as<int16_t>(p);
        case MavFieldType::U32:
            return read_as<uint32_t>(p);
        case MavFieldType::I32:
            return read_as<int32_t>(p);
        case MavFieldType::U64:
            return read_as<uint64_t>(p);
        case MavFieldType::I64:
            return read_as<int64_t>(p);
        case MavFieldType::F32:
            return read_as<float>(p);
        case MavFieldType::F64:
            return read_as<double>(p);
    }
    return 0.0;
}

// X.25 checksum over the bytes behind the start byte, then CRC_EXTRA.
uint16_t frame_crc(const uint8_t* data, size_t n, uint8_t crc_extra)
{
    uint16_t crc = 0xFFFF;
    auto     add = [&crc](uint8_t b)
    {
        uint8_t tmp = static_cast<uint8_t>(b ^ static_cast<uint8_t>(crc & 0xFF));
        tmp         = static_cast<uint8_t>(tmp ^ (tmp << 4));
        crc         = static_cast<uint16_t>((crc >> 8) ^ (static_cast<uint16_t>(tmp) << 8)
                                    ^ (static_cast<uint16_t>(tmp) << 3) ^ (tmp >> 4));
    };
    for (size_t i = 0; i < n; ++i)
        add(data[i]);
    add(crc_extra);
    return crc;
}

// MAVLink 2 frame around a full-size payload (trailing zeros are cut here).
std::vector<uint8_t> encode_frame(uint8_t seq, uint32_t msg_id, const std::vector<uint8_t>& payload)
{
    size_t len = payload.size();
    while (len > 1 && payload[len - 1] == 0)
        --len;

    std::vector<uint8_t> f = {STX_V2,
                              static_cast<uint8_t>(len),
                              0,   // incompatible features
                              0,   // compatible features
                              seq,
                              SPECTRA_MAV_SYSID,
                              SPECTRA_MAV_COMPID,
                              static_cast<uint8_t>(msg_id & 0xFF),
                              static_cast<uint8_t>((msg_id >> 8) & 0xFF),
                              static_cast<uint8_t>((msg_id >> 16) & 0xFF)};
    f.insert(f.end(), payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(len));
    const uint16_t crc = frame_crc(f.data() + 1, f.size() - 1, find_mav_message(msg_id)->crc_extra);
    f.push_back(static_cast<uint8_t>(crc & 0xFF));
    f.push_back(static_cast<uint8_t>(crc >> 8));
    return f;
}

void put_float(std::vector<uint8_t>& p, size_t offset, float v)
{
    std::memcpy(p.data() + offset, &v, sizeof(v));
}

}   // namespace

size_t decode_mavlink_frame(const uint8_t*      data,
                            size_t              len,
                            TelemetryMessage&   out,
                            MavlinkFrameStatus* status)
{
    MavlinkFrameStatus  dummy;
    MavlinkFrameStatus& st = status ? *status : dummy;
    st                     = MavlinkFrameStatus::Invalid;

    if (len == 0 || (data[0] != STX_V1 && data[0] != STX_V2))
        return 0;

    const bool   v2         = data[0] == STX_V2;
    const size_t header_len = v2 ? 10 : 6;
    if (v2 && len >= 3 && (data[2] & ~IFLAG_SIGNED) != 0)
        return 0;   // features that change the frame in unknown ways
    if (len < header_len)
    {
        st = MavlinkFrameStatus::Incomplete;
        return 0;
    }

    const size_t payload_len = data[1];
    const bool   is_signed   = v2 && (data[2] & IFLAG_SIGNED) != 0;
    const size_t frame_len   = header_len + payload_len + 2 + (is_signed ? 13 : 0);
    if (frame_len > len)
    {
        st = MavlinkFrameStatus::Incomplete;
        return 0;
    }

    // Sequence, system and component ids sit right before the message id.
    const uint8_t  seq    = data[v2 ? 4 : 2];
    const uint8_t  sysid  = data[v2 ? 5 : 3];
    const uint8_t  compid = data[v2 ? 6 : 4];
    const uint32_t msg_id = v2 ? static_cast<uint32_t>(data[7])
                                     | (static_cast<uint32_t>(data[8]) << 8)
                                     | (static_cast<uint32_t>(data[9]) << 16)
                               : data[5];

    const MavMessageDef* def = find_mav_message(msg_id);
    if (!def)
    {
        // Structurally complete frame with an id the table does not have: its
        // CRC cannot be verified.  Let the caller step over it.
        st         = MavlinkFrameStatus::UnknownId;
        out.msg_id = msg_id;
        out.seq    = seq;
        out.sysid  = sysid;
        out.compid = compid;
        return frame_len;
    }

    const uint16_t crc       = frame_crc(data + 1, header_len - 1 + payload_len, def->crc_extra);
    const uint8_t* crc_bytes = data + header_len + payload_len;
    if ((crc & 0xFF) != crc_bytes[0] || (crc >> 8) != crc_bytes[1])
    {
        st = MavlinkFrameStatus::BadCrc;
        return 0;
    }

    // Senders strip trailing zero bytes and older ones do not know the extension
    // fields: decode from a zero-extended copy.
    uint8_t payload[255] = {};
    std::memcpy(payload, data + header_len, payload_len);

    out.msg_id = msg_id;
    out.name   = def->name;
    out.seq    = seq;
    out.sysid  = sysid;
    out.compid = compid;
    out.timestamp_us =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count());

    const auto names = mav_value_names(*def);
    out.fields.clear();
    out.fields.reserve(names.size());
    out.texts.clear();
    size_t next = 0;
    for (const MavFieldDef& f : mav_fields(*def))
    {
        const uint8_t* p = payload + f.offset;
        if (f.type == MavFieldType::Char)
        {
            const size_t cap  = f.array_len == 0 ? 1 : f.array_len;
            const void*  zero = std::memchr(p, 0, cap);
            const size_t n =
                zero ? static_cast<size_t>(static_cast<const uint8_t*>(zero) - p) : cap;
            out.texts.push_back({f.name, std::string(reinterpret_cast<const char*>(p), n)});
            continue;
        }
        const size_t size   = mav_type_size(f.type);
        const size_t count  = f.array_len == 0 ? 1 : f.array_len;
        const auto   raw    = [&](size_t i) { return read_value(p + i * size, f.type); };
        const auto   marked = [&](size_t i) { return raw(i) == f.no_value; };
        bool         none   = false;   // of the elements holds
        if (f.mark == MavNoValue::NanFirst)
            none = std::isnan(raw(0));
        else if (f.mark == MavNoValue::AllMarked)
            for (size_t i = 0; i < count && (none = marked(i)); ++i)
            {
            }
        for (size_t i = 0; i < count; ++i)
        {
            const bool no_value = none || (f.mark == MavNoValue::Marked && marked(i));
            out.fields.push_back(
                {names[next++],
                 no_value ? std::numeric_limits<double>::quiet_NaN() : raw(i) * f.scale});
        }
    }

    st = MavlinkFrameStatus::Ok;
    return frame_len;
}

std::vector<uint8_t> encode_gcs_heartbeat(uint8_t seq)
{
    // custom_mode (u32), type, autopilot, base_mode, system_status, mavlink_version
    std::vector<uint8_t> p(9, 0);
    p[4] = 6;   // MAV_TYPE_GCS
    p[5] = 8;   // MAV_AUTOPILOT_INVALID
    p[7] = 4;   // MAV_STATE_ACTIVE
    p[8] = 3;   // MAVLink version
    return encode_frame(seq, MSG_HEARTBEAT, p);
}

std::vector<uint8_t> encode_set_message_interval(uint8_t  seq,
                                                 uint8_t  target_system,
                                                 uint8_t  target_component,
                                                 uint32_t msg_id,
                                                 int32_t  interval_us)
{
    // param1..param7 (float), command (u16), target_system, target_component,
    // confirmation
    std::vector<uint8_t> p(33, 0);
    put_float(p, 0, static_cast<float>(msg_id));
    put_float(p, 4, static_cast<float>(interval_us));
    p[28] = static_cast<uint8_t>(MAV_CMD_SET_MESSAGE_INTERVAL & 0xFF);
    p[29] = static_cast<uint8_t>(MAV_CMD_SET_MESSAGE_INTERVAL >> 8);
    p[30] = target_system;
    p[31] = target_component;
    return encode_frame(seq, MSG_COMMAND_LONG, p);
}

}   // namespace spectra::px4
