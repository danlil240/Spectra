// Unit tests for Px4Bridge — state machine and channel management.
//
// Tests the bridge lifecycle, TelemetryChannel ring buffer, and state
// transitions.  No real network or MAVLink device needed.

#include <gtest/gtest.h>

#include "adapters/px4/mavlink/px4_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace spectra::px4;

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

// S7-26: a link lost for hours reads "4 h 41 min", not "16894 s".
TEST(Px4BridgeTest, FormatSilenceUsesMinutesAndHours)
{
    EXPECT_EQ(format_silence(0.0), "0 s");
    EXPECT_EQ(format_silence(3.4), "3 s");
    EXPECT_EQ(format_silence(119.0), "119 s");
    EXPECT_EQ(format_silence(125.0), "2 min");
    EXPECT_EQ(format_silence(3599.0), "59 min");
    EXPECT_EQ(format_silence(16894.0), "4 h 41 min");
    EXPECT_EQ(format_silence(-1.0), "0 s");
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
                                std::vector<uint8_t> payload,
                                uint8_t              seq    = 1,
                                uint8_t              sysid  = 1,
                                uint8_t              compid = 1)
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
    f.push_back(seq);
    f.push_back(sysid);
    f.push_back(compid);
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
    EXPECT_NEAR(field(m, "load"), 45.0, 1e-9);
    EXPECT_NEAR(field(m, "voltage_battery"), 12.6, 1e-9);
    EXPECT_NEAR(field(m, "current_battery"), 15.5, 1e-9);
    EXPECT_TRUE(std::isnan(field(m, "battery_remaining")));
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

// ---------------------------------------------------------------------------
// Live link: sequence tracking, time base, link state, history (injected clock)
// ---------------------------------------------------------------------------

namespace
{

// ATTITUDE (id 30, CRC_EXTRA 39) with a boot time and a roll value.
std::vector<uint8_t> attitude_frame(uint32_t time_boot_ms, float roll, uint8_t seq)
{
    std::vector<uint8_t> p(28, 0);
    put<uint32_t>(p, 0, time_boot_ms);
    put<float>(p, 4, roll);
    return make_frame(false, 30, 39, p, seq);
}

void feed(Px4Bridge& b, const std::vector<uint8_t>& f)
{
    b.process_datagram(f.data(), f.size());
}

}   // namespace

TEST(Px4BridgeLink, SequenceGapsCountAsLostPackets)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_listening();

    for (int seq : {0, 1, 2, 5})
        feed(bridge, attitude_frame(1000, 0.0f, static_cast<uint8_t>(seq)));

    EXPECT_EQ(bridge.packets_lost(), 2u);   // 3 and 4
    EXPECT_EQ(bridge.frames_received(), 4u);
    EXPECT_NEAR(bridge.loss_percent(), 100.0 * 2.0 / 6.0, 1e-9);
}

TEST(Px4BridgeLink, SequenceWrapIsNotLoss)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_listening();

    for (int seq : {254, 255, 0})
        feed(bridge, attitude_frame(1000, 0.0f, static_cast<uint8_t>(seq)));

    EXPECT_EQ(bridge.packets_lost(), 0u);
    EXPECT_DOUBLE_EQ(bridge.loss_percent(), 0.0);

    // A gap across the wrap still counts: 0 then 3 loses 1 and 2.
    feed(bridge, attitude_frame(1000, 0.0f, 3));
    EXPECT_EQ(bridge.packets_lost(), 2u);
}

// The packet counter of a rebooted vehicle starts at 0 again.
TEST(Px4BridgeLink, ARebootIsNotLoss)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_listening();

    for (int seq : {200, 201, 202})
        feed(bridge, attitude_frame(100000, 0.0f, static_cast<uint8_t>(seq)));
    now = 6.0;
    for (int seq : {0, 1})
        feed(bridge, attitude_frame(1000, 0.0f, static_cast<uint8_t>(seq)));
    EXPECT_EQ(bridge.packets_lost(), 0u);

    // A gap without a silence before it, and one far from 0, still count.
    feed(bridge, attitude_frame(1000, 0.0f, 4));
    EXPECT_EQ(bridge.packets_lost(), 2u);
    feed(bridge, attitude_frame(1000, 0.0f, 100));
    const uint64_t lost = bridge.packets_lost();
    now                 = 12.0;
    feed(bridge, attitude_frame(1000, 0.0f, 111));
    EXPECT_EQ(bridge.packets_lost(), lost + 10u);
}

