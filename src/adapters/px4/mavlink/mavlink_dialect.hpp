#pragma once

// The MAVLink messages Spectra knows, as constant tables.
//
// The data is in mavlink_message_table.hpp, generated from MAVLink's XML by
// tools/gen_mavlink_table.py.  It covers the PX4 dialect: development, common,
// standard and minimal.

#include <cstdint>
#include <span>
#include <string_view>

namespace spectra::px4
{

enum class MavFieldType : uint8_t
{
    U8,
    I8,
    U16,
    I16,
    U32,
    I32,
    U64,
    I64,
    F32,
    F64,
    Char,
};

// How a sender says that it has no value for a field.
enum class MavNoValue : uint8_t
{
    NoMark,      // it cannot, or it sends NaN
    Marked,      // the raw value is MavFieldDef::no_value; in an array, of each element
    AllMarked,   // every element of the array is
    NanFirst,    // the first element of the array is NaN: none of the others holds
};

struct MavFieldDef
{
    const char*  name;
    const char*  unit;    // of the scaled value; "" when the definition gives none
    double       scale;   // shown value = raw value * scale
    MavFieldType type;
    uint8_t      array_len;   // 0 for a scalar
    uint8_t      offset;      // in the payload as sent (wire order, little endian)
    MavNoValue   mark{MavNoValue::NoMark};
    double       no_value{0.0};
};

inline constexpr uint8_t MAV_NO_INSTANCE = 0xFF;

struct MavMessageDef
{
    const char* name;
    uint32_t    id;
    uint16_t    first_field;   // see mav_fields()
    uint8_t     field_count;
    uint8_t     crc_extra;   // seeds the checksum with the layout of the base fields
    uint8_t     min_len;     // payload size without extension fields
    uint8_t     max_len;     // payload size with them
    // Its field that says which battery, sensor or named value the message is about; one of
    // the message's fields, or MAV_NO_INSTANCE.
    uint8_t instance_field{MAV_NO_INSTANCE};
};

constexpr uint8_t mav_type_size(MavFieldType t)
{
    switch (t)
    {
        case MavFieldType::U8:
        case MavFieldType::I8:
        case MavFieldType::Char:
            return 1;
        case MavFieldType::U16:
        case MavFieldType::I16:
            return 2;
        case MavFieldType::U32:
        case MavFieldType::I32:
        case MavFieldType::F32:
            return 4;
        case MavFieldType::U64:
        case MavFieldType::I64:
        case MavFieldType::F64:
            return 8;
    }
    return 0;
}

// Every known message, sorted by id.
std::span<const MavMessageDef> mav_messages();

// nullptr for an unknown id / name.
const MavMessageDef* find_mav_message(uint32_t id);
const MavMessageDef* find_mav_message(std::string_view name);

// Fields of a message in the order of its definition.
std::span<const MavFieldDef> mav_fields(const MavMessageDef& msg);

// Names of the numeric values a message decodes to, in order: "roll" for a
// scalar, "q[0]".."q[3]" for an array; char arrays have none.  The strings live
// as long as the program.
std::span<const std::string_view> mav_value_names(const MavMessageDef& msg);

// Unit of a decoded value ("roll", "q[2]"); "" when it has none.
std::string_view mav_value_unit(const MavMessageDef& msg, std::string_view value_name);
// Is it always a whole number (an integer field that is not scaled)?
bool mav_value_is_whole(const MavMessageDef& msg, std::string_view value_name);

}   // namespace spectra::px4
