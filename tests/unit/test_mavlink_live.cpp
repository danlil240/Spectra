// Unit tests for live MAVLink in the main app: LiveGapDetector, MavlinkLive
// (connections and live series) and the Data sidebar's MavlinkProvider.
//
// Frames go straight into each connection's bridge (process_datagram) with an
// injected clock: no socket, no thread, no sleeping.

#include <gtest/gtest.h>

#ifdef SPECTRA_HAS_MAVLINK

    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>

    #include <algorithm>
    #include <cmath>
    #include <cstdint>
    #include <cstring>
    #include <string>
    #include <utility>
    #include <vector>

    #include "data/live_gap.hpp"
    #include "adapters/px4/mavlink/px4_bridge.hpp"
    #include "adapters/px4/ui/mavlink_provider.hpp"
    #include "adapters/px4/ui/mavlink_live.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/undo_manager.hpp"

    #ifdef SPECTRA_USE_IMGUI
        #include <imgui.h>
        #include <imgui_internal.h>

        #include "ui/theme/theme.hpp"
    #endif

using spectra::Axes;
using spectra::Figure;
using spectra::LineSeries;
using spectra::Series;
using spectra::LiveGapDetector;
using spectra::ui::live::MavlinkLive;

namespace
{

// ─── Frames ──────────────────────────────────────────────────────────────────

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

// MAVLink v1 ATTITUDE (id 30, CRC_EXTRA 39) from system 1, component 1.
std::vector<uint8_t> attitude_frame(uint32_t time_boot_ms, float roll, uint8_t seq)
{
    std::vector<uint8_t> f(6 + 28 + 2, 0);
    f[0] = 0xFE;
    f[1] = 28;
    f[2] = seq;
    f[3] = 1;
    f[4] = 1;
    f[5] = 30;
    std::memcpy(f.data() + 6, &time_boot_ms, sizeof(time_boot_ms));
    std::memcpy(f.data() + 10, &roll, sizeof(roll));
    const uint16_t crc = x25(f.data() + 1, 5 + 28, 39);
    f[6 + 28]          = static_cast<uint8_t>(crc & 0xFF);
    f[7 + 28]          = static_cast<uint8_t>(crc >> 8);
    return f;
}

// A MavlinkLive with one connection that is fed by hand.
struct Rig
{
    MavlinkLive              live;
    uint32_t                 id     = 0;
    double                   now    = 0.0;
    uint32_t                 next   = 0;   // frame index; also the roll value
    spectra::px4::Px4Bridge* bridge = nullptr;

    Rig()
    {
        std::string error;
        id = live.add("udp://:14540", error);
        EXPECT_NE(id, 0u) << error;
        bridge = live.find(id)->bridge.get();
        bridge->set_clock([this]() { return now; });
    }

    // `count` frames at 50 Hz on the vehicle clock (started at 100 s).
    void run(uint32_t count)
    {
        for (const uint32_t end = next + count; next < end; ++next)
        {
            now        = 0.02 * next;
            auto frame = attitude_frame(100000 + 20 * next,
                                        static_cast<float>(next),
                                        static_cast<uint8_t>(next));
            bridge->process_datagram(frame.data(), frame.size());
        }
    }
};

// Logical (x, y) of every point of a series.
std::vector<std::pair<double, double>> points(const Series& s)
{
    const auto&                            line = dynamic_cast<const LineSeries&>(s);
    std::vector<std::pair<double, double>> out;
    for (size_t i = 0; i < line.point_count(); ++i)
        out.emplace_back(line.x_offset() + line.x_data()[i], line.y_offset() + line.y_data()[i]);
    return out;
}

size_t nan_count(const Series& s)
{
    size_t n = 0;
    for (const auto& [x, y] : points(s))
        n += std::isnan(y) ? 1 : 0;
    return n;
}

}   // namespace

// ─── LiveGapDetector ─────────────────────────────────────────────────────────

TEST(LiveGapDetector, SteadySamplesHaveNoGap)
{
    LiveGapDetector g;
    for (int i = 0; i < 500; ++i)
        ASSERT_FALSE(g.gap_before(0.02 * i)) << i;
    EXPECT_NEAR(g.interval(), 0.02, 1e-9);
}

