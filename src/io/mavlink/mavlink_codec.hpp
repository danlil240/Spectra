#pragma once

// MAVLink 1 / 2 frames: decoding of every message in mavlink_dialect.hpp, and
// encoding of the only two messages Spectra ever sends.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::px4
{

struct MavMessageDef;

// One named numeric value of a message.  `name` refers to a string that lives as
// long as the program (the message table).
struct TelemetryField
{
    std::string_view name;
    double           value{0.0};
};

// One char-array field of a message, e.g. STATUSTEXT.text.
struct TelemetryText
{
    std::string_view name;
    std::string      value;
};

// One decoded MAVLink message with its timestamp.
struct TelemetryMessage
{
    uint32_t                    msg_id{0};
    std::string_view            name;   // e.g. "ATTITUDE", "GPS_RAW_INT"
    uint64_t                    timestamp_us{0};
    std::vector<TelemetryField> fields;
    std::vector<TelemetryText>  texts;

    // Header of the frame (filled by decode_mavlink_frame).
    uint8_t sysid{0};
    uint8_t compid{0};
    uint8_t seq{0};

    // Plot X in seconds on the bridge's session time base (filled by the
    // bridge): the message's own boot time mapped by a fixed per-source offset,
    // or receive time since the bridge started when the message has none.
    double time_s{0.0};
};

enum class MavlinkFrameStatus
{
    Ok,           // frame decoded into `out`
    UnknownId,    // complete frame, id not known (CRC not verifiable); only header fields set
    BadCrc,       // checksum mismatch (returns 0)
    Incomplete,   // starts like a frame but ends behind the data (returns 0)
    Invalid,      // not a frame (returns 0)
};

// Decodes one MAVLink v1/v2 frame starting at data[0].  Returns the number of
// bytes the frame occupies (header + payload + CRC + signature if present), or 0
// if data does not start with a valid frame.  For UnknownId the frame length is
// returned so the caller can skip it.
//
// Field values are scaled to plain units (see MavFieldDef::scale).  Payload
// bytes the sender left out (trailing zeros in MAVLink 2, extension fields an
// older sender does not know) read as zero, and bytes behind the last known field
// are ignored.  Signatures are skipped, not checked.
size_t decode_mavlink_frame(const uint8_t*      data,
                            size_t              len,
                            TelemetryMessage&   out,
                            MavlinkFrameStatus* status = nullptr);

// Largest possible frame: v2 header, payload, CRC, signature.
inline constexpr size_t MAVLINK_MAX_FRAME = 10 + 255 + 2 + 13;

// ── Sending ────────────────────────────────────────────────────────────────
//
// Spectra observes.  It can announce itself as a ground station, so that links
// that wait for one start sending, and ask for message rates.  There is
// deliberately no general encoder here.

// Ids Spectra sends with: a ground station that is not QGroundControl (255).
inline constexpr uint8_t SPECTRA_MAV_SYSID  = 254;
inline constexpr uint8_t SPECTRA_MAV_COMPID = 190;   // MAV_COMP_ID_MISSIONPLANNER

inline constexpr uint16_t MAV_CMD_SET_MESSAGE_INTERVAL = 511;

// HEARTBEAT with type GCS.
std::vector<uint8_t> encode_gcs_heartbeat(uint8_t seq);

// COMMAND_LONG / MAV_CMD_SET_MESSAGE_INTERVAL to one component.  `interval_us`:
// time between messages, 0 for the sender's default rate, -1 to stop it.
std::vector<uint8_t> encode_set_message_interval(uint8_t  seq,
                                                 uint8_t  target_system,
                                                 uint8_t  target_component,
                                                 uint32_t msg_id,
                                                 int32_t  interval_us);

}   // namespace spectra::px4

namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
