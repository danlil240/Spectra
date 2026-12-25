// MAVLink message table, frame decoding and the two frames Spectra sends.

#include <gtest/gtest.h>

#include "adapters/px4/mavlink/mavlink_codec.hpp"
#include "adapters/px4/mavlink/mavlink_dialect.hpp"
#include "mavlink_vectors.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace spectra::px4;

namespace
{

uint16_t x25(const uint8_t* d, size_t n, uint8_t extra)
{
    uint16_t   crc = 0xFFFF;
    const auto add = [&](uint8_t b)
    {
        auto t = static_cast<uint8_t>(b ^ (crc & 0xFF));
        t      = static_cast<uint8_t>(t ^ (t << 4));
        crc    = static_cast<uint16_t>((crc >> 8) ^ (t << 8) ^ (t << 3) ^ (t >> 4));
    };
    for (size_t i = 0; i < n; ++i)
        add(d[i]);
    add(extra);
    return crc;
}

// MAVLink 2 frame around `payload` as given (nothing is cut).
std::vector<uint8_t> frame_v2(uint32_t id, uint8_t crc_extra, const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> f = {0xFD,
                              static_cast<uint8_t>(payload.size()),
                              0,
                              0,
                              1,
                              1,
                              1,
                              static_cast<uint8_t>(id & 0xFF),
                              static_cast<uint8_t>((id >> 8) & 0xFF),
                              static_cast<uint8_t>(id >> 16)};
    f.insert(f.end(), payload.begin(), payload.end());
    const uint16_t crc = x25(f.data() + 1, f.size() - 1, crc_extra);
    f.push_back(static_cast<uint8_t>(crc & 0xFF));
    f.push_back(static_cast<uint8_t>(crc >> 8));
    return f;
}

double value(const TelemetryMessage& m, std::string_view name)
{
    for (const TelemetryField& f : m.fields)
        if (f.name == name)
            return f.value;
    ADD_FAILURE() << "no field " << name;
    return std::nan("");
}

}   // namespace

// ---------------------------------------------------------------------------
// Table
// ---------------------------------------------------------------------------

TEST(MavlinkTable, LookupByIdAndName)
{
    const MavMessageDef* attitude = find_mav_message(30);
    ASSERT_NE(attitude, nullptr);
    EXPECT_STREQ(attitude->name, "ATTITUDE");
    EXPECT_EQ(find_mav_message("ATTITUDE"), attitude);

    EXPECT_EQ(find_mav_message(200), nullptr);
    EXPECT_EQ(find_mav_message(0xFFFFFF), nullptr);
    EXPECT_EQ(find_mav_message("ATTITUDES"), nullptr);
    EXPECT_EQ(find_mav_message(""), nullptr);

    for (const MavMessageDef& def : mav_messages())
    {
        EXPECT_EQ(find_mav_message(def.id), &def);
        EXPECT_EQ(find_mav_message(std::string_view(def.name)), &def);
    }
}

// CRC_EXTRA as published in MAVLink's own C headers.
TEST(MavlinkTable, KnownChecksumSeeds)
{
    const std::pair<uint32_t, int> known[] = {{0, 50},
                                              {1, 124},
                                              {24, 24},
                                              {30, 39},
                                              {31, 246},
                                              {32, 185},
                                              {33, 104},
                                              {65, 118},
                                              {74, 20},
                                              {76, 152},
                                              {77, 143},
                                              {105, 93},
                                              {147, 154},
                                              {241, 90},
                                              {253, 83},
                                              {331, 91}};
    for (const auto& [id, crc] : known)
    {
        const MavMessageDef* def = find_mav_message(id);
        ASSERT_NE(def, nullptr) << id;
        EXPECT_EQ(def->crc_extra, crc) << def->name;
    }
}

TEST(MavlinkTable, CoversWhatPx4Streams)
{
    for (const char* name : {"HEARTBEAT",
                             "SYS_STATUS",
                             "GPS_RAW_INT",
                             "ATTITUDE",
                             "ATTITUDE_QUATERNION",
                             "LOCAL_POSITION_NED",
                             "VFR_HUD",
                             "HIGHRES_IMU",
                             "ACTUATOR_OUTPUT_STATUS",
                             "ESC_INFO",
                             "ESC_STATUS",
                             "VIBRATION",
                             "ESTIMATOR_STATUS",
                             "WIND_COV",
                             "BATTERY_STATUS",
                             "OPTICAL_FLOW_RAD",
                             "ODOMETRY",
                             "STATUSTEXT",
                             "EXTENDED_SYS_STATE",
                             "EVENT",
                             "UTM_GLOBAL_POSITION",
                             "GIMBAL_DEVICE_ATTITUDE_STATUS",
                             "RAW_RPM"})
        EXPECT_NE(find_mav_message(std::string_view(name)), nullptr) << name;
}