TEST(LiveGapDetector, AnOutageIsAGapOnceAndTheRateIsKept)
{
    LiveGapDetector g;
    double          t = 0.0;
    for (int i = 0; i < 100; ++i, t += 0.02)
        g.gap_before(t);
    EXPECT_TRUE(g.gap_before(t + 2.0));
    t += 2.0;
    for (int i = 1; i < 100; ++i)
        ASSERT_FALSE(g.gap_before(t + 0.02 * i)) << i;
    // A second outage is found too.
    EXPECT_TRUE(g.gap_before(t + 0.02 * 99 + 1.0));
}

TEST(LiveGapDetector, ShortHiccupsAndSlowMessagesAreNotGaps)
{
    LiveGapDetector fast;   // 100 Hz with a 0.1 s hiccup: under kMinGapS
    double          t = 0.0;
    for (int i = 0; i < 50; ++i, t += 0.01)
        fast.gap_before(t);
    EXPECT_FALSE(fast.gap_before(t + 0.1));

    LiveGapDetector slow;   // 1 Hz with some jitter
    for (double s : {0.0, 1.0, 2.1, 2.9, 4.0, 5.2, 6.0})
        EXPECT_FALSE(slow.gap_before(s)) << s;
}

TEST(LiveGapDetector, TheFirstIntervalOnlyLearns)
{
    LiveGapDetector g;
    EXPECT_FALSE(g.gap_before(10.0));
    EXPECT_FALSE(g.gap_before(15.0));   // nothing to compare with yet
    EXPECT_FALSE(g.gap_before(20.0));
    EXPECT_FALSE(g.gap_before(std::nan("")));
    g.reset();
    EXPECT_DOUBLE_EQ(g.interval(), 0.0);
}

// ─── MavlinkLive: connections ────────────────────────────────────────────────

TEST(MavlinkLive, ABadLinkIsRefused)
{
    MavlinkLive live;
    std::string error;
    EXPECT_EQ(live.add("carrier-pigeon://coop", error), 0u);
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(live.connections().empty());
}

// S5-31: a wrong connection string is named once in the panel's status.
TEST(MavlinkLive, AConnectErrorNamesTheLinkOnce)
{
    MavlinkLive live;
    std::string error;
    EXPECT_EQ(live.connect("udp//14561", error), 0u);
    const std::string& status = live.status();
    ASSERT_FALSE(status.empty());
    const size_t first = status.find("udp//14561");
    ASSERT_NE(first, std::string::npos) << status;
    EXPECT_EQ(status.find("udp//14561", first + 1), std::string::npos) << status;
}

TEST(MavlinkLive, LinkStateFollowsTheBridge)
{
    Rig         rig;
    const auto& c = *rig.live.find(rig.id);
    EXPECT_EQ(c.link, "udp://:14540");
    EXPECT_EQ(MavlinkLive::link_state(c), MavlinkLive::LinkState::Stopped);
    EXPECT_EQ(MavlinkLive::status_text(c), "stopped");

    rig.bridge->begin_listening();
    EXPECT_EQ(MavlinkLive::link_state(c), MavlinkLive::LinkState::Waiting);
    EXPECT_EQ(MavlinkLive::status_text(c), "no messages yet (0 s)");
    // S5-31: the wait is counted, not "waiting for data" forever.
    rig.now += 12.0;
    EXPECT_EQ(MavlinkLive::status_text(c), "no messages yet (12 s)");

    rig.run(50);
    rig.bridge->tick();
    EXPECT_EQ(MavlinkLive::link_state(c), MavlinkLive::LinkState::Receiving);
    EXPECT_NE(MavlinkLive::status_text(c).find("msg/s"), std::string::npos);
    EXPECT_EQ(MavlinkLive::status_text(c).find("last message"), std::string::npos);

    // A pause shorter than the link-lost timeout says how long it has been.
    rig.now += 2.5;
    rig.bridge->tick();
    EXPECT_EQ(MavlinkLive::link_state(c), MavlinkLive::LinkState::Receiving);
    EXPECT_NE(MavlinkLive::status_text(c).find(", last message 2 s ago"), std::string::npos)
        << MavlinkLive::status_text(c);

    rig.now += 5.0;
    rig.bridge->tick();
    EXPECT_EQ(MavlinkLive::link_state(c), MavlinkLive::LinkState::LinkLost);
    EXPECT_EQ(MavlinkLive::status_text(c).rfind("link lost", 0), 0u) << MavlinkLive::status_text(c);

    rig.live.stop(rig.id);
    EXPECT_EQ(MavlinkLive::link_state(c), MavlinkLive::LinkState::Stopped);
}

