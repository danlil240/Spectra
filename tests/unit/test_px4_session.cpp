// Unit tests for the spectra-px4 session file and layout presets (WO-19):
// Px4Session JSON round trip, restore / autosave in Px4AppShell, applying
// groups to a log that lacks some signals, and presets.
//
// Every file lives in a per-test temp directory; nothing touches the real
// config directory and no OS file dialog is opened.

#include <gtest/gtest.h>

#include "px4_app_shell.hpp"
#include "adapters/px4/logs/px4_session.hpp"

#include <spectra/figure.hpp>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace spectra::adapters::px4;
namespace fs = std::filesystem;

namespace
{

// ---------------------------------------------------------------------------
// A minimal ULog writer (little-endian host).
// ---------------------------------------------------------------------------

class LogBuilder
{
   public:
    LogBuilder()
    {
        static const char magic[7] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35};
        buf_.append(magic, sizeof(magic));
        buf_.push_back(static_cast<char>(1));
        const uint64_t flags = 1000;
        buf_.append(reinterpret_cast<const char*>(&flags), sizeof(flags));
    }

    void format(const std::string& content) { message('F', content); }

    void subscribe(uint8_t multi_id, uint16_t msg_id, const std::string& name)
    {
        std::string p;
        p.push_back(static_cast<char>(multi_id));
        p.append(reinterpret_cast<const char*>(&msg_id), sizeof(msg_id));
        p += name;
        message('A', p);
    }

    void data(uint16_t msg_id, uint64_t timestamp, const float* fields, size_t count)
    {
        std::string p;
        p.append(reinterpret_cast<const char*>(&msg_id), sizeof(msg_id));
        p.append(reinterpret_cast<const char*>(&timestamp), sizeof(timestamp));
        p.append(reinterpret_cast<const char*>(fields), count * sizeof(float));
        message('D', p);
    }

    std::string write_to(const std::string& path) const
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs.write(buf_.data(), static_cast<std::streamsize>(buf_.size()));
        return path;
    }

   private:
    void message(char type, const std::string& payload)
    {
        const auto len = static_cast<uint16_t>(payload.size());
        buf_.append(reinterpret_cast<const char*>(&len), sizeof(len));
        buf_.push_back(type);
        buf_ += payload;
    }

    std::string buf_;
};

// battery_status + vehicle_local_position (+ vehicle_attitude when asked).
std::string write_log(const std::string& path, bool with_attitude)
{
    LogBuilder b;
    b.format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    b.format("vehicle_local_position:uint64_t timestamp;float z;float vx;float vy;float vz");
    if (with_attitude)
        b.format("vehicle_attitude:uint64_t timestamp;float roll;float pitch");
    b.subscribe(0, 1, "battery_status");
    b.subscribe(0, 2, "vehicle_local_position");
    if (with_attitude)
        b.subscribe(0, 3, "vehicle_attitude");
    for (uint64_t t = 1; t <= 3; ++t)
    {
        const float ft     = static_cast<float>(t);
        const float bat[2] = {12.0f - 0.1f * ft, 5.0f};
        const float pos[4] = {-ft, 0.5f, 0.25f, -0.1f};
        const float att[2] = {0.1f * ft, 0.2f};
        b.data(1, t * 1000000, bat, 2);
        b.data(2, t * 1000000, pos, 4);
        if (with_attitude)
            b.data(3, t * 1000000, att, 2);
    }
    return b.write_to(path);
}

// A fresh empty directory under the system temp dir, removed on destruction.
class TempDir
{
   public:
    explicit TempDir(const std::string& name)
        : dir_(fs::temp_directory_path() / ("spectra_px4_session_" + name))
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    std::string path(const std::string& leaf) const { return (dir_ / leaf).string(); }
    std::string dir() const { return dir_.string(); }

   private:
    fs::path dir_;
};

Px4AppConfig make_config(const TempDir& dir)
{
    Px4AppConfig cfg;
    cfg.recent_files_path = dir.path("px4_recent.json");
    cfg.session_path      = dir.path("px4_session.json");
    cfg.presets_dir       = dir.path("presets");
    return cfg;
}

