// Unit tests for build_px4_timeline(): flight-mode spans and events of a ULog.

#include <gtest/gtest.h>

#include "px4_timeline.hpp"
#include "ulog_reader.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace spectra::adapters::px4;

namespace
{

class TimelineLog
{
   public:
    TimelineLog()
    {
        static constexpr uint8_t magic[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35, 1};
        buf_.insert(buf_.end(), std::begin(magic), std::end(magic));
        const uint64_t zero = 1000;
        uint8_t        bytes[8];
        std::memcpy(bytes, &zero, 8);
        buf_.insert(buf_.end(), bytes, bytes + 8);
    }

    void format(const std::string& content) { add('F', content.data(), content.size()); }

    void subscribe(uint16_t msg_id, const std::string& name)
    {
        std::string p(3, '\0');
        std::memcpy(&p[1], &msg_id, 2);
        p += name;
        add('A', p.data(), p.size());
    }

    void status(uint64_t t_us, uint8_t nav, uint8_t arming, bool failsafe)
    {
        char f[3] = {static_cast<char>(nav), static_cast<char>(arming), failsafe ? '\1' : '\0'};
        data(1, t_us, f, sizeof(f));
    }

    // vehicle_gps_position (msg id 3): UTC time and fix type.
    void gps(uint64_t t_us, uint64_t utc_us, uint8_t fix)
    {
        char f[9];
        std::memcpy(f, &utc_us, 8);
        f[8] = static_cast<char>(fix);
        data(3, t_us, f, sizeof(f));
    }

    void other(uint64_t t_us)
    {
        const float v = 1.0f;
        char        f[sizeof(float)];
        std::memcpy(f, &v, sizeof(v));
        data(2, t_us, f, sizeof(f));
    }

    // Changed float parameter, stamped with the last data time.
    void parameter(const std::string& name, float value)
    {
        const std::string key = "float " + name;
        std::string       p(1 + key.size() + sizeof(float), '\0');
        p[0] = static_cast<char>(key.size());
        std::memcpy(&p[1], key.data(), key.size());
        std::memcpy(&p[1 + key.size()], &value, sizeof(float));
        add('P', p.data(), p.size());
    }

    void dropout(uint16_t ms)
    {
        char p[2];
        std::memcpy(p, &ms, 2);
        add('O', p, sizeof(p));
    }

    void message(char level, uint64_t t_us, const std::string& text)
    {
        std::string p(9 + text.size(), '\0');
        p[0] = level;
        std::memcpy(&p[1], &t_us, 8);
        std::memcpy(&p[9], text.data(), text.size());
        add('L', p.data(), p.size());
    }

    std::string write(const std::string& name) const
    {
        const std::string path =
            (std::filesystem::temp_directory_path() / ("spectra_px4_timeline_" + name + ".ulg"))
                .string();
        std::ofstream ofs(path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(buf_.data()),
                  static_cast<std::streamsize>(buf_.size()));
        return path;
    }

   private:
    void data(uint16_t msg_id, uint64_t t_us, const char* fields, size_t n)
    {
        std::string p(10 + n, '\0');
        std::memcpy(&p[0], &msg_id, 2);
        std::memcpy(&p[2], &t_us, 8);
        std::memcpy(&p[10], fields, n);
        add('D', p.data(), p.size());
    }

    void add(uint8_t type, const char* payload, size_t len)
    {
        const uint16_t n = static_cast<uint16_t>(len);
        uint8_t        hdr[3];
        std::memcpy(hdr, &n, 2);
        hdr[2] = type;
        buf_.insert(buf_.end(), hdr, hdr + 3);
        buf_.insert(buf_.end(), payload, payload + len);
    }

    std::vector<uint8_t> buf_;
};

void define_topics(TimelineLog& log)
{
    log.format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    log.format("sensor_x:uint64_t timestamp;float x");
    log.subscribe(1, "vehicle_status");
    log.subscribe(2, "sensor_x");
}

const Px4Event* find_event(const Px4Timeline& tl, Px4EventKind kind)
{
    for (const Px4Event& e : tl.events)
        if (e.kind == kind)
            return &e;
    return nullptr;
}

const Px4Timeline& timeline_of(const std::string& path, ULogReader& reader, Px4Timeline& out)
{
    EXPECT_TRUE(reader.open(path));
    out = build_px4_timeline(reader);
    return out;
}

}   // namespace