// A window at rest draws ten times a second.  Data for a plotted field wakes it,
// once per frame; other messages do not.
TEST(MavlinkLive, DataForAPlottedFieldAsksForAFrame)
{
    MavlinkLive live;
    std::string error;
    double      now   = 0.0;
    int         wakes = 0;
    live.set_wake([&wakes] { ++wakes; });
    const uint32_t id     = live.add("udp://:14550", error);
    auto&          bridge = *live.find(id)->bridge;
    bridge.set_clock([&now]() { return now; });
    bridge.begin_listening();
    uint32_t   boot_ms = 1000;
    const auto send    = [&](int count)
    {
        for (int i = 0; i < count; ++i)
        {
            now += 0.02;
            boot_ms += 20;
            const auto f = attitude_frame(boot_ms, 0.0f, static_cast<uint8_t>(boot_ms / 20));
            bridge.process_datagram(f.data(), f.size());
        }
    };
    send(5);
    EXPECT_EQ(wakes, 0);   // nothing is plotted

    Figure        fig;
    Axes&         ax      = fig.subplot(1, 1, 1);
    Figure* const shown[] = {&fig};
    ASSERT_NE(live.plot(id, "ATTITUDE", "roll", ax, error), nullptr) << error;
    live.tick(shown);
    send(3);
    EXPECT_EQ(wakes, 1);
    live.tick(shown);
    send(3);
    EXPECT_EQ(wakes, 2);

    // The line is gone: the frame that finds out is the last one asked for.
    ax.clear_series();
    live.tick(shown);
    send(3);
    live.tick(shown);
    send(3);
    EXPECT_EQ(wakes, 2);
}

// Some links send nothing until they hear a ground station, which looks like a
// dead link: after a few seconds the panel says what to try.
TEST(MavlinkLive, ASilentLinkSaysWhatToTry)
{
    MavlinkLive live;
    std::string error;
    double      now = 0.0;
    const auto  add = [&](const char* link) -> const MavlinkLive::Connection&
    {
        const auto& c = *live.find(live.add(link, error));
        c.bridge->set_clock([&now]() { return now; });
        c.bridge->begin_listening();
        return c;
    };
    const auto& serial = add("serial:///dev/ttyACM0:57600");
    const auto& listen = add("udp://:14550");
    now                = 4.0;
    EXPECT_EQ(MavlinkLive::silence_hint(serial), "");
    now                    = 5.5;
    const std::string hint = MavlinkLive::silence_hint(serial);
    EXPECT_NE(hint.find("Send GCS heartbeat"), std::string::npos) << hint;
    EXPECT_NE(hint.find("failsafe"), std::string::npos) << hint;
    // A listening port has nobody to send a heartbeat to yet.
    EXPECT_NE(MavlinkLive::silence_hint(listen).find("port 14550"), std::string::npos);
    EXPECT_EQ(MavlinkLive::silence_hint(listen).find("heartbeat"), std::string::npos);
    serial.bridge->set_send_heartbeat(true);
    EXPECT_EQ(MavlinkLive::silence_hint(serial).find("heartbeat"), std::string::npos);

    const auto frame = attitude_frame(1000, 0.0f, 0);
    serial.bridge->process_datagram(frame.data(), frame.size());
    EXPECT_EQ(MavlinkLive::silence_hint(serial), "");
}

TEST(MavlinkLive, ChannelsAndFieldsComeFromTheLatestMessage)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(3);
    const auto& c = *rig.live.find(rig.id);
    EXPECT_EQ(MavlinkLive::channels(c), std::vector<std::string>{"ATTITUDE"});
    const auto fields = MavlinkLive::channel_fields(c, "ATTITUDE");
    EXPECT_NE(std::find(fields.begin(), fields.end(), "roll"), fields.end());
    EXPECT_NE(std::find(fields.begin(), fields.end(), "yawspeed"), fields.end());
    EXPECT_TRUE(MavlinkLive::channel_fields(c, "GPS_RAW_INT").empty());
}