bool pump_until_loaded(Px4AppShell& shell)
{
    for (int i = 0; i < 5000; ++i)
    {
        shell.poll();
        if (!shell.loading())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// One line per field: title | topic/multi_id/path | label | scale | live.
std::vector<std::string> describe(const std::vector<SubplotGroup>& groups)
{
    std::vector<std::string> out;
    for (const auto& g : groups)
        for (const auto& f : g.fields)
            out.push_back(g.title + "|" + f.topic + "/" + std::to_string(f.multi_id) + "/"
                          + f.key().path() + "|" + f.label + "|" + std::to_string(f.scale) + "|"
                          + (f.live ? "live" : "log"));
    return out;
}

std::string read_file(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void write_file(const std::string& path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary);
    f << text;
}

bool has_toast(Px4AppShell& shell, const std::string& title)
{
    for (const auto& t : shell.toasts().toasts())
        if (t.title == title)
            return true;
    return false;
}

// Opens `log` in `shell` and leaves one manual group: vehicle_attitude.roll.
void plot_attitude_only(Px4AppShell& shell, const std::string& log)
{
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    shell.close_all_plots();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll")));
    shell.poll();
}

}   // namespace

// ---------------------------------------------------------------------------
// Px4Session file format
// ---------------------------------------------------------------------------

TEST(Px4SessionTest, JsonRoundTripKeepsKeysLabelsScaleAndLiveFlag)
{
    Px4Session s;
    s.last_file        = "C:/logs/flight \"1\".ulg";
    s.link_x           = false;
    s.history_window_s = 30.0;

    SubplotGroup g;
    g.title  = "Attitude \xC2\xB0";
    g.ylabel = "deg";
    AutoPlotField a;
    a.topic     = "vehicle_attitude";
    a.field     = "q";
    a.array_idx = 2;
    a.multi_id  = 1;
    a.label     = "q[2] (inst 1)";
    a.scale     = -1.0f;
    g.fields.push_back(a);
    AutoPlotField l;
    l.topic = "ATTITUDE";
    l.field = "roll";
    l.label = "ATTITUDE.roll";
    l.live  = true;
    g.fields.push_back(l);
    s.groups.push_back(g);

    Px4Session  back;
    std::string err;
    ASSERT_TRUE(back.from_json_text(s.to_json_text(), err)) << err;

    EXPECT_EQ(back.version, 1);
    EXPECT_EQ(back.last_file, s.last_file);
    EXPECT_FALSE(back.link_x);
    EXPECT_DOUBLE_EQ(back.history_window_s, 30.0);
    EXPECT_EQ(describe(back.groups), describe(s.groups));
    ASSERT_EQ(back.groups.size(), 1u);
    EXPECT_EQ(back.groups[0].ylabel, "deg");
    EXPECT_EQ(back.groups[0].fields[0].multi_id, 1);
    EXPECT_TRUE(back.groups[0].fields[1].live);
    // Samples are never stored.
    EXPECT_TRUE(back.groups[0].fields[0].times.empty());
    EXPECT_EQ(s.to_json_text().find("\"times\""), std::string::npos);
}

TEST(Px4SessionTest, TimeOriginRoundTripsAndAnUnknownOrDefaultValueIsBoot)
{
    for (const TimeOrigin origin :
         {TimeOrigin::Boot, TimeOrigin::LogStart, TimeOrigin::Arming, TimeOrigin::Utc})
    {
        Px4Session s;
        s.time_origin = origin;
        Px4Session  back;
        std::string err;
        ASSERT_TRUE(back.from_json_text(s.to_json_text(), err)) << err;
        EXPECT_EQ(back.time_origin, origin);
    }

    // A session from before the origin existed, or with an unknown name.
    Px4Session  back;
    std::string err;
    ASSERT_TRUE(back.from_json_text("{\"version\": 1}", err)) << err;
    EXPECT_EQ(back.time_origin, TimeOrigin::Boot);
    ASSERT_TRUE(back.from_json_text("{\"version\": 1, \"time_origin\": \"mars\"}", err)) << err;
    EXPECT_EQ(back.time_origin, TimeOrigin::Boot);
}

TEST(Px4SessionTest, ComparisonLogAndPerFieldLogIdRoundTripAndOldFilesMeanTheFirstLog)
{
    Px4Session s;
    s.comparison_file        = "/logs/second.ulg";
    s.comparison_time_origin = TimeOrigin::Arming;
    SubplotGroup g;
    g.title = "Voltage";
    AutoPlotField a;
    a.topic         = "battery_status";
    a.field         = "voltage_v";
    a.label         = "voltage";
    AutoPlotField b = a;
    b.log_id        = 1;
    b.label         = "B: voltage";
    g.fields        = {a, b};
    s.groups.push_back(g);

    const std::string text = s.to_json_text();
    Px4Session        back;
    std::string       err;
    ASSERT_TRUE(back.from_json_text(text, err)) << err;
    EXPECT_EQ(back.comparison_file, "/logs/second.ulg");
    EXPECT_EQ(back.comparison_time_origin, TimeOrigin::Arming);
    ASSERT_EQ(back.groups.size(), 1u);
    ASSERT_EQ(back.groups[0].fields.size(), 2u);
    EXPECT_EQ(back.groups[0].fields[0].log_id, 0);
    EXPECT_EQ(back.groups[0].fields[1].log_id, 1);
    EXPECT_FALSE(back.groups[0].fields[0].key() == back.groups[0].fields[1].key());

    // The first log's fields carry no "log" key, so a file from before the
    // comparison log existed reads the same way.
    const std::string old_text =
        R"({"version":1,"groups":[{"title":"T","ylabel":"","fields":[)"
        R"({"topic":"battery_status","multi_id":0,"field":"voltage_v","label":"v","scale":1,"live":false}]}]})";
    Px4Session old_session;
    ASSERT_TRUE(old_session.from_json_text(old_text, err)) << err;
    EXPECT_TRUE(old_session.comparison_file.empty());
    ASSERT_EQ(old_session.groups.size(), 1u);
    EXPECT_EQ(old_session.groups[0].fields[0].log_id, 0);

    // No comparison log: nothing about it is written.
    Px4Session plain;
    EXPECT_EQ(plain.to_json_text().find("comparison"), std::string::npos);
}

TEST(Px4SessionTest, OverlayFlagsAndComparisonManualOffsetRoundTrip)
{
    Px4Session s;
    s.show_flight_modes          = false;
    s.show_events                = false;
    s.comparison_file            = "/logs/b.ulg";
    s.comparison_manual_offset_s = -12.345;

    Px4Session  back;
    std::string err;
    ASSERT_TRUE(back.from_json_text(s.to_json_text(), err)) << err;
    EXPECT_FALSE(back.show_flight_modes);
    EXPECT_FALSE(back.show_events);
    EXPECT_DOUBLE_EQ(back.comparison_manual_offset_s, -12.345);

    // Missing keys in legacy session default to overlays enabled and 0 offset.
    Px4Session legacy;
    ASSERT_TRUE(legacy.from_json_text("{\"version\": 1}", err)) << err;
    EXPECT_TRUE(legacy.show_flight_modes);
    EXPECT_TRUE(legacy.show_events);
    EXPECT_DOUBLE_EQ(legacy.comparison_manual_offset_s, 0.0);
}

TEST(Px4SessionTest, SaveAndLoadThroughAFile)
{
    TempDir    dir("file");
    Px4Session s;
    s.last_file = "x.ulg";
    SubplotGroup g;
    g.title = "G";
    AutoPlotField f;
    f.topic = "t";
    f.field = "a.b";
    f.label = "t.a.b";
    g.fields.push_back(f);
    s.groups.push_back(g);

    std::string err;
    const auto  path = dir.path("sub/px4_session.json");   // parent is created
    ASSERT_TRUE(s.save(path, err)) << err;
    EXPECT_FALSE(fs::exists(path + ".tmp"));

    Px4Session back;
    ASSERT_TRUE(back.load(path, err)) << err;
    EXPECT_EQ(describe(back.groups), describe(s.groups));
    EXPECT_EQ(back.last_file, "x.ulg");
}

TEST(Px4SessionTest, CorruptFileIsRejectedAndLeavesTheSessionEmpty)
{
    TempDir     dir("corrupt");
    std::string err;
    Px4Session  s;
    s.groups.resize(1);   // proves load() clears it

    write_file(dir.path("bad.json"), "{ this is not json");
    EXPECT_FALSE(s.load(dir.path("bad.json"), err));
    EXPECT_FALSE(err.empty());
    EXPECT_TRUE(s.groups.empty());
    EXPECT_TRUE(s.last_file.empty());

    write_file(dir.path("array.json"), "[1,2,3]");
    EXPECT_FALSE(s.load(dir.path("array.json"), err));
    EXPECT_FALSE(err.empty());

    EXPECT_FALSE(s.load(dir.path("missing.json"), err));
    EXPECT_FALSE(err.empty());
}

TEST(Px4SessionTest, UnknownVersionLoadsNothingAndSaysSo)
{
    TempDir     dir("version");
    std::string err;
    Px4Session  s;
    write_file(dir.path("v9.json"),
               "{\"version\": 9, \"last_file\": \"a.ulg\", \"groups\": [{\"title\": \"G\", "
               "\"fields\": [{\"topic\": \"t\", \"field\": \"f\"}]}]}");
    EXPECT_FALSE(s.load(dir.path("v9.json"), err));
    EXPECT_NE(err.find("version 9"), std::string::npos);
    EXPECT_TRUE(s.groups.empty());
    EXPECT_TRUE(s.last_file.empty());

    write_file(dir.path("nov.json"), "{\"groups\": []}");
    EXPECT_FALSE(s.load(dir.path("nov.json"), err));
    EXPECT_NE(err.find("version"), std::string::npos);
}

TEST(Px4SessionTest, DefaultPathsSitBesideTheRecentFilesList)
{
    const fs::path session = Px4Session::default_path();
    const fs::path presets = Px4Session::default_presets_dir();
    EXPECT_EQ(session.filename(), "px4_session.json");
    EXPECT_EQ(presets.filename(), "presets");
    EXPECT_EQ(session.parent_path(), presets.parent_path());
}

// ---------------------------------------------------------------------------
// Restore at launch
// ---------------------------------------------------------------------------

TEST(Px4SessionShellTest, GroupsAndLinkXComeBackInAFreshShellWithoutAutoPlot)
{
    TempDir    dir("restore");
    const auto log = write_log(dir.path("flight.ulg"), true);
    const auto cfg = make_config(dir);

    std::vector<std::string> before;
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        plot_attitude_only(shell, log);
        shell.set_link_x(false);
        before = describe(shell.capture_session().groups);
        ASSERT_EQ(before.size(), 1u);
        EXPECT_TRUE(shell.save_session());
    }

    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());
    EXPECT_FALSE(shell.link_x());
    EXPECT_TRUE(shell.session_restore_pending());   // the log is loading
    ASSERT_TRUE(pump_until_loaded(shell));

    EXPECT_FALSE(shell.session_restore_pending());
    EXPECT_TRUE(shell.reader().is_open());   // last_file was reopened
    EXPECT_EQ(describe(shell.capture_session().groups), before);
    EXPECT_EQ(shell.capture_session().last_file, log);
    EXPECT_EQ(fig.axes().size(), 1u);   // the layout, not the 4+ auto-plot groups
    EXPECT_EQ(shell.last_layout_result().missing, 0u);
}