TEST(Px4BridgeLink, SourcesAreTrackedSeparately)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });

    std::vector<uint8_t> p(28, 0);
    for (int seq : {10, 11, 12})
    {
        auto a = make_frame(false, 30, 39, p, static_cast<uint8_t>(seq), 1, 1);
        auto b = make_frame(false, 30, 39, p, static_cast<uint8_t>(seq + 100), 2, 1);
        feed(bridge, a);
        feed(bridge, b);
    }
    EXPECT_EQ(bridge.packets_lost(), 0u);
}

TEST(Px4BridgeLink, NoFramesForThreeSecondsIsLinkLostAndRateZero)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_listening();
    EXPECT_EQ(bridge.state(), BridgeState::Listening);

    for (uint8_t seq = 0; seq < 10; ++seq)
        feed(bridge, attitude_frame(1000 + seq, 0.0f, seq));
    EXPECT_EQ(bridge.state(), BridgeState::Receiving);

    now = 1.0;
    bridge.tick();
    EXPECT_NEAR(bridge.message_rate(), 10.0, 1e-9);
    EXPECT_EQ(bridge.state(), BridgeState::Receiving);

    now = 2.9;
    bridge.tick();
    EXPECT_EQ(bridge.state(), BridgeState::Receiving);

    now = 3.1;   // 3.1 s after the last frame
    bridge.tick();
    EXPECT_EQ(bridge.state(), BridgeState::LinkLost);
    EXPECT_DOUBLE_EQ(bridge.message_rate(), 0.0);
    EXPECT_TRUE(bridge.is_connected());
    EXPECT_FALSE(bridge.is_receiving());

    // The next frame brings the link back.
    feed(bridge, attitude_frame(5000, 0.0f, 10));
    EXPECT_EQ(bridge.state(), BridgeState::Receiving);
    EXPECT_STREQ(bridge_state_name(BridgeState::LinkLost), "LinkLost");
}

TEST(Px4BridgeLink, TimeBaseStartsNearZeroAndDoesNotShift)
{
    double    now = 50.0;   // the clock does not start at 0
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });   // origin = 50
    bridge.begin_listening();

    // The vehicle booted long ago; receive time jitters against its own stamps.
    for (uint32_t i = 0; i < 2500; ++i)
    {
        now = 50.0 + 0.001 * i + ((i % 7) * 1e-4);
        feed(bridge, attitude_frame(7200000 + i, static_cast<float>(i), static_cast<uint8_t>(i)));
    }

    const auto snap = bridge.channel_snapshot("ATTITUDE");
    ASSERT_EQ(snap.size(), 1000u);   // the ring holds 1000 until tick() resizes it
    for (size_t k = 0; k < snap.size(); ++k)
    {
        const double i = static_cast<double>(1500 + k);
        // X follows the vehicle's own time exactly, shifted by the offset of the
        // very first message (which arrived at origin + 0).
        EXPECT_NEAR(snap[k].time_s, 0.001 * i, 1e-6);
    }
}

TEST(Px4BridgeLink, ReconnectKeepsTimeContinuous)
{
    double    now = 100.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_session();   // first connection takes the origin (100)
    bridge.begin_listening();

    now = 110.0;
    feed(bridge, attitude_frame(5000, 0.0f, 1));
    const auto before = bridge.channel_latest("ATTITUDE");
    ASSERT_TRUE(before.has_value());
    EXPECT_NEAR(before->time_s, 10.0, 1e-9);

    // Disconnect, reconnect later; the vehicle rebooted (its clock restarted).
    now = 130.0;
    bridge.begin_session();
    bridge.begin_listening();
    now = 131.0;
    feed(bridge, attitude_frame(200, 1.0f, 1));
    const auto after = bridge.channel_latest("ATTITUDE");
    ASSERT_TRUE(after.has_value());
    EXPECT_NEAR(after->time_s, 31.0, 1e-9);   // continues, does not restart near 0
    EXPECT_GT(after->time_s, before->time_s);
}

