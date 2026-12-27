// Unit tests for build_px4_timeline(): flight-mode spans and events of a ULog.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_timeline.hpp"
#include "io/logs/ulog_reader.hpp"

#include "px4_event_log.hpp"
#include "ulog_builder.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace spectra::px4;

namespace
{

class TimelineLog
{
   public:
    explicit TimelineLog(uint64_t started_us = 1000)
    {
        static constexpr uint8_t magic[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35, 1};
        buf_.insert(buf_.end(), std::begin(magic), std::end(magic));
        uint8_t bytes[8];
        std::memcpy(bytes, &started_us, 8);
        buf_.insert(buf_.end(), bytes, bytes + 8);
    }

    void format(const std::string& content) { add('F', content.data(), content.size()); }

    void subscribe(uint16_t msg_id, const std::string& name, uint8_t instance = 0)
    {
        std::string p(3, '\0');
        p[0] = static_cast<char>(instance);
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
    EXPECT_EQ(px4_nav_state_name(23), "External 1");
    EXPECT_EQ(px4_nav_state_name(30), "External 8");
    EXPECT_EQ(px4_nav_state_name(31), "mode 31");
}

TEST(Px4TimelineTest, ArmingFailsafeParameterAndWarningEvents)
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

    // A dropout is not an event.
    for (const Px4Event& e : tl.events)
        EXPECT_EQ(e.text.find("Dropout"), std::string::npos);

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

// The first receiver never gets a fix; the second one has the time.
TEST(Px4TimelineTest, UtcComesFromAnyGpsReceiver)
{
    TimelineLog log;
    log.format("vehicle_gps_position:uint64_t timestamp;uint64_t time_utc_usec;uint8_t fix_type");
    log.format("sensor_gps:uint64_t timestamp;uint64_t time_utc_usec;uint8_t fix_type");
    log.subscribe(2, "sensor_gps", 0);
    log.subscribe(3, "sensor_gps", 1);
    log.gps(4000000, 19000ull * 86400ull * 1000000ull + 18000500000ull, 3);

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("second_gps"), reader, tl);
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
    EXPECT_STREQ(time_origin_axis_label(TimeOrigin::Arming), "Time since arming (s)");
    EXPECT_EQ(time_origin_from_key(time_origin_key(TimeOrigin::Utc)), TimeOrigin::Utc);
}

TEST(Px4TimelineTest, ManyDropoutsMakeNoEvents)
{
    TimelineLog log;
    define_topics(log);
    log.status(1000000, 2, 2, false);
    for (int i = 0; i < 800; ++i)
        log.dropout(static_cast<uint16_t>(i % 50));
    log.status(2000000, 2, 2, false);

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("many_dropouts"), reader, tl);

    for (const Px4Event& e : tl.events)
        EXPECT_EQ(e.text.find("Dropout"), std::string::npos);
    EXPECT_LE(tl.events.size(), 2u);   // at most the arming marker
}

namespace
{

Px4Event msg(double t, int level, const std::string& text)
{
    Px4Event e;
    e.t     = t;
    e.t1    = t;
    e.kind  = Px4EventKind::Message;
    e.text  = text;
    e.level = level;
    return e;
}

}   // namespace

// Logged messages end in tabs and some repeat their level (QA S1-17).
TEST(Px4TimelineTest, MessageEventTextIsTrimmedAndKeepsOneLevel)
{
    EXPECT_EQ(px4_message_event_text("ERROR", "[health_and_arming_checks] Low battery\t"),
              "ERROR: [health_and_arming_checks] Low battery");
    EXPECT_EQ(px4_message_event_text("WARN", "WARN  [ekf2] GPS data stopped"),
              "WARN: [ekf2] GPS data stopped");
    EXPECT_EQ(px4_message_event_text("WARN", "warn: gps lost\r\n"), "WARN: gps lost");
    EXPECT_EQ(px4_message_event_text("WARN", "Warning: tilt\tlimit"), "WARN: Warning: tilt limit");
    EXPECT_EQ(px4_message_event_text("ERROR", " \t "), "ERROR");
}