// ─── MavlinkLive: live series ────────────────────────────────────────────────

TEST(MavlinkLive, APlotStartsWithTheHistoryAndFollowsNewData)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(100);

    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    LineSeries* s = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(s, nullptr) << error;
    EXPECT_EQ(s->label(), "ATTITUDE.roll");
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    EXPECT_TRUE(ax.is_presented_buffer_following());
    EXPECT_FLOAT_EQ(ax.presented_buffer_seconds(), 30.0f);
    EXPECT_EQ(rig.live.feed_count(), 1u);

    auto p = points(*s);
    ASSERT_EQ(p.size(), 100u);
    EXPECT_NEAR(p.front().first, 0.0, 1e-6);   // the bridge's session time
    EXPECT_NEAR(p.back().first, 1.98, 1e-6);
    EXPECT_DOUBLE_EQ(p.back().second, 99.0);

    EXPECT_EQ(rig.live.update(fig), 0u);   // nothing new
    rig.run(25);
    EXPECT_EQ(rig.live.update(fig), 25u);
    p = points(*s);
    ASSERT_EQ(p.size(), 125u);
    EXPECT_DOUBLE_EQ(p.back().second, 124.0);
    EXPECT_EQ(nan_count(*s), 0u);
}

// Time 0 is the start of the link: the window does not begin before it.
TEST(MavlinkLive, TheViewStartsAtZeroUntilTheWindowIsFull)
{
    Rig rig;
    rig.live.set_view_seconds(4.0);
    rig.bridge->begin_listening();
    rig.run(100);   // to 1.98 s

    Figure        fig;
    Figure* const shown[] = {&fig};
    Axes&         ax      = fig.subplot(1, 1, 1);
    Axes&         other   = fig.subplot(2, 1, 2);
    other.sharex(ax);
    std::string error;
    ASSERT_NE(rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error), nullptr) << error;
    EXPECT_NEAR(ax.x_limits().min, 0.0, 1e-9);
    EXPECT_NEAR(ax.x_limits().max, 4.0, 1e-9);
    EXPECT_TRUE(ax.is_presented_buffer_following());

    rig.run(50);
    rig.live.tick(shown);
    EXPECT_NEAR(ax.x_limits().max, 4.0, 1e-9);

    rig.run(100);   // to 4.98 s
    rig.live.tick(shown);
    EXPECT_NEAR(ax.x_limits().min, 0.98, 1e-6);
    EXPECT_NEAR(ax.x_limits().max, 4.98, 1e-6);
    EXPECT_NEAR(other.x_limits().max, 4.98, 1e-6);

    rig.live.set_view_seconds(10.0);
    rig.live.tick(shown);
    EXPECT_NEAR(ax.x_limits().min, 0.0, 1e-6);
    EXPECT_NEAR(ax.x_limits().max, 10.0, 1e-6);
    rig.live.set_view_seconds(2.0);
    rig.live.tick(shown);
    EXPECT_NEAR(ax.x_limits().max, 4.98, 1e-6);
}

// Undo takes a live line away; redo brings it back, and it goes on receiving.
TEST(MavlinkLive, AnUndoneLineIsLiveAgainAfterRedo)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(10);
    Figure               fig;
    Figure* const        shown[] = {&fig};
    Axes&                ax      = fig.subplot(1, 1, 1);
    spectra::UndoManager undo;
    std::string          error;
    ASSERT_TRUE(spectra::edit_structure(&undo,
                                        fig,
                                        "Plot field",
                                        [&](spectra::StructureChange&)
                                        { rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error); }))
        << error;
    rig.run(5);
    rig.live.tick(shown);
    ASSERT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(ax.series()[0]->label(), "ATTITUDE.roll");

    undo.undo();
    EXPECT_TRUE(ax.series().empty());
    rig.run(5);
    rig.live.tick(shown);
    EXPECT_EQ(rig.live.feed_count(), 0u);

    undo.redo();
    ASSERT_EQ(ax.series().size(), 1u);
    rig.run(5);
    rig.live.tick(shown);
    EXPECT_EQ(rig.live.feed_count(), 1u);
    // With what came while it was gone.
    const auto p = points(*ax.series()[0]);
    ASSERT_EQ(p.size(), 25u);
    EXPECT_DOUBLE_EQ(p.back().second, 24.0);
    EXPECT_TRUE(rig.live.live_field(*ax.series()[0]).has_value());
}