TEST(Px4TimelineTest, ModeSpansMergeAndTheLastOneEndsAtTheLogEnd)
{
    TimelineLog log;
    define_topics(log);
    log.status(1000000, 0, 1, false);
    log.status(2000000, 2, 1, false);
    log.status(3000000, 2, 1, false);
    log.status(4000000, 2, 1, false);
    log.status(5000000, 4, 1, false);
    log.status(6000000, 4, 1, false);
    log.other(9000000);   // the log runs on after the last status sample

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("spans"), reader, tl);

    ASSERT_EQ(tl.spans.size(), 3u);
    EXPECT_NEAR(tl.spans[0].t0, 1.0, 1e-9);
    EXPECT_NEAR(tl.spans[0].t1, 2.0, 1e-9);
    EXPECT_EQ(tl.spans[0].name, "Manual");
    EXPECT_NEAR(tl.spans[1].t0, 2.0, 1e-9);
    EXPECT_NEAR(tl.spans[1].t1, 5.0, 1e-9);
    EXPECT_EQ(tl.spans[1].nav_state, 2);
    EXPECT_EQ(tl.spans[1].name, "Position");
    EXPECT_NEAR(tl.spans[2].t0, 5.0, 1e-9);
    EXPECT_NEAR(tl.spans[2].t1, 9.0, 1e-9);
    EXPECT_EQ(tl.spans[2].name, "Hold");
}

TEST(Px4TimelineTest, UnknownNavStateGetsTheFallbackName)
{
    TimelineLog log;
    define_topics(log);
    log.status(1000000, 99, 1, false);
    log.status(2000000, 7, 1, false);   // a gap in the PX4 table

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("unknown"), reader, tl);

    ASSERT_EQ(tl.spans.size(), 2u);
    EXPECT_EQ(tl.spans[0].name, "mode 99");
    EXPECT_EQ(tl.spans[1].name, "mode 7");
    EXPECT_EQ(px4_nav_state_name(2), "Position");
    EXPECT_EQ(px4_nav_state_name(-1), "mode -1");
}

TEST(Px4TimelineTest, ArmingFailsafeParameterDropoutAndWarningEvents)
{
    TimelineLog log;
    define_topics(log);
    log.status(1000000, 0, 1, false);
    log.status(3000000, 2, 2, false);   // armed
    log.parameter("MC_ROLL_P", 1.5f);   // stamped with t = 3 s
    log.status(4000000, 2, 2, true);    // failsafe on
    log.status(5000000, 2, 2, true);
    log.dropout(250);                   // stamped with t = 5 s
    log.status(6000000, 2, 1, false);   // disarmed, failsafe off
    log.message('4', 4500000, "low battery");
    log.message('6', 4600000, "just info");
    log.message('3', 6500000, "bad thing");

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("events"), reader, tl);

    const Px4Event* armed = find_event(tl, Px4EventKind::Armed);
    ASSERT_NE(armed, nullptr);
    EXPECT_NEAR(armed->t, 3.0, 1e-9);
    const Px4Event* fs_on = find_event(tl, Px4EventKind::FailsafeOn);
    ASSERT_NE(fs_on, nullptr);
    EXPECT_NEAR(fs_on->t, 4.0, 1e-9);
    const Px4Event* disarmed = find_event(tl, Px4EventKind::Disarmed);
    ASSERT_NE(disarmed, nullptr);
    EXPECT_NEAR(disarmed->t, 6.0, 1e-9);
    const Px4Event* fs_off = find_event(tl, Px4EventKind::FailsafeOff);
    ASSERT_NE(fs_off, nullptr);
    EXPECT_NEAR(fs_off->t, 6.0, 1e-9);

    const Px4Event* param = find_event(tl, Px4EventKind::ParameterChange);
    ASSERT_NE(param, nullptr);
    EXPECT_NEAR(param->t, 3.0, 1e-9);
    EXPECT_EQ(param->text, "Parameter MC_ROLL_P = 1.5");

    const Px4Event* drop = find_event(tl, Px4EventKind::Dropout);
    ASSERT_NE(drop, nullptr);
    EXPECT_NEAR(drop->t, 5.0, 1e-9);
    EXPECT_NEAR(drop->t1, 5.25, 1e-9);

    // Warnings and errors only: the info line is not an event.
    size_t messages = 0;
    for (const Px4Event& e : tl.events)
        if (e.kind == Px4EventKind::Message)
            ++messages;
    EXPECT_EQ(messages, 2u);

    // Ordered by time.
    for (size_t i = 1; i < tl.events.size(); ++i)
        EXPECT_LE(tl.events[i - 1].t, tl.events[i].t);
}