// Runs of blanks inside a message become one space and other control
// characters (NUL padding, bell, escape) are dropped (QA S7-28).
TEST(Px4TimelineTest, MessageEventTextCollapsesBlanksAndDropsControlChars)
{
    EXPECT_EQ(px4_message_event_text("WARN", "WARN  [ekf2]  GPS\t\tdata stopped\x07"),
              "WARN: [ekf2] GPS data stopped");
    EXPECT_EQ(px4_message_event_text("ERROR", std::string_view("low battery\0\0", 13)),
              "ERROR: low battery");
    EXPECT_EQ(px4_message_event_text("ERROR", "\x1b\v\f "), "ERROR");
}

TEST(Px4TimelineTest, SelectMessagesKeepsWarningsAndWorseOnly)
{
    const auto out = px4_select_message_events(
        {msg(1, 6, "info"), msg(2, 4, "warn"), msg(3, 7, "debug"), msg(4, 3, "err")});
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].text, "warn");
    EXPECT_EQ(out[1].text, "err");
}

TEST(Px4TimelineTest, SelectMessagesMergesConsecutiveIdenticalOnes)
{
    const auto out = px4_select_message_events(
        {msg(1, 3, "a"), msg(2, 3, "a"), msg(3, 3, "a"), msg(4, 3, "b"), msg(5, 3, "a")});
    ASSERT_EQ(out.size(), 3u);
    EXPECT_EQ(out[0].text, "a (x3)");
    EXPECT_DOUBLE_EQ(out[0].t, 1.0);
    EXPECT_EQ(out[1].text, "b");
    EXPECT_EQ(out[2].text, "a");
}

// A warning that comes again and again with other numbers is one line on the plots; every
// error is shown.
TEST(Px4TimelineTest, AWarningThatOnlyChangesItsNumbersIsMarkedOnce)
{
    const auto out = px4_select_message_events({msg(1, 4, "arming denied: 3.5 V"),
                                                msg(2, 4, "GPS lost"),
                                                msg(3, 4, "arming denied: 12.25 V"),
                                                msg(4, 3, "motor 1 failed"),
                                                msg(5, 4, "arming denied: 7.0 V"),
                                                msg(6, 3, "motor 2 failed")});
    ASSERT_EQ(out.size(), 4u);
    EXPECT_EQ(out[0].text, "arming denied: 3.5 V (x3)");
    EXPECT_DOUBLE_EQ(out[0].t, 1.0);
    EXPECT_EQ(out[1].text, "GPS lost");
    EXPECT_EQ(out[2].text, "motor 1 failed");
    EXPECT_EQ(out[3].text, "motor 2 failed");
}

TEST(Px4TimelineTest, SelectMessagesCapsBySeverityThenTime)
{
    std::vector<Px4Event> in;
    for (int i = 0; i < 10; ++i)
        in.push_back(msg(i, 4, std::string("warn ") + static_cast<char>('a' + i)));
    in.push_back(msg(20, 3, "err late"));
    in.push_back(msg(21, 2, "crit later"));

    const auto out = px4_select_message_events(in, 4);
    ASSERT_EQ(out.size(), 4u);
    // The two severe ones plus the two earliest warnings, ordered by time.
    EXPECT_EQ(out[0].text, "warn a");
    EXPECT_EQ(out[1].text, "warn b");
    EXPECT_EQ(out[2].text, "err late");
    EXPECT_EQ(out[3].text, "crit later");
}

TEST(Px4TimelineTest, ManyLoggedWarningsStayUnderTheCap)
{
    TimelineLog log;
    define_topics(log);
    log.status(1000000, 2, 2, false);
    for (int i = 0; i < 150; ++i)
        log.message('4',
                    1100000 + static_cast<uint64_t>(i) * 1000,
                    std::string("warn ") + static_cast<char>('a' + i / 26)
                        + static_cast<char>('a' + i % 26));
    log.status(3000000, 2, 2, false);

    ULogReader  reader;
    Px4Timeline tl;
    timeline_of(log.write("many_warnings"), reader, tl);

    size_t messages = 0;
    for (const Px4Event& e : tl.events)
        if (e.kind == Px4EventKind::Message)
            ++messages;
    EXPECT_EQ(messages, kPx4TimelineMaxMessages);
}