TEST(MavlinkLive, AFieldOfASavedLayoutWaitsForItsChannel)
{
    Rig    rig;
    Figure figure{spectra::FigureConfig{}};
    Axes&  ax   = figure.subplot(1, 1, 1);
    auto&  line = rig.live.plot_when_received("ATTITUDE", "roll", ax, "Roll x2", 2.0f);
    rig.live.update(figure);
    EXPECT_EQ(line.point_count(), 0u);
    const auto field = rig.live.live_field(line);
    ASSERT_TRUE(field.has_value());
    EXPECT_EQ(field->channel, "ATTITUDE");
    EXPECT_EQ(field->field, "roll");
    EXPECT_FLOAT_EQ(field->scale, 2.0f);

    rig.run(5);
    rig.live.update(figure);
    const auto got = points(line);
    ASSERT_EQ(got.size(), 5u);
    EXPECT_NEAR(got[4].second, 8.0, 1e-6);
    EXPECT_EQ(line.label(), "Roll x2");
    EXPECT_FALSE(rig.live.live_field(ax.line()).has_value());
}

TEST(MavlinkLive, ALostLinkBreaksTheLine)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(100);
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    LineSeries* s = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(s, nullptr) << error;

    rig.next += 150;   // 3 s without frames
    rig.run(50);
    EXPECT_EQ(rig.live.update(fig), 50u);

    const auto p = points(*s);
    ASSERT_EQ(p.size(), 151u);
    ASSERT_EQ(nan_count(*s), 1u);
    const auto& brk = p[100];
    EXPECT_TRUE(std::isnan(brk.second));
    EXPECT_GT(brk.first, p[99].first);
    EXPECT_LT(brk.first, p[101].first);
    EXPECT_NEAR(p[101].first - p[99].first, 3.02, 1e-5);
}

TEST(MavlinkLive, HistoryIsTrimmed)
{
    Rig rig;
    rig.live.set_history_seconds(1.0);
    rig.bridge->begin_listening();
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    rig.run(1);
    std::string error;
    LineSeries* s = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(s, nullptr) << error;
    for (int i = 0; i < 10; ++i)
    {
        rig.run(25);
        rig.live.update(fig);
    }
    const auto p = points(*s);
    ASSERT_FALSE(p.empty());
    EXPECT_GE(p.front().first, p.back().first - 1.0 - 1e-6);
    EXPECT_LE(p.size(), 52u);
    EXPECT_DOUBLE_EQ(p.back().second, 250.0);
}

// What was on the plot when Pause was pressed is still there long after the
// usual history is over; the series is cut back when the plots go on.
TEST(MavlinkLive, PauseKeepsWhatItHolds)
{
    Rig rig;
    rig.live.set_history_seconds(1.0);
    rig.live.set_paused_history_seconds(8.0);
    rig.bridge->begin_listening();
    rig.run(50);
    Figure        fig;
    Axes&         ax = fig.subplot(1, 1, 1);
    std::string   error;
    Figure* const shown[] = {&fig};
    LineSeries*   s       = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(s, nullptr) << error;
    rig.live.tick(shown);
    rig.live.set_paused(true);
    rig.live.tick(shown);
    const double start = points(*s).front().first;
    const auto   run   = [&](int ticks)
    {
        for (int i = 0; i < ticks; ++i)
        {
            rig.run(25);
            rig.live.tick(shown);
        }
    };

    run(10);   // 5 s, five times the history
    EXPECT_DOUBLE_EQ(points(*s).front().first, start);
    EXPECT_EQ(s->point_count(), 300u);
    EXPECT_TRUE(rig.live.status().empty()) << rig.live.status();

    run(10);   // more than a pause keeps: the limit holds, and the panel says so
    EXPECT_NEAR(points(*s).back().first - points(*s).front().first, 8.0, 0.021);
    EXPECT_FALSE(rig.live.status().empty());

    rig.live.set_paused(false);
    run(1);
    EXPECT_LE(points(*s).back().first - points(*s).front().first, 1.0 + 1e-6);
    EXPECT_TRUE(rig.live.status().empty()) << rig.live.status();
}