TEST(Px4BridgeLink, MessagesWithoutTimeUseReceiveTimeSinceOrigin)
{
    double    now = 10.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });

    // HEARTBEAT (id 0, CRC_EXTRA 50) has no time field.
    std::vector<uint8_t> p(9, 0);
    now    = 12.5;
    auto f = make_frame(false, 0, 50, p);
    feed(bridge, f);

    const auto latest = bridge.channel_latest("HEARTBEAT");
    ASSERT_TRUE(latest.has_value());
    EXPECT_NEAR(latest->time_s, 2.5, 1e-9);
}

TEST(Px4BridgeLink, ChannelKeepsRateTimesWindowMessages)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_listening();
    bridge.set_history_window(60.0);

    // 1 kHz for one second fills the default 1000-message ring...
    for (uint32_t i = 0; i < 1000; ++i)
    {
        now = 0.001 * i;
        feed(bridge, attitude_frame(i, 0.0f, static_cast<uint8_t>(i)));
    }
    now = 1.0;
    bridge.tick();   // ...and measures the rate, so the ring grows to 1000 x 60

    for (uint32_t i = 1000; i < 6000; ++i)
        feed(bridge, attitude_frame(i, 0.0f, static_cast<uint8_t>(i)));
    EXPECT_EQ(bridge.channel_snapshot("ATTITUDE").size(), 6000u);

    // A long window asks for more than the hard cap of 100,000 messages.
    now = 2.0;
    bridge.set_history_window(600.0);
    bridge.tick();
    const auto frame = attitude_frame(7000, 0.0f, 0);
    for (int i = 0; i < 110000; ++i)
        feed(bridge, frame);
    uint64_t                      cursor = 0;
    std::vector<TelemetryMessage> all;
    bridge.channel_read_since("ATTITUDE", cursor, all);
    EXPECT_EQ(all.size(), Px4Bridge::kMaxChannelCapacity);
}

TEST(Px4BridgeLink, ReadSinceDeliversEachMessageOnce)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });

    uint64_t                      cursor = 0;
    std::vector<TelemetryMessage> out;
    EXPECT_EQ(bridge.channel_read_since("ATTITUDE", cursor, out), 0u);   // no channel yet

    for (uint32_t i = 0; i < 3; ++i)
        feed(bridge, attitude_frame(100 + i, static_cast<float>(i), static_cast<uint8_t>(i)));
    EXPECT_EQ(bridge.channel_read_since("ATTITUDE", cursor, out), 3u);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_EQ(cursor, 3u);

    out.clear();
    EXPECT_EQ(bridge.channel_read_since("ATTITUDE", cursor, out), 0u);   // nothing new

    for (uint32_t i = 3; i < 5; ++i)
        feed(bridge, attitude_frame(100 + i, static_cast<float>(i), static_cast<uint8_t>(i)));
    EXPECT_EQ(bridge.channel_read_since("ATTITUDE", cursor, out), 2u);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_DOUBLE_EQ(out[0].fields[1].value, 3.0);
    EXPECT_DOUBLE_EQ(out[1].fields[1].value, 4.0);
}

TEST(TelemetryChannelTest, ReadSinceSkipsOverwrittenAndResizeKeepsNewest)
{
    TelemetryChannel ch;
    ch.capacity = 4;
    for (int i = 0; i < 10; ++i)
    {
        TelemetryMessage m;
        m.name         = "M";
        m.timestamp_us = static_cast<uint64_t>(i);
        ch.push(m);
    }

    uint64_t                      cursor = 2;   // 2..5 were overwritten already
    std::vector<TelemetryMessage> out;
    EXPECT_EQ(ch.read_since(cursor, out), 4u);
    ASSERT_EQ(out.size(), 4u);
    EXPECT_EQ(out.front().timestamp_us, 6u);
    EXPECT_EQ(out.back().timestamp_us, 9u);

    ch.set_capacity(2);   // keeps the newest two
    auto snap = ch.snapshot();
    ASSERT_EQ(snap.size(), 2u);
    EXPECT_EQ(snap[0].timestamp_us, 8u);
    EXPECT_EQ(snap[1].timestamp_us, 9u);

    TelemetryMessage m;
    m.name         = "M";
    m.timestamp_us = 10;
    ch.push(m);   // wraps over the oldest
    snap = ch.snapshot();
    ASSERT_EQ(snap.size(), 2u);
    EXPECT_EQ(snap[0].timestamp_us, 9u);
    EXPECT_EQ(snap[1].timestamp_us, 10u);

    ch.set_capacity(5);   // grows, order kept
    ch.push(m);
    snap = ch.snapshot();
    ASSERT_EQ(snap.size(), 3u);
    EXPECT_EQ(snap[0].timestamp_us, 9u);
}