TEST(Px4TimelineTest, BandRectIsAnAxisAlignedRectangleCoveringTheView)
{
    const Px4BandRect r = px4_band_rect(10.0, 20.0, -5.0, 15.0);
    EXPECT_FLOAT_EQ(r.x[0], 10.0f);
    EXPECT_FLOAT_EQ(r.x[1], 20.0f);
    EXPECT_FLOAT_EQ(r.lower[0], r.lower[1]);
    EXPECT_FLOAT_EQ(r.upper[0], r.upper[1]);
    EXPECT_LE(r.lower[0], -5.0f);
    EXPECT_GE(r.upper[0], 15.0f);
    EXPECT_LT(r.upper[0] - r.lower[0], 1e6f);   // no 1e9-style extents

    const Px4BandRect swapped = px4_band_rect(20.0, 10.0, -5.0, 15.0);
    EXPECT_FLOAT_EQ(swapped.x[0], 10.0f);
    EXPECT_FLOAT_EQ(swapped.x[1], 20.0f);
}

TEST(Px4TimelineTest, BandExtentSurvivesDegenerateRanges)
{
    const Px4BandExtent flat = px4_band_extent(3.0, 3.0);
    EXPECT_LT(flat.lower, 3.0f);
    EXPECT_GT(flat.upper, 3.0f);
    const Px4BandExtent bad = px4_band_extent(std::nan(""), 1.0);
    EXPECT_TRUE(std::isfinite(bad.lower) && std::isfinite(bad.upper));
    EXPECT_LT(bad.lower, bad.upper);
    const Px4BandExtent inverted = px4_band_extent(5.0, 1.0);
    EXPECT_LE(inverted.lower, 1.0f);
    EXPECT_GE(inverted.upper, 5.0f);
}

TEST(Px4TimelineTest, BandUpdateTriggers)
{
    const Px4BandExtent e = px4_band_extent(0.0, 10.0);   // [-10, 20]
    EXPECT_FALSE(px4_band_needs_update(e.lower, e.upper, 0.0, 10.0));
    EXPECT_FALSE(px4_band_needs_update(e.lower, e.upper, 2.0, 8.0));     // small pan / zoom in
    EXPECT_TRUE(px4_band_needs_update(e.lower, e.upper, 15.0, 30.0));    // panned away
    EXPECT_TRUE(px4_band_needs_update(e.lower, e.upper, -50.0, 50.0));   // zoomed out
    EXPECT_TRUE(px4_band_needs_update(e.lower, e.upper, 4.0, 4.5));      // zoomed way in
    EXPECT_FALSE(px4_band_needs_update(e.lower, e.upper, std::nan(""), 1.0));
}

// ---------------------------------------------------------------------------
// Shared X range of linked subplots
// ---------------------------------------------------------------------------

TEST(Px4TimelineTest, SharedXRangeOfFittedSubplotsIsTheirUnionAndEmptyOnesTakeIt)
{
    const std::vector<Px4SubplotX> sp = {
        {true, true, -26.0, 41.0},   // Altitude, fitted to a wider range
        {true, true, -1.7, 40.0},    // another logged plot
        {false, true, 0.0, 1.0},     // an empty plot keeps 0 to 1
    };
    const auto out = px4_shared_x_ranges(sp);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_FALSE(out[0].has_value());   // already on the union
    for (size_t i = 1; i < out.size(); ++i)
    {
        ASSERT_TRUE(out[i].has_value());
        EXPECT_DOUBLE_EQ(out[i]->lo, -26.0);
        EXPECT_DOUBLE_EQ(out[i]->hi, 41.0);
    }
}

// QA S7-06: a comparison log of another length must not widen the primary's range.
TEST(Px4TimelineTest, SharedXRangeOfFittedSubplotsFollowsThePrimaryLog)
{
    const std::vector<Px4SubplotX> sp = {
        {true, true, -431.0, 1543.0, false},   // a field of the comparison log only
        {true, true, -1.0, 35.0, true},        // the primary flight
        {true, true, 0.0, 34.0, true},
    };
    const auto out = px4_shared_x_ranges(sp);
    ASSERT_EQ(out.size(), 3u);
    for (size_t i : {size_t{0}, size_t{2}})
    {
        ASSERT_TRUE(out[i].has_value());
        EXPECT_DOUBLE_EQ(out[i]->lo, -1.0);
        EXPECT_DOUBLE_EQ(out[i]->hi, 35.0);
    }
    EXPECT_FALSE(out[1].has_value());

    // With the comparison log alone its range is used.
    const std::vector<Px4SubplotX> only_b = {{true, true, 5.0, 9.0, false},
                                             {false, true, 0.0, 1.0, false}};
    const auto                     out_b  = px4_shared_x_ranges(only_b);
    ASSERT_TRUE(out_b[1].has_value());
    EXPECT_DOUBLE_EQ(out_b[1]->hi, 9.0);
}

