// Unit tests for Px4Bridge — state machine and channel management.
//
// Tests the bridge lifecycle, TelemetryChannel ring buffer, and state
// transitions.  No real network or MAVLink device needed.

#include <gtest/gtest.h>

#include "px4_bridge.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace spectra::adapters::px4;

// ---------------------------------------------------------------------------
// TelemetryChannel tests
// ---------------------------------------------------------------------------

TEST(TelemetryChannelTest, PushAndSnapshot)
{
    TelemetryChannel ch;
    ch.capacity = 5;

    TelemetryMessage msg;
    msg.name         = "ATTITUDE";
    msg.timestamp_us = 1000;
    msg.fields.push_back({"roll", 0.1});

    ch.push(msg);
    EXPECT_EQ(ch.count, 1u);

    auto snap = ch.snapshot();
    ASSERT_EQ(snap.size(), 1u);
    EXPECT_EQ(snap[0].name, "ATTITUDE");
}

TEST(TelemetryChannelTest, RingBufferWrap)
{
    TelemetryChannel ch;
    ch.capacity = 3;

    for (int i = 0; i < 5; ++i)
    {
        TelemetryMessage msg;
        msg.name         = "MSG";
        msg.timestamp_us = static_cast<uint64_t>(i) * 1000;
        msg.fields.push_back({"val", static_cast<double>(i)});
        ch.push(msg);
    }

    EXPECT_EQ(ch.count, 5u);

    auto snap = ch.snapshot();
    ASSERT_EQ(snap.size(), 3u);   // capacity = 3

    // Should contain the last 3 messages (indices 2, 3, 4).
    EXPECT_EQ(snap[0].timestamp_us, 2000u);
    EXPECT_EQ(snap[1].timestamp_us, 3000u);
    EXPECT_EQ(snap[2].timestamp_us, 4000u);
}

TEST(TelemetryChannelTest, Latest)
{
    TelemetryChannel ch;
    ch.capacity = 10;

    TelemetryMessage msg1;
    msg1.name         = "HB";
    msg1.timestamp_us = 100;
    ch.push(msg1);

    TelemetryMessage msg2;
    msg2.name         = "HB";
    msg2.timestamp_us = 200;
    ch.push(msg2);

    auto latest = ch.latest();
    EXPECT_EQ(latest.timestamp_us, 200u);
}

TEST(TelemetryChannelTest, LatestEmpty)
{
    TelemetryChannel ch;
    auto             latest = ch.latest();
    EXPECT_TRUE(latest.name.empty());
}

// ---------------------------------------------------------------------------
// Px4Bridge state machine tests
// ---------------------------------------------------------------------------

TEST(Px4BridgeTest, DefaultState)
{
    Px4Bridge bridge;
    EXPECT_EQ(bridge.state(), BridgeState::Disconnected);
    EXPECT_FALSE(bridge.is_connected());
    EXPECT_FALSE(bridge.is_receiving());
    EXPECT_EQ(bridge.total_messages(), 0u);
}

TEST(Px4BridgeTest, InitSetsEndpoint)
{
    Px4Bridge bridge;
    EXPECT_TRUE(bridge.init("192.168.1.1", 14550));
    EXPECT_EQ(bridge.host(), "192.168.1.1");
    EXPECT_EQ(bridge.port(), 14550);
}

TEST(Px4BridgeTest, ChannelNamesEmpty)
{
    Px4Bridge bridge;
    auto      names = bridge.channel_names();
    EXPECT_TRUE(names.empty());
}

TEST(Px4BridgeTest, ChannelLatestNotFound)
{
    Px4Bridge bridge;
    auto      latest = bridge.channel_latest("nonexistent");
    EXPECT_FALSE(latest.has_value());
}

TEST(Px4BridgeTest, BridgeStateNames)
{
    EXPECT_STREQ(bridge_state_name(BridgeState::Disconnected), "Disconnected");
    EXPECT_STREQ(bridge_state_name(BridgeState::Connecting), "Connecting");
    EXPECT_STREQ(bridge_state_name(BridgeState::Connected), "Connected");
    EXPECT_STREQ(bridge_state_name(BridgeState::Listening), "Listening");
    EXPECT_STREQ(bridge_state_name(BridgeState::Receiving), "Receiving");
    EXPECT_STREQ(bridge_state_name(BridgeState::ShuttingDown), "ShuttingDown");
    EXPECT_STREQ(bridge_state_name(BridgeState::Stopped), "Stopped");
}

TEST(Px4BridgeTest, ShutdownFromDisconnected)
{
    Px4Bridge bridge;
    bridge.shutdown();   // Should be a no-op.
    EXPECT_EQ(bridge.state(), BridgeState::Disconnected);
}