TEST(Px4SessionShellTest, CommandLineFileWinsAndStillGetsTheGroups)
{
    TempDir    dir("cli");
    const auto first  = write_log(dir.path("first.ulg"), true);
    const auto second = write_log(dir.path("second.ulg"), true);
    auto       cfg    = make_config(dir);

    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        plot_attitude_only(shell, first);
        ASSERT_TRUE(shell.save_session());
    }

    cfg.ulog_file = second;
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());   // opens the CLI file before returning
    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_EQ(shell.capture_session().last_file, second);
    const auto groups = describe(shell.capture_session().groups);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_NE(groups[0].find("vehicle_attitude/0/roll"), std::string::npos);
}

TEST(Px4SessionShellTest, MissingLastFileKeepsTheLayoutForTheNextLog)
{
    TempDir    dir("lastfile");
    const auto first  = write_log(dir.path("first.ulg"), true);
    const auto second = write_log(dir.path("second.ulg"), true);
    const auto cfg    = make_config(dir);

    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        plot_attitude_only(shell, first);
    }   // exit save
    fs::remove(first);

    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    EXPECT_FALSE(shell.loading());
    EXPECT_FALSE(shell.reader().is_open());   // not reopened: the file is gone
    EXPECT_TRUE(shell.session_restore_pending());

    ASSERT_TRUE(shell.open_ulog_blocking(second));
    EXPECT_FALSE(shell.session_restore_pending());
    const auto groups = describe(shell.capture_session().groups);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_NE(groups[0].find("vehicle_attitude/0/roll"), std::string::npos);
}