TEST(Px4TimelineTest, LogWithoutVehicleStatusGivesAnEmptyTimeline)
{
    TimelineLog log;
    define_topics(log);
    log.other(1000000);
    log.other(2000000);

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("no_status"), reader, tl);

    EXPECT_TRUE(tl.spans.empty());
    EXPECT_TRUE(tl.events.empty());
    EXPECT_TRUE(tl.empty());
}

TEST(Px4TimelineTest, ClosedReaderGivesAnEmptyTimeline)
{
    ULogReader reader;
    EXPECT_TRUE(build_px4_timeline(reader).empty());
}

TEST(Px4TimelineTest, EveryOriginOnALogThatHasIt)
{
    TimelineLog log;
    log.format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    log.format("sensor_x:uint64_t timestamp;float x");
    log.format("vehicle_gps_position:uint64_t timestamp;uint64_t time_utc_usec;uint8_t fix_type");
    log.subscribe(1, "vehicle_status");
    log.subscribe(2, "sensor_x");
    log.subscribe(3, "vehicle_gps_position");
    log.status(1000000, 0, 1, false);
    log.status(3000000, 2, 2, false);   // armed at 3 s
    log.gps(2000000, 0, 0);             // no fix yet: skipped
    // 05:00:00.5 UTC on some day, seen at boot time 4 s.
    const uint64_t utc_us = 19000ull * 86400ull * 1000000ull + 18000500000ull;
    log.gps(4000000, utc_us, 3);
    log.gps(5000000, utc_us + 1000000, 3);

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("origins"), reader, tl);

    EXPECT_EQ(origin_offset_s(reader, tl, TimeOrigin::Boot), 0.0);
    ASSERT_TRUE(origin_offset_s(reader, tl, TimeOrigin::LogStart));
    EXPECT_NEAR(*origin_offset_s(reader, tl, TimeOrigin::LogStart), 1.0, 1e-9);
    ASSERT_TRUE(origin_offset_s(reader, tl, TimeOrigin::Arming));
    EXPECT_NEAR(*origin_offset_s(reader, tl, TimeOrigin::Arming), 3.0, 1e-9);
    // Plotted X = boot - offset must be the UTC second of day at the GPS sample.
    ASSERT_TRUE(origin_offset_s(reader, tl, TimeOrigin::Utc));
    EXPECT_NEAR(4.0 - *origin_offset_s(reader, tl, TimeOrigin::Utc), 18000.5, 1e-6);
}

TEST(Px4TimelineTest, ArmingAndUtcAreMissingOnALogWithoutThem)
{
    TimelineLog log;
    define_topics(log);
    log.status(1000000, 0, 1, false);   // never armed
    log.status(2000000, 2, 1, false);

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("no_origins"), reader, tl);

    EXPECT_EQ(origin_offset_s(reader, tl, TimeOrigin::Boot), 0.0);
    EXPECT_TRUE(origin_offset_s(reader, tl, TimeOrigin::LogStart).has_value());
    EXPECT_FALSE(origin_offset_s(reader, tl, TimeOrigin::Arming).has_value());
    EXPECT_FALSE(origin_offset_s(reader, tl, TimeOrigin::Utc).has_value());
    EXPECT_STREQ(time_origin_axis_label(TimeOrigin::Arming), "Time since arming [s]");
    EXPECT_EQ(time_origin_from_key(time_origin_key(TimeOrigin::Utc)), TimeOrigin::Utc);
}