// ---------------------------------------------------------------------------
// Several vehicles and components on one link
// ---------------------------------------------------------------------------

namespace
{

std::vector<uint8_t> attitude_of(uint8_t  sysid,
                                 uint8_t  compid,
                                 float    roll,
                                 uint8_t  seq          = 1,
                                 uint32_t time_boot_ms = 1000)
{
    std::vector<uint8_t> p(28, 0);
    put<uint32_t>(p, 0, time_boot_ms);
    put<float>(p, 4, roll);
    return make_frame(true, 30, 39, p, seq, sysid, compid);
}

std::vector<uint8_t> heartbeat_of(uint8_t sysid, uint8_t compid)
{
    std::vector<uint8_t> p(9, 0);
    p[8] = 3;
    return make_frame(true, 0, 50, p, 1, sysid, compid);
}

double latest_roll(const Px4Bridge& b, const std::string& channel)
{
    const auto m = b.channel_latest(channel);
    if (!m)
    {
        ADD_FAILURE() << "no channel " << channel;
        return std::nan("");
    }
    return field(*m, "roll");
}

using Names = std::vector<std::string>;

}   // namespace

TEST(Px4BridgeSources, TwoVehiclesHaveTheirOwnChannels)
{
    Px4Bridge bridge;
    bridge.begin_session();
    feed(bridge, attitude_of(1, 1, 0.25f));
    EXPECT_EQ(bridge.channel_names(), Names{"ATTITUDE"});

    feed(bridge, attitude_of(2, 1, 0.5f));
    feed(bridge, attitude_of(2, 1, 0.75f, 2));
    EXPECT_EQ(bridge.channel_names(), (Names{"ATTITUDE@1:1", "ATTITUDE@2:1"}));
    EXPECT_EQ(bridge.channel_snapshot("ATTITUDE@1:1").size(), 1u);
    EXPECT_EQ(bridge.channel_snapshot("ATTITUDE@2:1").size(), 2u);
    EXPECT_DOUBLE_EQ(latest_roll(bridge, "ATTITUDE@2:1"), 0.75);

    // A plot made when there was one vehicle goes on showing that one.
    EXPECT_DOUBLE_EQ(latest_roll(bridge, "ATTITUDE"), 0.25);

    const auto infos = bridge.channel_infos();
    ASSERT_EQ(infos.size(), 2u);
    EXPECT_EQ(infos[1].name, "ATTITUDE@2:1");
    EXPECT_EQ(infos[1].message, "ATTITUDE");
    EXPECT_EQ(infos[1].sysid, 2);
    EXPECT_EQ(infos[1].count, 2u);

    for (const char* bad : {"ATTITUDE@3:1", "ATTITUDE@1", "ATTITUDE@1:", "ATTITUDE@1:1x", "@1:1"})
        EXPECT_FALSE(bridge.channel_latest(bad).has_value()) << bad;
}

TEST(Px4BridgeSources, AutopilotHasThePlainNameWhoeverComesFirst)
{
    Px4Bridge bridge;
    bridge.begin_session();
    feed(bridge, heartbeat_of(255, 190));   // a ground station on the same network
    feed(bridge, heartbeat_of(1, 1));
    feed(bridge, heartbeat_of(1, 154));   // the gimbal
    const auto m = bridge.channel_latest("HEARTBEAT");
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->sysid, 1);
    EXPECT_EQ(m->compid, 1);
}