TEST(Px4SessionShellTest, CorruptSessionFileIsIgnoredWithAnError)
{
    TempDir    dir("corrupt_shell");
    const auto log = write_log(dir.path("flight.ulg"), true);
    const auto cfg = make_config(dir);
    write_file(cfg.session_path, "{\"version\": 1, \"groups\": [ oops");

    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    EXPECT_FALSE(shell.last_session_error().empty());
    EXPECT_FALSE(shell.session_restore_pending());
    EXPECT_TRUE(shell.capture_session().groups.empty());
    EXPECT_TRUE(shell.capture_session().last_file.empty());
    EXPECT_TRUE(has_toast(shell, "Session not restored"));

    // The app carries on normally: opening a log auto-plots.
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    EXPECT_FALSE(shell.capture_session().groups.empty());
}

TEST(Px4SessionShellTest, UnknownVersionLoadsNothingAndReportsIt)
{
    TempDir    dir("version_shell");
    const auto cfg = make_config(dir);
    write_file(cfg.session_path,
               "{\"version\": 42, \"link_x\": false, \"groups\": [{\"title\": \"G\", \"fields\": "
               "[{\"topic\": \"t\", \"field\": \"f\"}]}]}");

    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    EXPECT_NE(shell.last_session_error().find("version 42"), std::string::npos);
    EXPECT_TRUE(shell.link_x());   // nothing from the file was applied
    EXPECT_FALSE(shell.session_restore_pending());
    EXPECT_TRUE(shell.capture_session().groups.empty());
}