TEST(MavlinkLive, PlotRefusesUnknownConnectionsAndFields)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(3);
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    EXPECT_EQ(rig.live.plot(rig.id, "ATTITUDE", "altitude", ax, error), nullptr);
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_EQ(rig.live.plot(rig.id + 7, "ATTITUDE", "roll", ax, error), nullptr);
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(ax.series().empty());
    EXPECT_EQ(rig.live.feed_count(), 0u);
}

TEST(MavlinkLive, RemovedSeriesAndConnectionsStopBeingFed)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(10);
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    ASSERT_NE(rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error), nullptr);
    ASSERT_NE(rig.live.plot(rig.id, "ATTITUDE", "pitch", ax, error), nullptr);
    EXPECT_EQ(rig.live.feed_count(), 2u);

    ASSERT_TRUE(ax.remove_series(0));
    rig.run(10);
    EXPECT_EQ(rig.live.update(fig), 10u);   // only the pitch line is left

    EXPECT_TRUE(rig.live.remove(rig.id));
    EXPECT_EQ(rig.live.feed_count(), 0u);
    EXPECT_TRUE(rig.live.connections().empty());
    EXPECT_EQ(rig.live.update(fig), 0u);
    EXPECT_EQ(ax.series().size(), 1u);   // the plotted data stays
}

// A series removed from its axes while its feed exists: update() never
// touches the freed series (the feed is keyed by its ID, which no new series
// takes), the feed is dropped once no figure holds that series any more, and
// a series added afterwards starts with its own feed -- the bridge's whole
// history, not the removed feed's cursor.
TEST(MavlinkLive, ARemovedSeriesLeavesNoFeedForTheNextSeries)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(10);
    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    ASSERT_NE(rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error), nullptr);
    EXPECT_EQ(rig.live.feed_count(), 1u);

    rig.run(5);
    EXPECT_EQ(rig.live.update(fig), 5u);   // the feed is now at frame 15

    ASSERT_TRUE(ax.remove_series(0));      // frees the series; the feed keeps its ID
    EXPECT_EQ(rig.live.update(fig), 0u);   // nothing fed, the freed series untouched
    Figure* const figs[] = {&fig};
    rig.live.tick(figs);
    EXPECT_EQ(rig.live.feed_count(), 0u);   // its series is gone from every figure

    rig.run(5);
    LineSeries* fresh = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(fresh, nullptr) << error;
    // Its own feed from cursor 0: all 20 frames of the bridge, not the 5
    // newest the removed feed's cursor would have skipped.
    EXPECT_EQ(fresh->point_count(), 20u);
    rig.run(5);
    EXPECT_EQ(rig.live.update(fig), 5u);
    EXPECT_EQ(fresh->point_count(), 25u);
}

TEST(MavlinkLive, TickAsksForADrawOnNewDataAndStateChanges)
{
    Rig rig;
    EXPECT_TRUE(rig.live.tick({}));   // a new connection
    EXPECT_FALSE(rig.live.tick({}));

    rig.bridge->begin_listening();   // Stopped -> Waiting
    EXPECT_TRUE(rig.live.tick({}));
    EXPECT_FALSE(rig.live.tick({}));

    rig.run(10);   // Waiting -> Receiving
    EXPECT_TRUE(rig.live.tick({}));
    EXPECT_FALSE(rig.live.tick({}));

    Figure      fig;
    Axes&       ax = fig.subplot(1, 1, 1);
    std::string error;
    LineSeries* s = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(s, nullptr) << error;
    Figure* const shown[] = {&fig};
    EXPECT_FALSE(rig.live.tick(shown));   // nothing new since plot()
    rig.run(5);
    EXPECT_TRUE(rig.live.tick(shown));
    EXPECT_EQ(s->point_count(), 15u);
    EXPECT_FALSE(rig.live.tick(shown));

    rig.now += 5.0;   // link lost
    rig.bridge->tick();
    EXPECT_TRUE(rig.live.tick(shown));
    EXPECT_FALSE(rig.live.tick(shown));

    rig.live.remove(rig.id);
    EXPECT_TRUE(rig.live.tick(shown));
    EXPECT_FALSE(rig.live.tick(shown));
}