TEST(Px4BridgeTest, MessageRateInitiallyZero)
{
    Px4Bridge bridge;
    EXPECT_DOUBLE_EQ(bridge.message_rate(), 0.0);
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

// ---------------------------------------------------------------------------
// MAVLink frame decoding (constructed frames)
// ---------------------------------------------------------------------------

namespace
{

uint16_t x25(const uint8_t* d, size_t n, uint8_t extra)
{
    uint16_t crc = 0xFFFF;
    auto     acc = [&](uint8_t b)
    {
        uint8_t t = static_cast<uint8_t>(b ^ (crc & 0xFF));
        t         = static_cast<uint8_t>(t ^ (t << 4));
        crc       = static_cast<uint16_t>((crc >> 8) ^ (t << 8) ^ (t << 3) ^ (t >> 4));
    };
    for (size_t i = 0; i < n; ++i)
        acc(d[i]);
    acc(extra);
    return crc;
}

// Build a v1 or v2 frame. For v2 trailing zero payload bytes are stripped,
// as real senders do (keeping at least one byte).
std::vector<uint8_t> make_frame(bool                 v2,
                                uint32_t             id,
                                uint8_t              crc_extra,
                                std::vector<uint8_t> payload)
{
    if (v2)
        while (payload.size() > 1 && payload.back() == 0)
            payload.pop_back();
    std::vector<uint8_t> f;
    f.push_back(v2 ? 0xFD : 0xFE);
    f.push_back(static_cast<uint8_t>(payload.size()));
    if (v2)
    {
        f.push_back(0);   // incompat
        f.push_back(0);   // compat
    }
    f.push_back(1);   // seq
    f.push_back(1);   // sysid
    f.push_back(1);   // compid
    f.push_back(static_cast<uint8_t>(id & 0xFF));
    if (v2)
    {
        f.push_back(static_cast<uint8_t>((id >> 8) & 0xFF));
        f.push_back(static_cast<uint8_t>((id >> 16) & 0xFF));
    }
    f.insert(f.end(), payload.begin(), payload.end());
    uint16_t crc = x25(f.data() + 1, f.size() - 1, crc_extra);
    f.push_back(static_cast<uint8_t>(crc & 0xFF));
    f.push_back(static_cast<uint8_t>(crc >> 8));
    return f;
}

template <typename T>
void put(std::vector<uint8_t>& p, size_t off, T v)
{
    // Payloads are pre-sized by the caller. Growing here made GCC 15 report a
    // false -Wstringop-overflow on vector::resize.
    if (p.size() < off + sizeof(T))
    {
        ADD_FAILURE() << "payload too small for offset " << off;
        return;
    }
    std::memcpy(p.data() + off, &v, sizeof(T));
}

double field(const TelemetryMessage& m, const std::string& name)
{
    for (const auto& f : m.fields)
        if (f.name == name)
            return f.value;
    ADD_FAILURE() << "missing field " << name;
    return std::nan("");
}

}   // namespace

TEST(MavlinkDecode, SysStatusOffsets)
{
    std::vector<uint8_t> p(31, 0);
    put<uint16_t>(p, 12, 450);     // load
    put<uint16_t>(p, 14, 12600);   // voltage_battery (mV)
    put<int16_t>(p, 16, 1550);     // current_battery (cA)
    put<int8_t>(p, 30, -1);        // battery_remaining unknown
    auto f = make_frame(false, 1, 124, p);

    TelemetryMessage   m;
    MavlinkFrameStatus st;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m, &st), f.size());
    EXPECT_EQ(st, MavlinkFrameStatus::Ok);
    EXPECT_EQ(m.name, "SYS_STATUS");
    EXPECT_DOUBLE_EQ(field(m, "load"), 450.0);
    EXPECT_NEAR(field(m, "voltage_battery"), 12.6, 1e-9);
    EXPECT_NEAR(field(m, "current_battery"), 15.5, 1e-9);
    EXPECT_DOUBLE_EQ(field(m, "battery_remaining"), -1.0);
}

TEST(MavlinkDecode, RcChannelsOffsets)
{
    std::vector<uint8_t> p(42, 0);
    put<uint32_t>(p, 0, 777);
    for (int i = 0; i < 18; ++i)
        put<uint16_t>(p, 4 + 2 * i, static_cast<uint16_t>(1000 + i));
    p[40]  = 16;    // chancount
    p[41]  = 200;   // rssi
    auto f = make_frame(true, 65, 118, p);

    TelemetryMessage m;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
    EXPECT_EQ(m.name, "RC_CHANNELS");
    EXPECT_DOUBLE_EQ(field(m, "time_boot_ms"), 777.0);
    for (int i = 0; i < 18; ++i)
        EXPECT_DOUBLE_EQ(field(m, "chan" + std::to_string(i + 1) + "_raw"), 1000.0 + i);
    EXPECT_DOUBLE_EQ(field(m, "chancount"), 16.0);
    EXPECT_DOUBLE_EQ(field(m, "rssi"), 200.0);
}