TEST(Px4SessionShellTest, LinkAndSendSwitchesComeBackUnlessGivenOnTheCommandLine)
{
    TempDir dir("link");
    auto    cfg = make_config(dir);
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        shell.live_panel()->set_link_text("udp://127.0.0.1:0");
        shell.live_panel()->request_connect();
        ASSERT_TRUE(shell.bridge().is_connected());
        shell.bridge().set_send_heartbeat(true);
        shell.bridge().set_rate_requests_allowed(false);
        EXPECT_EQ(shell.capture_session().link, "udp://127.0.0.1:0");
        shell.shutdown();
    }
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        EXPECT_FALSE(shell.bridge().is_active());   // shown, not connected
        EXPECT_EQ(shell.live_panel()->link_text(), "udp://127.0.0.1:0");
        EXPECT_TRUE(shell.bridge().send_heartbeat());
        EXPECT_FALSE(shell.bridge().rate_requests_allowed());
    }
    std::string error;
    cfg.link = parse_mavlink_endpoint("tcp://127.0.0.1:5760", error);
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    EXPECT_EQ(shell.live_panel()->link_text(), "tcp://127.0.0.1:5760");
}

TEST(Px4SessionShellTest, SessionHistoryWindowAppliesUnlessGivenOnTheCommandLine)
{
    TempDir dir("window");
    auto    cfg = make_config(dir);
    {
        Px4Session s;
        s.history_window_s = 25.0;
        std::string err;
        ASSERT_TRUE(s.save(cfg.session_path, err)) << err;
    }
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        EXPECT_DOUBLE_EQ(shell.plot_manager().time_window(), 25.0);
        EXPECT_DOUBLE_EQ(shell.capture_session().history_window_s, 25.0);
    }
    cfg.time_window_s   = 90.0;
    cfg.window_from_cli = true;
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    EXPECT_DOUBLE_EQ(shell.plot_manager().time_window(), 90.0);
}

// ---------------------------------------------------------------------------
// Applying groups to a log
// ---------------------------------------------------------------------------

TEST(Px4SessionShellTest, ApplyingGroupsToALogMissingATopicKeepsTheRestAndCountsOne)
{
    TempDir    dir("missing");
    const auto log = write_log(dir.path("no_attitude.ulg"), false);

    SubplotGroup g;
    g.title = "Mixed";
    AutoPlotField gone;
    gone.topic = "vehicle_attitude";
    gone.field = "roll";
    gone.label = "roll";
    AutoPlotField kept;
    kept.topic = "battery_status";
    kept.field = "voltage_v";
    kept.label = "voltage";
    g.fields.push_back(gone);
    g.fields.push_back(kept);

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    const auto result = shell.apply_groups({g});
    shell.poll();
    EXPECT_EQ(result.applied, 1u);
    EXPECT_EQ(result.missing, 1u);
    EXPECT_EQ(result.total, 2u);

    const auto desc = describe(shell.capture_session().groups);
    ASSERT_EQ(desc.size(), 1u);
    EXPECT_NE(desc[0].find("battery_status/0/voltage_v"), std::string::npos);
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series()[0]->label(), "voltage");
}

namespace
{

SubplotGroup mixed_log_and_live_group()
{
    SubplotGroup g;
    g.title = "Mixed";
    AutoPlotField logged;
    logged.topic = "battery_status";
    logged.field = "voltage_v";
    logged.label = "voltage";
    AutoPlotField live;
    live.topic = "ATTITUDE";
    live.field = "roll";
    live.label = "roll";
    live.live  = true;
    g.fields.push_back(logged);
    g.fields.push_back(live);
    return g;
}

}   // namespace

TEST(Px4SessionShellTest, MixedLogAndLiveSubplotKeepsItsGroupWhileTheBridgeIsDown)
{
    TempDir    dir("mixed_deferred");
    const auto log = write_log(dir.path("a.ulg"), false);

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    shell.apply_groups({mixed_log_and_live_group()});
    shell.poll();
    ASSERT_FALSE(shell.bridge().is_connected());

    // The saved layout still has one subplot holding both fields.
    auto saved = shell.capture_session().groups;
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved[0].fields.size(), 2u);
    EXPECT_EQ(fig.axes().size(), 1u);

    // Connecting rejoins the live field to that subplot instead of adding one.
    shell.connect_live(0);
    shell.poll();
    saved = shell.capture_session().groups;
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved[0].fields.size(), 2u);
    EXPECT_EQ(fig.axes().size(), 1u);
    shell.disconnect_live();
}

TEST(Px4SessionShellTest, MixedLogAndLiveSubplotRejoinsAtOnceWhenAlreadyConnected)
{
    TempDir    dir("mixed_connected");
    const auto log = write_log(dir.path("a.ulg"), false);

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    shell.connect_live(0);
    ASSERT_TRUE(shell.bridge().is_connected());

    shell.apply_groups({mixed_log_and_live_group()});
    shell.poll();

    const auto saved = shell.capture_session().groups;
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved[0].fields.size(), 2u);
    EXPECT_EQ(fig.axes().size(), 1u);
    shell.disconnect_live();
}