TEST(MavlinkTable, ValueNamesAndUnits)
{
    const MavMessageDef& def   = *find_mav_message("ATTITUDE_QUATERNION");
    const auto           names = mav_value_names(def);
    ASSERT_EQ(names.size(), 12u);
    EXPECT_EQ(names[1], "q1");
    EXPECT_EQ(names[8], "repr_offset_q[0]");
    EXPECT_EQ(names[11], "repr_offset_q[3]");

    const MavMessageDef& battery = *find_mav_message("BATTERY_STATUS");
    EXPECT_EQ(mav_value_unit(battery, "voltages[3]"), "V");
    EXPECT_EQ(mav_value_unit(battery, "current_battery"), "A");
    EXPECT_EQ(mav_value_unit(battery, "type"), "");
    EXPECT_EQ(mav_value_unit(battery, "no_such"), "");

    // Loads and losses come in tenths and hundredths of a percent.
    const MavMessageDef& status = *find_mav_message("SYS_STATUS");
    EXPECT_EQ(mav_value_unit(status, "load"), "%");
    EXPECT_EQ(mav_value_unit(status, "drop_rate_comm"), "%");
    for (const MavMessageDef& def : mav_messages())
        for (const MavFieldDef& f : mav_fields(def))
        {
            const std::string_view unit = f.unit;
            EXPECT_FALSE(unit.size() == 2 && unit[1] == '%') << def.name << "." << f.name;
        }
}

// Two values of the same name would share a plot.
TEST(MavlinkTable, ValueNamesAreUniquePerMessage)
{
    for (const MavMessageDef& def : mav_messages())
    {
        const auto                       names = mav_value_names(def);
        const std::set<std::string_view> unique(names.begin(), names.end());
        EXPECT_EQ(unique.size(), names.size()) << def.name;
    }
}

// ---------------------------------------------------------------------------
// Decoding
// ---------------------------------------------------------------------------

TEST(MavlinkVectors, DecodeToThePackedValues)
{
    for (const auto& v : spectra::test::mavlink_vectors())
    {
        SCOPED_TRACE(v.label);
        TelemetryMessage   m;
        MavlinkFrameStatus status = MavlinkFrameStatus::Invalid;
        ASSERT_EQ(decode_mavlink_frame(v.frame.data(), v.frame.size(), m, &status), v.frame.size());
        EXPECT_EQ(status, MavlinkFrameStatus::Ok);
        EXPECT_EQ(m.name, v.name);
        EXPECT_EQ(m.msg_id, v.msg_id);
        EXPECT_EQ(m.sysid, v.sysid);
        EXPECT_EQ(m.compid, v.compid);
        EXPECT_EQ(m.seq, v.seq);

        for (const auto& [name, expected] : v.values)
        {
            if (std::isnan(expected))
            {
                EXPECT_TRUE(std::isnan(value(m, name))) << name;
            }
            else
            {
                EXPECT_NEAR(value(m, name), expected, std::abs(expected) * 1e-12) << name;
            }
        }
        ASSERT_EQ(m.texts.size(), v.texts.size());
        for (size_t i = 0; i < v.texts.size(); ++i)
        {
            EXPECT_EQ(m.texts[i].name, v.texts[i].first);
            EXPECT_EQ(m.texts[i].value, v.texts[i].second);
        }

        // MAVLink 1 vectors list the base fields only; the rest reads as zero.
        for (const TelemetryField& f : m.fields)
        {
            const bool listed = std::any_of(v.values.begin(),
                                            v.values.end(),
                                            [&](const auto& e) { return f.name == e.first; });
            if (!listed)
            {
                EXPECT_EQ(f.value, 0.0) << f.name;
            }
        }
    }
}

// Every frame is refused when any one byte behind the start byte is wrong, and
// reported as incomplete when any number of bytes is missing.
TEST(MavlinkVectors, CorruptAndCutFramesAreNotDecoded)
{
    for (const auto& v : spectra::test::mavlink_vectors())
    {
        SCOPED_TRACE(v.label);
        const bool   is_signed   = v.frame[0] == 0xFD && (v.frame[2] & 1) != 0;
        const size_t checked_end = v.frame.size() - (is_signed ? 13 : 0);
        for (size_t i = 1; i < checked_end; ++i)
        {
            auto bad = v.frame;
            bad[i] ^= 0x10;
            TelemetryMessage   m;
            MavlinkFrameStatus status = MavlinkFrameStatus::Ok;
            decode_mavlink_frame(bad.data(), bad.size(), m, &status);
            EXPECT_NE(status, MavlinkFrameStatus::Ok) << "byte " << i;
        }
        for (size_t n = 1; n < v.frame.size(); ++n)
        {
            TelemetryMessage   m;
            MavlinkFrameStatus status = MavlinkFrameStatus::Ok;
            EXPECT_EQ(decode_mavlink_frame(v.frame.data(), n, m, &status), 0u);
            EXPECT_EQ(status, MavlinkFrameStatus::Incomplete) << n << " bytes";
        }
    }
}

