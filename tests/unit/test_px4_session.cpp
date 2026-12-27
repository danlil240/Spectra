// Unit tests for the spectra-px4 session file and layout presets (WO-19):
// Px4Session JSON round trip, applying
// groups to a log that lacks some signals, and presets.
//
// Every file lives in a per-test temp directory; nothing touches the real
// config directory and no OS file dialog is opened.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_session.hpp"

#include <spectra/figure.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace spectra::px4;
namespace fs = std::filesystem;

namespace
{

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

void write_file(const std::string& path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary);
    f << text;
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
    a.steps     = true;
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
    EXPECT_TRUE(back.groups[0].fields[0].steps);
    EXPECT_FALSE(back.groups[0].fields[1].steps);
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
    s.manual_offset_s            = 0.75;

    Px4Session  back;
    std::string err;
    ASSERT_TRUE(back.from_json_text(s.to_json_text(), err)) << err;
    EXPECT_FALSE(back.show_flight_modes);
    EXPECT_FALSE(back.show_events);
    EXPECT_DOUBLE_EQ(back.comparison_manual_offset_s, -12.345);
    EXPECT_DOUBLE_EQ(back.manual_offset_s, 0.75);

    // Missing keys in legacy session default to overlays enabled and 0 offset.
    Px4Session legacy;
    ASSERT_TRUE(legacy.from_json_text("{\"version\": 1}", err)) << err;
    EXPECT_TRUE(legacy.show_flight_modes);
    EXPECT_TRUE(legacy.show_events);
    EXPECT_DOUBLE_EQ(legacy.comparison_manual_offset_s, 0.0);
    EXPECT_DOUBLE_EQ(legacy.manual_offset_s, 0.0);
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

// The disk is full when the session is written: the last one stays.
TEST(Px4SessionTest, AFullDiskLeavesTheOldFile)
{
    std::error_code ec;
    if (!fs::exists("/dev/full", ec))
        GTEST_SKIP() << "no /dev/full on this system";
    TempDir    dir("full");
    const auto path = dir.path("px4_session.json");
    Px4Session s;
    s.last_file = "old.ulg";
    std::string err;
    ASSERT_TRUE(s.save(path, err)) << err;

    fs::create_symlink("/dev/full", path + ".tmp", ec);
    ASSERT_FALSE(ec) << ec.message();
    s.last_file = "new.ulg";
    EXPECT_FALSE(s.save(path, err));
    EXPECT_FALSE(err.empty());
    Px4Session back;
    ASSERT_TRUE(back.load(path, err)) << err;
    EXPECT_EQ(back.last_file, "old.ulg");
}

// Every figure of the window, in the order of the tabs.
TEST(Px4SessionTest, TheOtherTabsAreKeptInTheirOrder)
{
    const auto group = [](const char* title)
    {
        AutoPlotField f;
        f.topic = "t";
        f.field = title;
        f.label = title;
        SubplotGroup g;
        g.title = title;
        g.fields.push_back(f);
        return g;
    };
    Px4Session s;
    s.title      = "Second";
    s.groups     = {group("b")};
    s.tab_index  = 1;
    s.other_tabs = {{"First", {group("a")}}, {"Third", {group("c"), group("d")}}};

    Px4Session  back;
    std::string err;
    ASSERT_TRUE(back.from_json_text(s.to_json_text(), err)) << err;
    EXPECT_EQ(describe(back.groups), describe(s.groups));
    const auto tabs = back.tabs();
    ASSERT_EQ(tabs.size(), 3u);
    EXPECT_EQ(back.tab_index, 1u);
    EXPECT_EQ(tabs[0].title, "First");
    EXPECT_EQ(tabs[1].title, "Second");
    EXPECT_EQ(tabs[2].title, "Third");
    EXPECT_EQ(describe(tabs[1].groups), describe(s.groups));
    EXPECT_EQ(describe(tabs[2].groups), describe(s.other_tabs[1].groups));

    // A file from before: one figure, without a name.
    ASSERT_TRUE(back.from_json_text(
        R"({"version": 1, "groups": [{"title": "G", "fields": [{"topic": "t", "field": "a"}]}]})",
        err))
        << err;
    ASSERT_EQ(back.tabs().size(), 1u);
    EXPECT_TRUE(back.tabs()[0].title.empty());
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

TEST(Px4SessionTest, DefaultPathsAreInTheConfigFolder)
{
    const fs::path session = Px4Session::default_path();
    const fs::path presets = Px4Session::default_presets_dir();
    EXPECT_EQ(session.filename(), "px4_session.json");
    EXPECT_EQ(presets.filename(), "presets");
    EXPECT_EQ(session.parent_path(), presets.parent_path());
}