TEST(MavlinkLive, AHiddenFigureKeepsItsSamplesWithoutAskingForADraw)
{
    Rig rig;
    rig.bridge->begin_listening();
    rig.run(10);
    rig.live.tick({});

    Figure      shown_fig;
    Figure      hidden_fig;
    Axes&       shown_ax  = shown_fig.subplot(1, 1, 1);
    Axes&       hidden_ax = hidden_fig.subplot(1, 1, 1);
    std::string error;
    LineSeries* on_screen = rig.live.plot(rig.id, "ATTITUDE", "roll", shown_ax, error);
    ASSERT_NE(on_screen, nullptr) << error;
    LineSeries* in_tab = rig.live.plot(rig.id, "ATTITUDE", "roll", hidden_ax, error);
    ASSERT_NE(in_tab, nullptr) << error;

    Figure* const all[]   = {&shown_fig, &hidden_fig};
    Figure* const shown[] = {&shown_fig};
    EXPECT_FALSE(rig.live.tick(all, shown));

    // The shown figure was drawn meanwhile; the hidden one is still fed, and
    // its samples alone do not redraw the window.
    rig.run(5);
    EXPECT_EQ(rig.live.update(shown_fig), 5u);
    EXPECT_FALSE(rig.live.tick(all, shown));
    EXPECT_EQ(in_tab->point_count(), 15u);

    rig.run(5);
    EXPECT_TRUE(rig.live.tick(all, shown));
    EXPECT_EQ(on_screen->point_count(), 20u);
    EXPECT_EQ(in_tab->point_count(), 20u);
}

// Pause holds the window of every live axes while the samples keep coming; the
// window width applies to plots that exist already.
TEST(MavlinkLive, PauseHoldsTheViewAndKeepsRecording)
{
    Rig rig;
    rig.live.set_view_seconds(0.5);   // full from the start
    rig.bridge->begin_listening();
    rig.run(50);   // 0 .. 0.98 s
    Figure      fig;
    Axes&       ax    = fig.subplot(2, 1, 1);
    Axes&       other = fig.subplot(2, 1, 2);   // not live: never touched
    std::string error;
    LineSeries* s = rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error);
    ASSERT_NE(s, nullptr) << error;
    other.xlim(3.0, 4.0);
    Figure* const shown[] = {&fig};
    rig.live.tick(shown);
    ASSERT_TRUE(ax.is_presented_buffer_following());

    rig.live.set_paused(true);
    EXPECT_TRUE(rig.live.tick(shown));
    const auto held = ax.x_limits();
    rig.run(50);
    rig.live.tick(shown);
    EXPECT_EQ(s->point_count(), 100u);
    EXPECT_FALSE(ax.is_presented_buffer_following());
    EXPECT_DOUBLE_EQ(ax.x_limits().max, held.max);

    rig.live.set_view_seconds(10.0);   // still held
    rig.live.tick(shown);
    EXPECT_FALSE(ax.is_presented_buffer_following());
    EXPECT_FLOAT_EQ(ax.presented_buffer_seconds(), 10.0f);

    rig.live.set_paused(false);
    EXPECT_TRUE(rig.live.tick(shown));
    EXPECT_TRUE(ax.is_presented_buffer_following());
    EXPECT_GT(ax.x_limits().max, held.max);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 3.0);
    EXPECT_DOUBLE_EQ(other.x_limits().max, 4.0);
}

TEST(MavlinkLive, APlotAddedWhilePausedIsHeldToo)
{
    Rig rig;
    rig.live.set_view_seconds(0.5);   // full from the start
    rig.bridge->begin_listening();
    rig.run(50);
    Figure        fig;
    Axes&         ax = fig.subplot(1, 1, 1);
    std::string   error;
    Figure* const shown[] = {&fig};
    rig.live.set_paused(true);
    rig.live.tick(shown);
    ASSERT_NE(rig.live.plot(rig.id, "ATTITUDE", "roll", ax, error), nullptr) << error;
    const auto held = ax.x_limits();
    rig.run(50);
    rig.live.tick(shown);
    EXPECT_FALSE(ax.is_presented_buffer_following());
    EXPECT_DOUBLE_EQ(ax.x_limits().max, held.max);

    rig.live.set_paused(false);
    rig.live.tick(shown);
    EXPECT_TRUE(ax.is_presented_buffer_following());
    EXPECT_GT(ax.x_limits().max, held.max);
}

    #ifdef SPECTRA_USE_IMGUI
