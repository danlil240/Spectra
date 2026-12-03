#pragma once

// cdr_field_decoder — numeric field values from serialized (CDR) ROS 2 messages.
//
// Serialized bytes are never read at struct offsets: strings and sequences
// (every std_msgs/Header has a string) move every later field, so a fixed
// offset only works for messages without them.  Instead each message is
// deserialized through the type support into a properly constructed message
// object, exactly as the live subscriber does, and the FieldAccessors of
// message_introspector read that object.
//
// One CdrMessageDecoder per message type (per topic) owns the message object
// and reuses it for every message.  Not thread-safe: use one per thread.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "message_introspector.hpp"

namespace spectra::adapters::ros2
{

class CdrMessageDecoder
{
   public:
    // Resolves the type support for "package/msg/Name".  Returns nullptr when
    // the type (or its typesupport library) cannot be found.
    static std::unique_ptr<CdrMessageDecoder> create(const std::string& type_name);

    ~CdrMessageDecoder();

    CdrMessageDecoder(const CdrMessageDecoder&)            = delete;
    CdrMessageDecoder& operator=(const CdrMessageDecoder&) = delete;

    // Deserialize one message (4-byte CDR header included, as stored in a bag)
    // into the reused message object.  Returns false for truncated or
    // malformed bytes; the message object is then in a valid, default state.
    bool deserialize(std::span<const uint8_t> cdr);

    // The message object filled by the last successful deserialize().  Valid
    // until the next call.  Pass it to FieldAccessor::extract_*.
    const void* message() const;

   private:
    CdrMessageDecoder();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The shared decode function for bag playback and the headless exporter.
//
// Deserializes `cdr` and writes one value per accessor into `out` (same
// order; element 0 for array fields; NaN where a value does not exist, for
// example an empty sequence).  `out.size()` must be at least
// `accessors.size()`.  Returns false, leaving `out` untouched, when the bytes
// cannot be deserialized.
bool decode_cdr_fields(CdrMessageDecoder&             decoder,
                       std::span<const uint8_t>       cdr,
                       std::span<const FieldAccessor> accessors,
                       std::span<double>              out);

// Numeric leaf paths of `schema` that a FieldAccessor can read from a
// deserialized message.  Leaves std::vector<bool> sequences out (their
// storage is a bit set, not an array of bool).
std::vector<std::string> cdr_decodable_paths(const MessageSchema& schema);

}   // namespace spectra::adapters::ros2