// A layout saved with one vehicle works with another one, and after
// reconnecting to a vehicle of another id.
TEST(Px4BridgeSources, PlainNameFollowsTheVehicleAcrossConnections)
{
    Px4Bridge bridge;
    bridge.begin_session();
    feed(bridge, attitude_of(1, 1, 0.25f));
    uint64_t                      cursor = 0;
    std::vector<TelemetryMessage> got;
    EXPECT_EQ(bridge.channel_read_since("ATTITUDE", cursor, got), 1u);

    bridge.begin_session();
    feed(bridge, attitude_of(7, 1, 0.5f));
    EXPECT_EQ(bridge.channel_names(), Names{"ATTITUDE"});
    EXPECT_DOUBLE_EQ(latest_roll(bridge, "ATTITUDE"), 0.5);

    // A reader goes on with what the new one sends from now on.
    EXPECT_EQ(bridge.channel_read_since("ATTITUDE", cursor, got), 0u);
    feed(bridge, attitude_of(7, 1, 0.75f, 2));
    got.clear();
    ASSERT_EQ(bridge.channel_read_since("ATTITUDE", cursor, got), 1u);
    EXPECT_EQ(got[0].sysid, 7);

    // The first vehicle comes back and gets its name back.
    bridge.begin_session();
    feed(bridge, attitude_of(7, 1, 0.5f));
    feed(bridge, attitude_of(1, 1, 1.0f));
    EXPECT_DOUBLE_EQ(latest_roll(bridge, "ATTITUDE"), 1.0);
    EXPECT_EQ(bridge.channel_names(), (Names{"ATTITUDE@1:1", "ATTITUDE@7:1"}));
}

// Two batteries take turns in one message.  Each has a channel of its own.
TEST(Px4BridgeSources, EachBatteryHasItsOwnChannel)
{
    const auto battery = [](uint8_t id, uint16_t millivolt)
    {
        std::vector<uint8_t> p(36, 0);
        put<uint16_t>(p, 10, millivolt);
        p[32] = id;
        return make_frame(true, 147, 154, p);
    };
    const auto voltage = [](const Px4Bridge& b, const std::string& channel)
    {
        const auto m = b.channel_latest(channel);
        return m ? field(*m, "voltages[0]") : -1.0;
    };
    Px4Bridge bridge;
    bridge.begin_session();
    feed(bridge, battery(1, 11000));
    EXPECT_EQ(bridge.channel_names(), Names{"BATTERY_STATUS"});

    feed(bridge, battery(0, 12000));
    feed(bridge, battery(10, 5000));
    feed(bridge, battery(1, 11500));
    const auto infos = bridge.channel_infos();
    ASSERT_EQ(infos.size(), 3u);
    EXPECT_EQ(infos[0].name, "BATTERY_STATUS/0");
    EXPECT_EQ(infos[1].name, "BATTERY_STATUS/1");
    EXPECT_EQ(infos[2].name, "BATTERY_STATUS/10");
    EXPECT_EQ(infos[1].message, "BATTERY_STATUS");
    EXPECT_EQ(infos[1].instance, "1");
    EXPECT_EQ(infos[1].count, 2u);
    EXPECT_DOUBLE_EQ(voltage(bridge, "BATTERY_STATUS/0"), 12.0);
    EXPECT_DOUBLE_EQ(voltage(bridge, "BATTERY_STATUS/1"), 11.5);
    EXPECT_DOUBLE_EQ(voltage(bridge, "BATTERY_STATUS/1@1:1"), 11.5);

    // The name without a number means the first battery, whichever came first.
    EXPECT_DOUBLE_EQ(voltage(bridge, "BATTERY_STATUS"), 12.0);
    EXPECT_DOUBLE_EQ(voltage(bridge, "BATTERY_STATUS@1:1"), 12.0);
    for (const char* bad : {"BATTERY_STATUS/2", "BATTERY_STATUS/1@2:1", "BATTERY_STATUS/1@1"})
        EXPECT_FALSE(bridge.channel_latest(bad).has_value()) << bad;
}

namespace
{

std::vector<uint8_t> named_value(const std::string& name, float value, uint32_t time_boot_ms = 1000)
{
    std::vector<uint8_t> p(18, 0);
    put<uint32_t>(p, 0, time_boot_ms);
    put<float>(p, 4, value);
    std::copy_n(name.begin(), std::min<size_t>(name.size(), 10), p.begin() + 8);
    return make_frame(true, 251, 170, p);
}

}   // namespace

TEST(Px4BridgeSources, NamedValuesAreToldApartByName)
{
    Px4Bridge bridge;
    bridge.begin_session();
    feed(bridge, named_value("alpha", 1.0f));
    EXPECT_EQ(bridge.channel_names(), Names{"NAMED_VALUE_FLOAT/alpha"});
    feed(bridge, named_value("beta", 5.0f));
    feed(bridge, named_value("a/b@1", 7.0f));   // these signs separate the parts of a name
    EXPECT_EQ(
        bridge.channel_names(),
        (Names{"NAMED_VALUE_FLOAT/a_b_1", "NAMED_VALUE_FLOAT/alpha", "NAMED_VALUE_FLOAT/beta"}));
    EXPECT_DOUBLE_EQ(field(*bridge.channel_latest("NAMED_VALUE_FLOAT/alpha"), "value"), 1.0);
    EXPECT_DOUBLE_EQ(field(*bridge.channel_latest("NAMED_VALUE_FLOAT/beta"), "value"), 5.0);
}