TEST(Px4TimelineTest, SharedXRangeLeavesAlikeSubplotsAlone)
{
    const std::vector<Px4SubplotX> sp  = {{true, true, 0.0, 10.0}, {true, true, 0.0, 10.0}};
    const auto                     out = px4_shared_x_ranges(sp);
    EXPECT_FALSE(out[0].has_value());
    EXPECT_FALSE(out[1].has_value());
}

TEST(Px4TimelineTest, ANewSubplotTakesTheViewOfTheOnesTheUserHasAlready)
{
    const std::vector<Px4SubplotX> sp = {
        {true, false, 2.0, 3.0},    // zoomed by the user, not rebuilt
        {true, true, 0.0, 40.0},    // just built
        {false, false, 0.0, 1.0},   // empty
    };
    const auto out = px4_shared_x_ranges(sp);
    EXPECT_FALSE(out[0].has_value());
    ASSERT_TRUE(out[1].has_value());
    EXPECT_DOUBLE_EQ(out[1]->lo, 2.0);
    EXPECT_DOUBLE_EQ(out[1]->hi, 3.0);
    ASSERT_TRUE(out[2].has_value());
    EXPECT_DOUBLE_EQ(out[2]->hi, 3.0);
}

TEST(Px4TimelineTest, SharedXRangeChangesNothingWithoutData)
{
    EXPECT_TRUE(px4_shared_x_ranges({}).empty());
    const std::vector<Px4SubplotX> sp  = {{false, true, 0.0, 1.0}, {false, false, 5.0, 6.0}};
    const auto                     out = px4_shared_x_ranges(sp);
    EXPECT_FALSE(out[0].has_value());
    EXPECT_FALSE(out[1].has_value());
}

// ---------------------------------------------------------------------------
// Time span of the logged data
// ---------------------------------------------------------------------------

TEST(Px4TimelineTest, LogTimeSpanIsLastMinusFirstTimestampNotTheLastTimestamp)
{
    TimelineLog log;
    define_topics(log);
    log.status(143000000, 2, 1, false);
    log.other(150000000);
    log.status(183000000, 2, 1, false);

    ULogReader reader;
    ASSERT_TRUE(reader.open(log.write("span")));
    const auto span = px4_log_time_span(reader);
    ASSERT_TRUE(span.has_value());
    EXPECT_NEAR(span->first_s, 143.0, 1e-9);
    EXPECT_NEAR(span->last_s, 183.0, 1e-9);
    EXPECT_NEAR(span->duration_s(), 40.0, 1e-9);
}

TEST(Px4TimelineTest, LogTimeSpanSkipsRowsStampedZero)
{
    TimelineLog log;
    define_topics(log);
    log.other(0);   // not yet timed
    log.other(143000000);
    log.status(183000000, 2, 1, false);

    ULogReader reader;
    ASSERT_TRUE(reader.open(log.write("span_zero")));
    const auto span = px4_log_time_span(reader);
    ASSERT_TRUE(span.has_value());
    EXPECT_NEAR(span->duration_s(), 40.0, 1e-9);
}

// PX4 v1.18 logged an event of t = 57 s in a log that started at 72 s: 39.5 s were shown for a
// log of 24.5 s.
TEST(Px4TimelineTest, LogTimeSpanStartsWhenLoggingStarted)
{
    TimelineLog log(72000000);
    define_topics(log);
    log.other(57000000);   // latched
    log.status(72000000, 2, 1, false);
    log.status(96500000, 2, 1, false);

    ULogReader reader;
    ASSERT_TRUE(reader.open(log.write("span_latched")));
    const auto span = px4_log_time_span(reader);
    ASSERT_TRUE(span.has_value());
    EXPECT_NEAR(span->first_s, 72.0, 1e-9);
    EXPECT_NEAR(span->duration_s(), 24.5, 1e-9);
}