TEST(Px4SessionShellTest, RestoreToastsHowManySignalsAreNotInTheLog)
{
    TempDir    dir("missing_toast");
    const auto full    = write_log(dir.path("full.ulg"), true);
    const auto partial = write_log(dir.path("partial.ulg"), false);
    auto       cfg     = make_config(dir);

    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        ASSERT_TRUE(shell.open_ulog_blocking(full));
        shell.close_all_plots();
        ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll")));
        ASSERT_TRUE(shell.drop_field(make_field_drag_payload("battery_status", "voltage_v")));
    }

    cfg.ulog_file = partial;
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    EXPECT_EQ(shell.last_layout_result().missing, 1u);
    EXPECT_EQ(shell.last_layout_result().total, 2u);
    EXPECT_TRUE(has_toast(shell, "1 of 2 signals not in this log"));
    EXPECT_EQ(shell.capture_session().groups.size(), 1u);
}

TEST(Px4SessionShellTest, LiveFieldsAreSavedWithAMarkerAndReturnWhenABridgeIsConnected)
{
    TempDir dir("live");
    auto    cfg = make_config(dir);

    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        shell.bridge().begin_listening();
        ASSERT_TRUE(shell.drop_field(make_field_drag_payload("ATTITUDE", "roll", -1, true)));
        const auto desc = describe(shell.capture_session().groups);
        ASSERT_EQ(desc.size(), 1u);
        EXPECT_NE(desc[0].find("|live"), std::string::npos);
        shell.bridge().shutdown();
    }
    EXPECT_NE(read_file(cfg.session_path).find("\"live\": true"), std::string::npos);

    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    // No bridge yet: nothing plotted, but the field is not lost from the session.
    shell.poll();
    EXPECT_EQ(shell.plot_manager().field_count(), 0u);
    ASSERT_EQ(describe(shell.capture_session().groups).size(), 1u);

    shell.bridge().begin_listening();
    shell.poll();
    ASSERT_EQ(shell.plot_manager().field_count(), 1u);
    EXPECT_TRUE(shell.plot_manager().fields()[0].live);
    EXPECT_EQ(shell.plot_manager().fields()[0].topic, "ATTITUDE");
    ASSERT_EQ(describe(shell.capture_session().groups).size(), 1u);
    shell.bridge().shutdown();
}

// ---------------------------------------------------------------------------
// Autosave
// ---------------------------------------------------------------------------

TEST(Px4SessionShellTest, AutosaveIsDebouncedAndOnlyWritesTheSessionFile)
{
    TempDir    dir("autosave");
    const auto log = write_log(dir.path("flight.ulg"), true);
    const auto cfg = make_config(dir);

    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    // A long debounce: the change is not written yet.
    shell.set_session_autosave_interval(3600.0);
    shell.poll();
    EXPECT_FALSE(fs::exists(cfg.session_path));

    // Once the interval has passed the next poll writes it.
    shell.set_session_autosave_interval(0.0);
    shell.poll();
    ASSERT_TRUE(fs::exists(cfg.session_path));
    Px4Session  saved;
    std::string err;
    ASSERT_TRUE(saved.load(cfg.session_path, err)) << err;
    EXPECT_EQ(describe(saved.groups), describe(shell.capture_session().groups));
    EXPECT_EQ(saved.last_file, log);

    // A new field changes the groups: written again.
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "pitch")));
    shell.poll();
    ASSERT_TRUE(saved.load(cfg.session_path, err)) << err;
    EXPECT_EQ(describe(saved.groups), describe(shell.capture_session().groups));

    // Autosave never writes a preset (or anything but px4_session.json; the
    // recent-files list is the other file of the same directory).
    EXPECT_FALSE(fs::exists(cfg.presets_dir));
    for (const auto& e : fs::directory_iterator(dir.dir()))
    {
        const std::string name = e.path().filename().string();
        EXPECT_TRUE(name == "px4_session.json" || name == "px4_recent.json" || name == "flight.ulg")
            << name;
    }
}

TEST(Px4SessionShellTest, CleanExitWritesTheSession)
{
    TempDir    dir("exit");
    const auto log = write_log(dir.path("flight.ulg"), true);
    const auto cfg = make_config(dir);
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        shell.set_session_autosave_interval(3600.0);   // only the exit save can write it
        plot_attitude_only(shell, log);
        EXPECT_FALSE(fs::exists(cfg.session_path));
    }
    Px4Session  saved;
    std::string err;
    ASSERT_TRUE(saved.load(cfg.session_path, err)) << err;
    ASSERT_EQ(saved.groups.size(), 1u);
    EXPECT_EQ(saved.groups[0].fields[0].topic, "vehicle_attitude");
}