TEST(Px4BridgeSources, NewNamesAllTheTimeDoNotFillTheMemory)
{
    Px4Bridge bridge;
    bridge.begin_session();
    for (int i = 0; i < 1000; ++i)
        feed(bridge, named_value("v" + std::to_string(i), 1.0f));
    EXPECT_LT(bridge.channel_names().size(), 300u);
    EXPECT_DOUBLE_EQ(field(*bridge.channel_latest("NAMED_VALUE_FLOAT/v0"), "value"), 1.0);
    EXPECT_FALSE(bridge.channel_latest("NAMED_VALUE_FLOAT/v999").has_value());
}

TEST(Px4BridgeSources, VehiclesWithDifferentBootTimesShareTheTimeAxis)
{
    double    now = 100.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_session();
    now = 101.0;
    feed(bridge, attitude_of(1, 1, 0.0f, 1, 5000));
    feed(bridge, attitude_of(2, 1, 0.0f, 1, 9000000));
    EXPECT_NEAR(bridge.channel_latest("ATTITUDE@1:1")->time_s, 1.0, 1e-9);
    EXPECT_NEAR(bridge.channel_latest("ATTITUDE@2:1")->time_s, 1.0, 1e-9);
}

TEST(Px4BridgeSources, RatePerChannel)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_session();
    bridge.begin_listening();
    for (int i = 0; i <= 300; ++i)   // 3 s: vehicle 1 at 100 Hz, vehicle 2 at 10 Hz
    {
        now = 0.01 * i;
        feed(bridge, attitude_of(1, 1, 0.0f, static_cast<uint8_t>(i)));
        if (i % 10 == 0)
            feed(bridge, attitude_of(2, 1, 0.0f, static_cast<uint8_t>(i / 10)));
        bridge.tick();
    }
    auto infos = bridge.channel_infos();
    ASSERT_EQ(infos.size(), 2u);
    EXPECT_NEAR(infos[0].rate_hz, 100.0, 2.0);
    EXPECT_NEAR(infos[1].rate_hz, 10.0, 1.0);

    now += Px4Bridge::kLinkTimeoutS;
    bridge.tick();
    EXPECT_EQ(bridge.channel_infos()[0].rate_hz, 0.0);
}

// When a lost link comes back, the rate counts the new messages only, not all since the
// start.
TEST(Px4BridgeSources, TheRateStartsAfreshAfterALostLink)
{
    double    now = 0.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_session();
    bridge.begin_listening();
    const auto run = [&](double from, double seconds, double& highest_channel, double& highest)
    {
        for (int i = 0; i < static_cast<int>(seconds * 50.0); ++i)
        {
            now = from + 0.02 * i;
            feed(bridge, attitude_of(1, 1, 0.0f, static_cast<uint8_t>(i)));
            bridge.tick();
            highest_channel = std::max(highest_channel, bridge.channel_infos().at(0).rate_hz);
            highest         = std::max(highest, bridge.message_rate());
        }
    };
    double channel = 0.0;
    double total   = 0.0;
    run(0.0, 20.0, channel, total);
    EXPECT_NEAR(bridge.channel_infos().at(0).rate_hz, 50.0, 1.0);

    for (int i = 0; i < 100; ++i)   // 10 s of silence
    {
        now += 0.1;
        bridge.tick();
    }
    ASSERT_EQ(bridge.state(), BridgeState::LinkLost);
    EXPECT_EQ(bridge.channel_infos().at(0).rate_hz, 0.0);

    channel = total = 0.0;
    run(now, 3.0, channel, total);
    EXPECT_LT(channel, 60.0);
    EXPECT_LT(total, 60.0);
    EXPECT_NEAR(bridge.channel_infos().at(0).rate_hz, 50.0, 2.0);
}