TEST(Px4TimelineTest, LogTimeSpanOfAClosedReaderIsEmpty)
{
    ULogReader reader;
    EXPECT_FALSE(px4_log_time_span(reader).has_value());
}

namespace
{

// `n` times from `t0`, `step` apart.
std::vector<double> steady_times(double t0, double step, int n)
{
    std::vector<double> t;
    for (int i = 0; i < n; ++i)
        t.push_back(t0 + step * i);
    return t;
}

std::vector<double> joined(std::vector<double> a, const std::vector<double>& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

}   // namespace

TEST(Px4LineBreaks, ASteadyTopicBreaksWhereItWasSilent)
{
    const auto t = joined(steady_times(0.0, 0.01, 100), steady_times(5.0, 0.01, 100));
    EXPECT_EQ(px4_line_breaks(t, {}), std::vector<size_t>{100});
    EXPECT_TRUE(px4_line_breaks(steady_times(0.0, 1.0, 100), {}).empty());
    // A few missing samples are no gap by themselves.
    const auto jitter = joined(steady_times(0.0, 0.01, 100), steady_times(1.2, 0.01, 100));
    EXPECT_TRUE(px4_line_breaks(jitter, {}).empty());
    // ... unless the log says that they were lost.
    EXPECT_EQ(px4_line_breaks(jitter, {{0.99, 1.19}}), std::vector<size_t>{100});
    EXPECT_TRUE(px4_line_breaks({}, {}).empty());
}

TEST(Px4LineBreaks, ATopicLoggedOnChangeBreaksAtDropoutsOnly)
{
    // Parameters, modes, stick positions: long silence is normal.
    const std::vector<double> t = {0.0, 0.1, 0.2, 9.0, 9.1, 30.0, 31.0, 55.0, 55.1, 80.0, 99.0};
    EXPECT_TRUE(px4_line_breaks(t, {}).empty());
    EXPECT_TRUE(px4_line_breaks(t, {{12.0, 12.2}}).empty());   // short beside the silence
    EXPECT_EQ(px4_line_breaks(t, {{12.0, 12.2}, {55.5, 79.0}}), std::vector<size_t>{9});
}

TEST(Px4LineBreaks, ANanSampleGoesIntoTheGap)
{
    std::vector<double> t = joined(steady_times(0.0, 0.1, 10), steady_times(4.9, 0.1, 10));
    std::vector<double> v(t.size(), 1.0);
    px4_break_at_gaps(t, v, {});
    ASSERT_EQ(t.size(), 21u);
    ASSERT_EQ(v.size(), 21u);
    EXPECT_NEAR(t[10], 2.9, 1e-9);
    EXPECT_TRUE(std::isnan(v[10]));
    EXPECT_TRUE(std::is_sorted(t.begin(), t.end()));
    EXPECT_EQ(std::count(v.begin(), v.end(), 1.0), 20);
}

TEST(Px4Dropouts, NeighboursAreMergedAndTheLongestKept)
{
    const std::vector<Px4Dropout> all = {{1.0, 1.02}, {1.05, 1.10}, {5.0, 5.5}, {9.0, 9.2}};
    const auto                    d   = px4_select_dropouts(all);
    ASSERT_EQ(d.size(), 3u);
    EXPECT_DOUBLE_EQ(d[0].t0, 1.0);
    EXPECT_DOUBLE_EQ(d[0].t1, 1.10);
    const auto two = px4_select_dropouts(all, 2);
    ASSERT_EQ(two.size(), 2u);
    EXPECT_DOUBLE_EQ(two[0].t0, 5.0);
    EXPECT_DOUBLE_EQ(two[1].t0, 9.0);
}

// ─── The reason of a failsafe ────────────────────────────────────────────

namespace
{

// vehicle_status.failsafe and some of failsafe_flags, at the times given.
class FailsafeLog
{
   public:
    explicit FailsafeLog(bool with_events = false)
    {
        log.add_format("vehicle_status:uint64_t timestamp;uint8_t nav_state;bool failsafe;");
        log.add_format(
            "failsafe_flags:uint64_t timestamp;uint32_t mode_req_mission;uint8_t battery_warning;"
            "bool gcs_connection_lost;bool fd_esc_arming_failure;bool wind_limit_exceeded;"
            "bool home_position_invalid;");
        if (with_events)
            px4_test::define_events(log, px4_test::xz_stored(px4_test::kEvents));
        log.add_subscription(0, 1, "vehicle_status");
        log.add_subscription(0, 2, "failsafe_flags");
    }