TEST(Px4SessionShellTest, ShellWithoutASessionPathNeverWritesOne)
{
    TempDir      dir("off");
    const auto   log = write_log(dir.path("flight.ulg"), true);
    Px4AppConfig cfg;
    cfg.recent_files_path = dir.path("px4_recent.json");
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        ASSERT_TRUE(shell.open_ulog_blocking(log));
        EXPECT_FALSE(shell.save_session());
        shell.poll();
    }
    EXPECT_FALSE(fs::exists(dir.path("px4_session.json")));
}

// ---------------------------------------------------------------------------
// Presets
// ---------------------------------------------------------------------------

TEST(Px4SessionShellTest, PresetNamesAreReducedToSafeFileNames)
{
    EXPECT_EQ(Px4AppShell::sanitize_preset_name("Takeoff review"), "Takeoff review");
    EXPECT_EQ(Px4AppShell::sanitize_preset_name("../evil"), "_evil");
    EXPECT_EQ(Px4AppShell::sanitize_preset_name("a/b\\c:d"), "a_b_c_d");
    EXPECT_EQ(Px4AppShell::sanitize_preset_name("  . "), "");
    EXPECT_EQ(Px4AppShell::sanitize_preset_name(""), "");
}

TEST(Px4SessionShellTest, PresetSavedInOneShellReproducesTheGroupsInAnother)
{
    TempDir    dir("preset");
    const auto log = write_log(dir.path("flight.ulg"), true);
    const auto cfg = make_config(dir);

    std::vector<std::string> expected;
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        ASSERT_TRUE(shell.open_ulog_blocking(log));
        ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll")));
        expected = describe(shell.capture_session().groups);
        ASSERT_GE(expected.size(), 2u);

        EXPECT_FALSE(shell.save_preset("   "));   // no name: nothing written
        EXPECT_TRUE(shell.list_presets().empty());
        ASSERT_TRUE(shell.save_preset("../My Layout"));
        ASSERT_EQ(shell.list_presets().size(), 1u);
        EXPECT_EQ(shell.list_presets()[0], "_My Layout");
        EXPECT_TRUE(fs::exists(fs::path(cfg.presets_dir) / "_My Layout.json"));
        EXPECT_FALSE(fs::exists(dir.path("My Layout.json")));   // never outside the folder
    }

    // A second shell, its own session, the same log: the preset replaces its groups.
    TempDir other("preset_other");
    auto    cfg2     = make_config(other);
    cfg2.presets_dir = cfg.presets_dir;
    cfg2.session_path.clear();
    Px4AppShell shell(cfg2);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(shell.open_ulog_blocking(log));   // auto-plot: a different set of groups
    ASSERT_NE(describe(shell.capture_session().groups), expected);

    ASSERT_TRUE(shell.apply_preset("_My Layout"));
    EXPECT_EQ(describe(shell.capture_session().groups), expected);
    EXPECT_EQ(shell.last_layout_result().missing, 0u);

    EXPECT_FALSE(shell.apply_preset("nope"));
    EXPECT_EQ(describe(shell.capture_session().groups), expected);   // unchanged
}

TEST(Px4SessionShellTest, ApplyingAPresetNeedsAnOpenLogForLogFields)
{
    TempDir    dir("preset_nolog");
    const auto log = write_log(dir.path("flight.ulg"), true);
    const auto cfg = make_config(dir);
    {
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        plot_attitude_only(shell, log);
        ASSERT_TRUE(shell.save_preset("roll"));
    }
    Px4AppConfig cfg2 = cfg;
    cfg2.session_path.clear();
    Px4AppShell shell(cfg2);
    ASSERT_TRUE(shell.init());
    EXPECT_FALSE(shell.apply_preset("roll"));
    EXPECT_TRUE(has_toast(shell, "Open a ULog first"));
    EXPECT_TRUE(shell.capture_session().groups.empty());
}

// QA S7-22: saved presets could not be renamed, and a preset file copied into the folder
// while the app ran was only listed after a restart.
TEST(Px4SessionShellTest, SavedPresetsCanBeRenamedAndTheFolderIsLookedAtAgain)
{
    TempDir     dir("preset_rename");
    const auto  log = write_log(dir.path("flight.ulg"), true);
    const auto  cfg = make_config(dir);
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    plot_attitude_only(shell, log);
    ASSERT_TRUE(shell.save_preset("roll"));
    ASSERT_TRUE(shell.save_preset("other"));
    shell.rescan_presets();

    EXPECT_FALSE(shell.rename_preset("roll", "other"));   // taken
    EXPECT_FALSE(shell.rename_preset("roll", "  "));      // no name
    ASSERT_TRUE(shell.rename_preset("roll", "My rates"));
    EXPECT_EQ(shell.list_presets(), (std::vector<std::string>{"My rates", "other"}));
    EXPECT_TRUE(fs::exists(fs::path(cfg.presets_dir) / "My rates.json"));
    EXPECT_FALSE(fs::exists(fs::path(cfg.presets_dir) / "roll.json"));
    EXPECT_FALSE(shell.rescan_presets());   // the rename is known already

    // Another program adds a preset file: the next look finds it.
    fs::copy_file(fs::path(cfg.presets_dir) / "other.json",
                  fs::path(cfg.presets_dir) / "copied.json");
    EXPECT_TRUE(shell.rescan_presets());
    EXPECT_FALSE(shell.rescan_presets());
    ASSERT_TRUE(shell.apply_preset("copied"));
}