// Wire order: largest types first, extension fields behind the base fields.
TEST(MavlinkDecodeTable, HandBuiltBatteryStatus)
{
    std::vector<uint8_t> p(54, 0);
    const auto           put16 = [&](size_t at, int v)
    {
        p[at]     = static_cast<uint8_t>(v & 0xFF);
        p[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    put16(0, 1500);    // current_consumed (32 bits)
    put16(8, -550);    // temperature
    put16(10, 4200);   // voltages[0]
    put16(28, 3900);   // voltages[9]
    put16(30, 1234);   // current_battery
    p[32] = 2;         // id
    p[35] = 0xFF;      // battery_remaining: -1
    put16(41, 3800);   // voltages_ext[0], behind time_remaining and charge_state
    const auto f = frame_v2(147, 154, p);

    TelemetryMessage m;
    ASSERT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
    EXPECT_DOUBLE_EQ(value(m, "current_consumed"), 1500.0);
    EXPECT_DOUBLE_EQ(value(m, "temperature"), -5.5);
    EXPECT_DOUBLE_EQ(value(m, "voltages[0]"), 4.2);
    EXPECT_DOUBLE_EQ(value(m, "voltages[9]"), 3.9);
    EXPECT_DOUBLE_EQ(value(m, "current_battery"), 12.34);
    EXPECT_DOUBLE_EQ(value(m, "id"), 2.0);
    EXPECT_TRUE(std::isnan(value(m, "battery_remaining")));   // -1: the sender does not know
    EXPECT_DOUBLE_EQ(value(m, "voltages_ext[0]"), 3.8);
}

// A sender that has no value for a field sends a mark instead.  It is no measurement:
// 65535 mV are not 65.5 V, and -1 cA no current.
TEST(MavlinkDecodeTable, MarksForNoValueAreNotValues)
{
    const auto put16 = [](std::vector<uint8_t>& p, size_t at, int v)
    {
        p[at]     = static_cast<uint8_t>(v & 0xFF);
        p[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    const auto decode = [](uint32_t id, uint8_t crc_extra, const std::vector<uint8_t>& p)
    {
        const auto       f = frame_v2(id, crc_extra, p);
        TelemetryMessage m;
        EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
        return m;
    };

    std::vector<uint8_t> status(31, 0);
    put16(status, 12, 335);
    put16(status, 14, 0xFFFF);
    put16(status, 16, -1);
    put16(status, 18, 125);
    status[30]         = 0xFF;
    TelemetryMessage m = decode(1, 124, status);
    EXPECT_DOUBLE_EQ(value(m, "load"), 33.5);
    EXPECT_DOUBLE_EQ(value(m, "drop_rate_comm"), 1.25);
    EXPECT_TRUE(std::isnan(value(m, "voltage_battery")));
    EXPECT_TRUE(std::isnan(value(m, "current_battery")));
    EXPECT_TRUE(std::isnan(value(m, "battery_remaining")));

    // Of an array, only the elements that carry the mark.
    std::vector<uint8_t> battery(54, 0);
    put16(battery, 8, 0x7FFF);
    put16(battery, 10, 4200);
    put16(battery, 12, 0xFFFF);
    put16(battery, 30, -2);   // a small charge current, not the mark
    m = decode(147, 154, battery);
    EXPECT_TRUE(std::isnan(value(m, "temperature")));
    EXPECT_DOUBLE_EQ(value(m, "voltages[0]"), 4.2);
    EXPECT_TRUE(std::isnan(value(m, "voltages[1]")));
    EXPECT_DOUBLE_EQ(value(m, "current_battery"), -0.02);

    // ATTITUDE_QUATERNION: an offset of zeros is none; one with a zero in it is one.
    std::vector<uint8_t> attitude(48, 0);
    attitude[4] = 1;   // so that the frame is not one zero byte
    m           = decode(31, 246, attitude);
    EXPECT_TRUE(std::isnan(value(m, "repr_offset_q[0]")));
    EXPECT_TRUE(std::isnan(value(m, "repr_offset_q[3]")));
    EXPECT_DOUBLE_EQ(value(m, "q2"), 0.0);
    const float one = 1.0f;
    std::memcpy(attitude.data() + 32, &one, sizeof one);
    m = decode(31, 246, attitude);
    EXPECT_DOUBLE_EQ(value(m, "repr_offset_q[0]"), 1.0);
    EXPECT_DOUBLE_EQ(value(m, "repr_offset_q[1]"), 0.0);
}

// "[NaN:]" in the definition: the first element speaks for the whole array.
TEST(MavlinkDecodeTable, ACovarianceThatStartsWithNaNIsUnknown)
{
    const MavMessageDef& def = *find_mav_message("ATTITUDE_QUATERNION_COV");
    const MavFieldDef*   cov = nullptr;
    for (const MavFieldDef& f : mav_fields(def))
        if (std::string_view(f.name) == "covariance")
            cov = &f;
    ASSERT_NE(cov, nullptr);
    EXPECT_EQ(cov->mark, MavNoValue::NanFirst);

    std::vector<uint8_t> p(def.max_len, 0);
    const float          nan  = std::numeric_limits<float>::quiet_NaN();
    const float          half = 0.5f;
    std::memcpy(p.data() + cov->offset, &nan, sizeof nan);
    std::memcpy(p.data() + cov->offset + 4, &half, sizeof half);
    const auto       f = frame_v2(def.id, def.crc_extra, p);
    TelemetryMessage m;
    ASSERT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
    EXPECT_TRUE(std::isnan(value(m, "covariance[0]")));
    EXPECT_TRUE(std::isnan(value(m, "covariance[1]")));
    EXPECT_TRUE(std::isnan(value(m, "covariance[8]")));
}

// A newer sender's extension fields that the table does not have are ignored.
TEST(MavlinkDecodeTable, BytesBehindTheLastKnownFieldAreIgnored)
{
    std::vector<uint8_t> p(40, 0xAB);   // ATTITUDE has 28
    std::fill(p.begin(), p.begin() + 28, uint8_t{0});
    p[0]         = 100;   // time_boot_ms
    const auto f = frame_v2(30, 39, p);

    TelemetryMessage m;
    ASSERT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
    EXPECT_EQ(m.fields.size(), 7u);
    EXPECT_DOUBLE_EQ(value(m, "time_boot_ms"), 100.0);
    EXPECT_DOUBLE_EQ(value(m, "yawspeed"), 0.0);
}

TEST(MavlinkDecodeTable, UnknownIdAndUnknownFeatures)
{
    auto               f = frame_v2(199999, 0, {1, 2, 3});
    TelemetryMessage   m;
    MavlinkFrameStatus status = MavlinkFrameStatus::Ok;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m, &status), f.size());
    EXPECT_EQ(status, MavlinkFrameStatus::UnknownId);
    EXPECT_EQ(m.msg_id, 199999u);

    // The specification has a receiver drop frames with such a flag.
    f    = frame_v2(30, 39, std::vector<uint8_t>(28, 1));
    f[2] = 0x02;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m, &status), 0u);
    EXPECT_EQ(status, MavlinkFrameStatus::Invalid);
}