TEST(Px4BridgeSources, ALostLinkSaysHowLongItIsSilent)
{
    double    now = 10.0;
    Px4Bridge bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_session();
    bridge.begin_listening();
    feed(bridge, attitude_of(1, 1, 0.0f, 0));
    EXPECT_DOUBLE_EQ(bridge.silent_s(), 0.0);

    now += 42.0;
    bridge.tick();
    EXPECT_EQ(bridge.state(), BridgeState::LinkLost);
    EXPECT_DOUBLE_EQ(bridge.silent_s(), 42.0);

    feed(bridge, attitude_of(1, 1, 0.0f, 1));
    EXPECT_EQ(bridge.state(), BridgeState::Receiving);
    EXPECT_DOUBLE_EQ(bridge.silent_s(), 0.0);
}

// Frames that arrive in pieces of any size, with noise between them.
TEST(Px4BridgeStream, EverySplitGivesTheSameFrames)
{
    std::vector<uint8_t> bytes;
    for (uint8_t i = 0; i < 4; ++i)
    {
        const auto f = attitude_of(1, 1, 0.25f * static_cast<float>(i), i, 1000u + i);
        bytes.insert(bytes.end(), {0x00, 0x55});
        bytes.insert(bytes.end(), f.begin(), f.end());
    }
    for (size_t piece = 1; piece <= bytes.size(); ++piece)
    {
        Px4Bridge bridge;
        size_t    frames = 0;
        for (size_t at = 0; at < bytes.size(); at += piece)
            frames +=
                bridge.process_stream(bytes.data() + at, (std::min)(piece, bytes.size() - at));
        EXPECT_EQ(frames, 4u) << "pieces of " << piece;
        EXPECT_EQ(bridge.total_messages(), 4u);
        EXPECT_EQ(bridge.packets_lost(), 0u);
    }
}

// ---------------------------------------------------------------------------
// Time stamps: repeated, late, wrapped, restarted
// ---------------------------------------------------------------------------

namespace
{

std::vector<uint8_t> altitude_frame(double boot_s)   // 64-bit microseconds
{
    std::vector<uint8_t> p(32, 0);
    put<uint64_t>(p, 0, static_cast<uint64_t>(std::llround(boot_s * 1e6)));
    put<float>(p, 8, 1.0f);
    return make_frame(true, 141, 47, p);
}

std::vector<uint8_t> servo_frame(double boot_s)   // the low 32 bits of the microseconds
{
    std::vector<uint8_t> p(37, 0);
    put<uint32_t>(p, 0, static_cast<uint32_t>(std::llround(boot_s * 1e6)));
    p[20] = 1;
    return make_frame(true, 36, 222, p);
}

std::vector<uint8_t> home_frame(double set_at_s)   // stamped with the time home was set
{
    std::vector<uint8_t> p(60, 0);
    put<uint64_t>(p, 52, static_cast<uint64_t>(std::llround(set_at_s * 1e6)));
    return make_frame(true, 242, 104, p);
}

double latest_time(const Px4Bridge& b, const std::string& channel)
{
    const auto m = b.channel_latest(channel);
    if (!m)
    {
        ADD_FAILURE() << "no channel " << channel;
        return std::nan("");
    }
    return m->time_s;
}

// A bridge on a clock the test sets; `now` is also the session time.
struct ClockedBridge
{
    double    now = 0.0;
    Px4Bridge bridge;
    ClockedBridge()
    {
        bridge.set_clock([this]() { return now; });
        bridge.begin_session();
        bridge.begin_listening();
    }
};

}   // namespace

TEST(Px4BridgeTime, ARepeatedOldHomePositionMovesNoOtherMessage)
{
    ClockedBridge c;
    // Connected 100 s after boot; home is set 30 s later and repeated every 2 s.
    for (int i = 0; i <= 1300; ++i)
    {
        c.now = 0.1 * i;
        feed(c.bridge, altitude_frame(100.0 + c.now));
        if (i >= 300 && i % 20 == 0)
        {
            feed(c.bridge, home_frame(130.0));
            ASSERT_NEAR(latest_time(c.bridge, "HOME_POSITION"), c.now, 1e-6);
        }
        ASSERT_NEAR(latest_time(c.bridge, "ALTITUDE"), c.now, 1e-6);
    }
}

TEST(Px4BridgeTime, AnOldHomePositionThatComesFirstSetsNoOffset)
{
    ClockedBridge c;
    c.now = 1.0;
    feed(c.bridge, home_frame(80.0));   // home was set 20 s ago
    feed(c.bridge, altitude_frame(100.0));
    EXPECT_NEAR(latest_time(c.bridge, "ALTITUDE"), 1.0, 1e-6);
}