TEST(Px4SessionShellTest, PresetsAreOffWithoutAFolder)
{
    Px4AppShell shell(Px4AppConfig{});
    EXPECT_FALSE(shell.save_preset("x"));
    EXPECT_FALSE(shell.apply_preset("x"));
    EXPECT_TRUE(shell.list_presets().empty());
}

// ---------------------------------------------------------------------------
// Comparison log
// ---------------------------------------------------------------------------

namespace
{

// Opens `a` and `b` (as the comparison log), plots the battery voltage of each
// on one subplot, gives `b` its own time origin and saves the session to
// cfg.session_path.
void save_two_log_session(const Px4AppConfig& cfg, const std::string& a, const std::string& b)
{
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.close_all_plots();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("battery_status", "voltage_v")));
    ASSERT_TRUE(
        shell.drop_field(make_field_drag_payload("battery_status", "voltage_v", -1, false, 0, 1),
                         nullptr,
                         0));
    ASSERT_TRUE(shell.set_comparison_time_origin(TimeOrigin::LogStart));
    ASSERT_TRUE(shell.save_session());
}

size_t count_log_fields(const Px4Session& s, uint8_t log_id)
{
    size_t n = 0;
    for (const auto& g : s.groups)
        for (const auto& f : g.fields)
            if (!f.live && f.log_id == log_id)
                ++n;
    return n;
}

}   // namespace

TEST(Px4SessionShellTest, ComparisonLogAndItsSeriesComeBackInAFreshShell)
{
    TempDir    dir("comparison_restore");
    const auto a   = write_log(dir.path("a.ulg"), true);
    const auto b   = write_log(dir.path("b.ulg"), false);
    const auto cfg = make_config(dir);
    save_two_log_session(cfg, a, b);

    Px4Session  saved;
    std::string err;
    ASSERT_TRUE(saved.load(cfg.session_path, err)) << err;
    EXPECT_EQ(saved.comparison_file, b);
    EXPECT_EQ(saved.comparison_time_origin, TimeOrigin::LogStart);
    EXPECT_EQ(count_log_fields(saved, 0), 1u);
    EXPECT_EQ(count_log_fields(saved, 1), 1u);
    EXPECT_NE(read_file(cfg.session_path).find("\"log\": 1"), std::string::npos);

    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());
    EXPECT_TRUE(shell.session_restore_pending());
    ASSERT_TRUE(pump_until_loaded(shell));   // the primary log, then the comparison log
    EXPECT_FALSE(shell.session_restore_pending());
    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_TRUE(shell.comparison_open());
    EXPECT_EQ(shell.comparison_file(), b);
    EXPECT_EQ(shell.comparison_time_origin(), TimeOrigin::LogStart);
    EXPECT_EQ(shell.last_layout_result().missing, 0u);
    EXPECT_EQ(shell.last_layout_result().total, 2u);

    const Px4Session again = shell.capture_session();
    EXPECT_EQ(describe(again.groups), describe(saved.groups));
    EXPECT_EQ(count_log_fields(again, 0), 1u);
    EXPECT_EQ(count_log_fields(again, 1), 1u);
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 2u);
}

TEST(Px4SessionShellTest, MissingComparisonFileSkipsItsSeriesWithOneToast)
{
    TempDir    dir("comparison_missing");
    const auto a   = write_log(dir.path("a.ulg"), true);
    const auto b   = write_log(dir.path("b.ulg"), false);
    const auto cfg = make_config(dir);
    save_two_log_session(cfg, a, b);
    ASSERT_TRUE(fs::remove(b));

    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(pump_until_loaded(shell));

    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_FALSE(shell.comparison_open());
    size_t toasts = 0;
    for (const auto& t : shell.toasts().toasts())
        if (t.title == "Comparison log not available")
            ++toasts;
    EXPECT_EQ(toasts, 1u);
    EXPECT_FALSE(has_toast(shell, "1 of 2 signals not in this log"));
    const Px4Session again = shell.capture_session();
    EXPECT_EQ(count_log_fields(again, 0), 1u);
    EXPECT_EQ(count_log_fields(again, 1), 0u);
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);
}