// ---------------------------------------------------------------------------
// Sending: the expected bytes were packed by pymavlink
// ---------------------------------------------------------------------------

TEST(MavlinkEncode, GcsHeartbeat)
{
    const std::vector<uint8_t> expected = {0xFD, 0x09, 0x00, 0x00, 0x05, 0xFE, 0xBE,
                                           0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                           0x06, 0x08, 0x00, 0x04, 0x03, 0x65, 0xA6};
    EXPECT_EQ(encode_gcs_heartbeat(5), expected);
}

TEST(MavlinkEncode, SetMessageInterval)
{
    const std::vector<uint8_t> at_50_hz = {
        0xFD, 0x20, 0x00, 0x00, 0x06, 0xFE, 0xBE, 0x4C, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x41, 0x00,
        0x40, 0x9C, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x01, 0x01, 0x01, 0x79, 0x56};
    EXPECT_EQ(encode_set_message_interval(6, 1, 1, 30, 20000), at_50_hz);

    const std::vector<uint8_t> stop = {
        0xFD, 0x20, 0x00, 0x00, 0x07, 0xFE, 0xBE, 0x4C, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x41, 0x00,
        0x00, 0x80, 0xBF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x01, 0x02, 0x01, 0x33, 0x28};
    EXPECT_EQ(encode_set_message_interval(7, 2, 1, 30, -1), stop);
}