    void status(uint64_t t_ms, bool failsafe)
    {
        const uint8_t f[2] = {4, failsafe ? uint8_t{1} : uint8_t{0}};
        log.add_data(1, t_ms * 1000, f, sizeof(f));
    }

    struct Flags
    {
        uint8_t  battery{0};
        bool     gcs{false}, esc{false}, wind{false}, home{false};
        uint32_t mission{0};
    };
    void flags(uint64_t t_ms, const Flags& flags)
    {
        std::string f;
        px4_test::append(f, flags.mission);
        px4_test::append(f, flags.battery);
        for (const bool b : {flags.gcs, flags.esc, flags.wind, flags.home})
            f.push_back(b ? '\1' : '\0');
        log.add_data(2, t_ms * 1000, reinterpret_cast<const uint8_t*>(f.data()), f.size());
    }

    Px4Timeline timeline() const
    {
        const auto path =
            std::filesystem::temp_directory_path()
            / (std::string("spectra_px4_failsafe_")
               + testing::UnitTest::GetInstance()->current_test_info()->name() + ".ulg");
        log.write_to_file(path.string());
        Px4Timeline tl;
        {
            ULogReader reader;
            EXPECT_TRUE(reader.open(path.string())) << reader.last_error();
            tl = build_px4_timeline(reader);
        }
        std::filesystem::remove(path);
        return tl;
    }

    std::string failsafe_text() const
    {
        const Px4Timeline tl = timeline();
        const Px4Event*   ev = find_event(tl, Px4EventKind::FailsafeOn);
        return ev ? ev->text : "none";
    }