TEST(MavlinkDecode, ServoOutputRawOffsets)
{
    std::vector<uint8_t> p(21, 0);
    put<uint32_t>(p, 0, 123456);
    for (int i = 0; i < 8; ++i)
        put<uint16_t>(p, 4 + 2 * i, static_cast<uint16_t>(1100 + i));
    p[20]  = 3;   // port
    auto f = make_frame(false, 36, 222, p);

    TelemetryMessage m;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
    EXPECT_EQ(m.name, "SERVO_OUTPUT_RAW");
    EXPECT_DOUBLE_EQ(field(m, "time_usec"), 123456.0);
    for (int i = 0; i < 8; ++i)
        EXPECT_DOUBLE_EQ(field(m, "servo" + std::to_string(i + 1) + "_raw"), 1100.0 + i);
    EXPECT_DOUBLE_EQ(field(m, "port"), 3.0);
}

TEST(MavlinkDecode, V2TruncatedPayloadIsZeroExtended)
{
    std::vector<uint8_t> p(20, 0);
    put<float>(p, 0, 12.5f);   // airspeed; everything after is zero
    auto f = make_frame(true, 74, 20, p);
    ASSERT_LT(f.size(), 12u + 20u);   // payload was trimmed

    TelemetryMessage m;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), f.size());
    EXPECT_EQ(m.name, "VFR_HUD");
    EXPECT_FLOAT_EQ(static_cast<float>(field(m, "airspeed")), 12.5f);
    EXPECT_DOUBLE_EQ(field(m, "groundspeed"), 0.0);
    EXPECT_DOUBLE_EQ(field(m, "heading"), 0.0);
    EXPECT_DOUBLE_EQ(field(m, "throttle"), 0.0);
}

TEST(MavlinkDecode, BadCrcRejectedAndCounted)
{
    std::vector<uint8_t> p(20, 0);
    put<float>(p, 0, 3.0f);
    auto f = make_frame(false, 74, 20, p);
    f.back() ^= 0x55;

    TelemetryMessage   m;
    MavlinkFrameStatus st;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m, &st), 0u);
    EXPECT_EQ(st, MavlinkFrameStatus::BadCrc);

    Px4Bridge bridge;
    EXPECT_EQ(bridge.process_datagram(f.data(), f.size()), 0u);
    EXPECT_GE(bridge.crc_failures(), 1u);
    EXPECT_EQ(bridge.total_messages(), 0u);
    EXPECT_TRUE(bridge.channel_names().empty());
}

TEST(MavlinkDecode, WrongCrcExtraRejected)
{
    std::vector<uint8_t> p(20, 0);
    auto                 f = make_frame(false, 74, 21 /* wrong */, p);
    TelemetryMessage     m;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), 0u);
}

TEST(MavlinkDecode, BackToBackFramesWithStartByteInPayload)
{
    // First payload contains 0xFD / 0xFE bytes that must not start phantom frames.
    std::vector<uint8_t> p1(28, 0);
    put<uint32_t>(p1, 0, 0xFDFDFEFEu);
    put<float>(p1, 4, 1.0f);
    p1[27]  = 0xFD;
    auto f1 = make_frame(false, 30, 39, p1);   // v1 ATTITUDE
    auto f2 = make_frame(true, 30, 39, std::vector<uint8_t>(28, 0x01));

    std::vector<uint8_t> dgram = f1;
    dgram.insert(dgram.end(), f2.begin(), f2.end());

    Px4Bridge bridge;
    EXPECT_EQ(bridge.process_datagram(dgram.data(), dgram.size()), 2u);
    EXPECT_EQ(bridge.total_messages(), 2u);
    EXPECT_EQ(bridge.crc_failures(), 0u);
    auto names = bridge.channel_names();
    ASSERT_EQ(names.size(), 1u);
    EXPECT_EQ(names[0], "ATTITUDE");
    EXPECT_EQ(bridge.channel_snapshot("ATTITUDE").size(), 2u);
}

TEST(MavlinkDecode, UnknownIdCreatesNoChannel)
{
    auto f = make_frame(false, 200, 0, std::vector<uint8_t>(8, 0x11));

    Px4Bridge bridge;
    EXPECT_EQ(bridge.process_datagram(f.data(), f.size()), 1u);
    EXPECT_EQ(bridge.unknown_messages(), 1u);
    EXPECT_EQ(bridge.total_messages(), 0u);
    EXPECT_TRUE(bridge.channel_names().empty());
}

TEST(MavlinkDecode, SignedFrameLengthIncludesSignature)
{
    std::vector<uint8_t> p(9, 0);
    auto                 f = make_frame(true, 0, 50, p);   // HEARTBEAT, payload trimmed to 1
    // Rebuild with the signed flag: set incompat bit, recompute CRC, append 13 signature bytes.
    f[2]                      = 0x01;
    uint16_t crc              = x25(f.data() + 1, f.size() - 3, 50);
    f[f.size() - 2]           = static_cast<uint8_t>(crc & 0xFF);
    f[f.size() - 1]           = static_cast<uint8_t>(crc >> 8);
    const size_t unsigned_len = f.size();
    f.insert(f.end(), 13, 0xAA);

    TelemetryMessage m;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), unsigned_len + 13);

    // Unknown incompat bit: rejected.
    f[2] = 0x02;
    EXPECT_EQ(decode_mavlink_frame(f.data(), f.size(), m), 0u);
}