TEST(Px4BridgeTime, MicrosecondsOf32BitsWrapWithoutAJump)
{
    // Uptime 4200 s to 4400 s; the 32-bit stamp starts again at 4294.97 s.
    for (const bool servo_first : {false, true})
    {
        ClockedBridge c;
        for (int i = 0; i <= 1000; ++i)
        {
            c.now = 0.2 * i;
            if (servo_first)
                feed(c.bridge, servo_frame(4200.0 + c.now));
            feed(c.bridge, altitude_frame(4200.0 + c.now));
            if (!servo_first)
                feed(c.bridge, servo_frame(4200.0 + c.now));
            ASSERT_NEAR(latest_time(c.bridge, "ALTITUDE"), c.now, 1e-6);
            ASSERT_NEAR(latest_time(c.bridge, "SERVO_OUTPUT_RAW"), c.now, 1e-6);
        }
    }
}

TEST(Px4BridgeTime, ASessionThatStartsAfterTheWrapHasOneTimeBase)
{
    ClockedBridge c;
    for (int i = 0; i <= 50; ++i)
    {
        c.now = 0.2 * i;
        feed(c.bridge, altitude_frame(9000.0 + c.now));
        // Sent late the first time: the offset is still that of the source.
        feed(c.bridge, servo_frame(9000.0 + c.now - (i == 0 ? 0.5 : 0.0)));
    }
    EXPECT_NEAR(latest_time(c.bridge, "SERVO_OUTPUT_RAW"), c.now, 1e-6);
}

TEST(Px4BridgeTime, AWrapDuringALinkOutageGoesOn)
{
    ClockedBridge c;
    feed(c.bridge, altitude_frame(4200.0));
    feed(c.bridge, servo_frame(4200.0));
    c.now = 200.0;   // 200 s without the link
    feed(c.bridge, servo_frame(4400.0));
    EXPECT_NEAR(latest_time(c.bridge, "SERVO_OUTPUT_RAW"), 200.0, 1e-6);
    feed(c.bridge, altitude_frame(4400.0));
    EXPECT_NEAR(latest_time(c.bridge, "ALTITUDE"), 200.0, 1e-6);
}

TEST(Px4BridgeTime, ALateDatagramChangesNothingForTheNextOnes)
{
    ClockedBridge c;
    for (int i = 0; i <= 100; ++i)
    {
        c.now = 0.1 * i;
        feed(c.bridge, altitude_frame(500.0 + c.now));
        if (i == 50)
        {
            feed(c.bridge, altitude_frame(503.0));   // 2 s late: keeps its own time
            EXPECT_NEAR(latest_time(c.bridge, "ALTITUDE"), 3.0, 1e-6);
        }
        else
            ASSERT_NEAR(latest_time(c.bridge, "ALTITUDE"), c.now, 1e-6);
    }
}

TEST(Px4BridgeTime, ARebootStartsAgainAtNow)
{
    // Rebooted after 1000 s and, close to the wrap of the 32-bit stamp, 4100 s.
    for (const double uptime : {1000.0, 4100.0})
    {
        ClockedBridge c;
        for (int i = 0; i <= 100; ++i)
        {
            c.now = 0.1 * i;
            feed(c.bridge, altitude_frame(uptime + c.now));
            feed(c.bridge, servo_frame(uptime + c.now));
        }
        // 20 s later it is back, 5 s after its boot.
        double last = 0.0;
        for (int i = 0; i <= 100; ++i)
        {
            c.now = 30.0 + 0.1 * i;
            for (const auto& f : {servo_frame(5.0 + 0.1 * i), altitude_frame(5.0 + 0.1 * i)})
                feed(c.bridge, f);
            if (i == 0)
                continue;   // one old stamp may be a late datagram
            ASSERT_NEAR(latest_time(c.bridge, "SERVO_OUTPUT_RAW"), c.now, 0.11);
            ASSERT_NEAR(latest_time(c.bridge, "ALTITUDE"), c.now, 0.11);
            ASSERT_GT(latest_time(c.bridge, "ALTITUDE"), last);
            last = latest_time(c.bridge, "ALTITUDE");
        }
    }
}