    ULogBuilder log;
};

}   // namespace

TEST(Px4TimelineTest, AFailsafeNamesTheFlagsThatRoseBeforeIt)
{
    FailsafeLog log;
    log.status(1000, false);
    log.flags(1000, {.battery = 1, .home = true});                 // so from the start: not news
    log.flags(3500, {.battery = 1, .wind = true, .home = true});   // too early
    log.flags(4995, {.battery = 2, .wind = true, .mission = 7});   // home fell
    log.status(5000, true);
    log.flags(5100, {.battery = 2, .gcs = true, .wind = true});   // after it
    log.status(9000, false);
    EXPECT_EQ(log.failsafe_text(), "Failsafe on: battery critical");
}

TEST(Px4TimelineTest, AFailsafeWithManyFlagsNamesTheNearestThree)
{
    FailsafeLog log;
    log.status(1000, false);
    log.flags(1000, {});
    log.flags(4100, {.battery = 1});
    log.flags(4200, {.battery = 3});
    log.flags(4300, {.battery = 3, .home = true});
    log.flags(4400, {.battery = 3, .wind = true, .home = true});
    log.flags(5000, {.battery = 3, .gcs = true, .esc = true, .wind = true, .home = true});
    log.status(5000, true);
    EXPECT_EQ(
        log.failsafe_text(),
        "Failsafe on: ESC arming failure, GCS connection lost, wind limit exceeded and 2 more");
}

TEST(Px4TimelineTest, AFailsafeWithoutAReasonInTheLogSaysOnlyThat)
{
    FailsafeLog none;   // no failsafe_flags at all: an older PX4
    none.status(1000, false);
    none.status(5000, true);
    EXPECT_EQ(none.failsafe_text(), "Failsafe on");

    FailsafeLog one;   // one sample: nothing rose
    one.status(1000, false);
    one.flags(4900, {.gcs = true});
    one.status(5000, true);
    EXPECT_EQ(one.failsafe_text(), "Failsafe on");
}

// vehicle_status.failsafe stays 0 when the action is only a warning.
TEST(Px4TimelineTest, ATextAboutAFailsafeNamesTheReasonToo)
{
    FailsafeLog log;
    log.status(1000, false);
    log.flags(1000, {});
    log.flags(4995, {.battery = 1});
    log.log.add_log_message('4', 5'000'000, "[failsafe] Failsafe activated\t");
    log.log.add_log_message('4', 8'000'000, "[failsafe] Failsafe activated: Hold\t");
    log.status(9000, false);
    const Px4Timeline        tl = log.timeline();
    std::vector<std::string> texts;
    for (const Px4Event& e : tl.events)
        texts.push_back(e.text);
    EXPECT_EQ(texts,
              (std::vector<std::string>{"WARN: [failsafe] Failsafe activated (battery low)",
                                        "WARN: [failsafe] Failsafe activated: Hold"}));
}

TEST(Px4TimelineTest, TheEventsOfTheLogAreLines)
{
    using namespace px4_test;
    FailsafeLog log(true);
    // From before the log (it starts at 100 s): not on its plots.
    add_event(log.log, 60'000'000, kLowBatteryLevel, event_levels(6, 4));
    log.status(100'000, false);
    add_event(log.log, 101'000'000, kReturn, event_levels(6, 6), event_arguments(int32_t{1}, 2.0f));
    add_event(log.log,
              102'000'000,
              kFailsafe,
              event_levels(6, 2),
              event_arguments(uint8_t{3}, uint8_t{2}, uint16_t{5}));
    log.log.add_log_message('4', 102'000'300, "[failsafe] Failsafe activated\t");
    log.status(110'000, false);
    // The header of the test log says that it starts at 1 ms; PX4 writes the true time.
    const uint64_t start = 100'000'000;
    std::memcpy(log.log.buffer().data() + 8, &start, sizeof(start));
    const Px4Timeline tl = log.timeline();
    ASSERT_EQ(tl.events.size(), 1u) << tl.events.front().text;
    EXPECT_EQ(tl.events[0].text,
              "CRIT: [failsafe] Critical battery level: switching to RTL in 5 seconds");
    EXPECT_NEAR(tl.events[0].t, 102.0, 1e-9);
    EXPECT_EQ(tl.events[0].level, 2);
}

// Two problems at once: PX4 says which one it acts on.
TEST(Px4TimelineTest, AFailsafeNamesTheCauseThatPx4Gives)
{
    using namespace px4_test;
    const std::string to_rtl = event_arguments(uint8_t{3}, uint8_t{2}, uint16_t{5});
    FailsafeLog       log(true);
    log.status(1000, false);
    log.flags(1000, {.battery = 2});
    log.flags(4995, {.battery = 2, .gcs = true});
    add_event(log.log, 4'999'000, kFailsafe, event_levels(6, 2), to_rtl);
    log.status(5000, true);
    // Of the next failsafe.
    log.log.add_log_message('2', 5'900'000, "[failsafe] Wind limit: switching to Land\t");
    EXPECT_EQ(log.failsafe_text(), "Failsafe on: Critical battery level");

    // A message without a cause, one about something else, and one from long before.
    FailsafeLog flags(true);
    flags.status(1000, false);
    flags.flags(1000, {});
    add_event(flags.log, 3'900'000, kFailsafe, event_levels(6, 2), to_rtl);
    flags.flags(4995, {.gcs = true});
    flags.log.add_log_message('4', 4'998'000, "[navigator] RTL: start return at 30 m\t");
    flags.log.add_log_message('4', 4'999'000, "[failsafe] Failsafe activated: switching to Hold\t");
    flags.status(5000, true);
    EXPECT_EQ(flags.failsafe_text(), "Failsafe on: GCS connection lost");
}

TEST(Px4TimelineTest, NamesOfFlags)
{
    EXPECT_EQ(px4_flag_name("battery_warning", 1), "battery low");
    EXPECT_EQ(px4_flag_name("battery_warning", 3), "battery emergency");
    EXPECT_EQ(px4_flag_name("battery_warning"), "battery warning");
    EXPECT_EQ(px4_flag_name("gcs_connection_lost"), "GCS connection lost");
    EXPECT_EQ(px4_flag_name("fd_motor_failure"), "motor failure");
    EXPECT_EQ(px4_flag_name("max_pdop"), "max PDOP");
    EXPECT_EQ(px4_flag_name(""), "");
}