TEST(MavlinkLive, ThePanelDrawsAConnection)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    MavlinkLive empty;
    Rig         rig;
    rig.bridge->begin_listening();
    rig.run(10);
    empty.set_visible(true);
    rig.live.set_visible(true);
    float empty_height = 0.0f;
    for (MavlinkLive* live : {&empty, &rig.live, &rig.live})
    {
        ImGui::NewFrame();
        live->draw();
        ImGui::Render();
        const ImGuiWindow* window = ImGui::FindWindowByName("MAVLink");
        const float        height = window ? window->DC.CursorMaxPos.y : 0.0f;
        if (live == &empty)
            empty_height = height;
        else
        {
            EXPECT_GT(height, empty_height);   // the connection's rows
        }
    }
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}
    #endif

// ─── MavlinkProvider ─────────────────────────────────────────────────────────

namespace ds = spectra::ui::data_sidebar;

TEST(MavlinkProvider, ListsConnectionsByChannelAndPlotsFields)
{
    Rig                 rig;
    ds::MavlinkProvider provider(&rig.live);
    EXPECT_EQ(provider.id(), "mavlink");
    EXPECT_FALSE(provider.empty_hint().empty());

    std::vector<ds::DataSource> sources;
    provider.list_sources(sources);
    ASSERT_EQ(sources.size(), 1u);
    EXPECT_EQ(sources[0].name, "udp://:14540");
    EXPECT_EQ(sources[0].state, ds::DataSource::State::Stopped);
    EXPECT_TRUE(sources[0].fields.empty());

    rig.bridge->begin_listening();
    rig.run(10);
    sources.clear();
    provider.list_sources(sources);
    ASSERT_EQ(sources.size(), 1u);
    EXPECT_EQ(sources[0].state, ds::DataSource::State::Running);
    const ds::DataField* roll = nullptr;
    for (const auto& f : sources[0].fields)
    {
        EXPECT_EQ(f.group, "ATTITUDE");
        if (f.name == "roll")
            roll = &f;
    }
    ASSERT_NE(roll, nullptr);
    EXPECT_EQ(roll->key, ds::MavlinkProvider::key_for("ATTITUDE", "roll"));

    Figure         fig;
    ds::PlotTarget target;
    target.axes  = &fig.subplot(1, 1, 1);
    const auto r = provider.plot_field(sources[0].key, roll->key, target);
    EXPECT_TRUE(r.ok) << r.message;
    ASSERT_EQ(target.axes->series().size(), 1u);
    EXPECT_EQ(target.axes->series()[0]->label(), "ATTITUDE.roll");
    EXPECT_FALSE(provider.plot_field(sources[0].key, 12345, target).ok);

    // A lost link shows as a fault with its age.
    rig.now += 5.0;
    rig.bridge->tick();
    sources.clear();
    provider.list_sources(sources);
    EXPECT_EQ(sources[0].state, ds::DataSource::State::Faulted);
    EXPECT_EQ(sources[0].detail.rfind("link lost", 0), 0u);

    EXPECT_TRUE(provider.set_source_running(sources[0].key, false));
    sources.clear();
    provider.list_sources(sources);
    EXPECT_EQ(sources[0].state, ds::DataSource::State::Stopped);

    EXPECT_TRUE(provider.close_source(sources[0].key));
    sources.clear();
    provider.list_sources(sources);
    EXPECT_TRUE(sources.empty());
    EXPECT_EQ(target.axes->series().size(), 1u);
}

TEST(MavlinkProvider, OpenShowsThePanel)
{
    MavlinkLive         live;
    ds::MavlinkProvider provider(&live);
    EXPECT_FALSE(live.is_visible());
    provider.open();
    EXPECT_TRUE(live.is_visible());
    EXPECT_EQ(std::string(live.link_text()), "udp://:14540");
}

#endif   // SPECTRA_HAS_MAVLINK
