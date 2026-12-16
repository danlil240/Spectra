// Unit tests for Px4AppShell — CLI parsing, offline ULog open flow,
// and auto-plot / close-all-plots functionality.

#include <gtest/gtest.h>

#include "px4_app_shell.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>

#include "core/layout.hpp"
#include "ui/commands/undo_manager.hpp"
#include "adapters/px4/logs/px4_recent_files.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "ui/app/commands/command_descriptor.hpp"
#include "core/config_paths.hpp"
#include "env_guard.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "shortcut_consistency.hpp"
#endif

#ifdef SPECTRA_USE_IMGUI
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/native_dialog_policy.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace spectra::adapters::px4;

namespace
{

// Menu text for a stored binding: "Ctrl+S" here, "Cmd+S" on macOS.
[[maybe_unused]] std::string shown(const char* binding)
{
    return spectra::Shortcut::from_string(binding).display_string();
}

class ULogBuilder
{
   public:
    ULogBuilder()
    {
        static constexpr uint8_t magic[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35};
        buf_.insert(buf_.end(), std::begin(magic), std::end(magic));
        buf_.push_back(1);
        write_u64(1000);
    }

    void add_format(const std::string& content)
    {
        add_message('F',
                    reinterpret_cast<const uint8_t*>(content.data()),
                    static_cast<uint16_t>(content.size()));
    }

    void add_subscription(uint8_t multi_id, uint16_t msg_id, const std::string& name)
    {
        std::vector<uint8_t> payload;
        payload.push_back(multi_id);
        uint8_t id_bytes[2];
        std::memcpy(id_bytes, &msg_id, 2);
        payload.insert(payload.end(), id_bytes, id_bytes + 2);
        payload.insert(payload.end(), name.begin(), name.end());
        add_message('A', payload.data(), static_cast<uint16_t>(payload.size()));
    }

    void add_data(uint16_t msg_id, uint64_t timestamp, const uint8_t* fields, size_t field_len)
    {
        std::vector<uint8_t> payload;
        uint8_t              id_bytes[2];
        std::memcpy(id_bytes, &msg_id, 2);
        payload.insert(payload.end(), id_bytes, id_bytes + 2);
        uint8_t ts_bytes[8];
        std::memcpy(ts_bytes, &timestamp, 8);
        payload.insert(payload.end(), ts_bytes, ts_bytes + 8);
        payload.insert(payload.end(), fields, fields + field_len);
        add_message('D', payload.data(), static_cast<uint16_t>(payload.size()));
    }

    void add_bytes(const std::vector<uint8_t>& bytes)
    {
        buf_.insert(buf_.end(), bytes.begin(), bytes.end());
    }

    std::string write_to_file(const std::string& path) const
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(buf_.data()),
                  static_cast<std::streamsize>(buf_.size()));
        return path;
    }

   private:
    void add_message(uint8_t type, const uint8_t* payload, uint16_t len)
    {
        uint8_t hdr[3];
        std::memcpy(hdr, &len, 2);
        hdr[2] = type;
        buf_.insert(buf_.end(), hdr, hdr + 3);
        buf_.insert(buf_.end(), payload, payload + len);
    }

    void write_u64(uint64_t value)
    {
        uint8_t bytes[8];
        std::memcpy(bytes, &value, 8);
        buf_.insert(buf_.end(), bytes, bytes + 8);
    }

    std::vector<uint8_t> buf_;
};

std::string temp_path(const std::string& name)
{
    return "/tmp/spectra_px4_shell_" + name + ".ulg";
}

}   // namespace

TEST(Px4AppShellTest, ParseArgsAcceptsUlogAndConnectOptions)
{
    std::string err;
    const char* argv[] = {"spectra-px4",
                          "--ulog",
                          "/tmp/demo.ulg",
                          "--host",
                          "10.0.0.2",
                          "--port",
                          "14550",
                          "--connect",
                          "--window-s",
                          "45.5"};

    Px4AppConfig cfg =
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);

    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.ulog_file, "/tmp/demo.ulg");
    EXPECT_EQ(cfg.host, "10.0.0.2");
    EXPECT_EQ(cfg.port, 14550);
    EXPECT_TRUE(cfg.auto_connect);
    EXPECT_DOUBLE_EQ(cfg.time_window_s, 45.5);
}

TEST(Px4AppShellTest, ParseArgsCompare)
{
    {
        std::string  err;
        const char*  argv[] = {"spectra-px4", "/tmp/a.ulg", "--compare", "/tmp/b.ulg"};
        Px4AppConfig cfg =
            parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
        EXPECT_TRUE(err.empty()) << err;
        EXPECT_EQ(cfg.ulog_file, "/tmp/a.ulg");
        EXPECT_EQ(cfg.compare_file, "/tmp/b.ulg");
    }
    {
        // Nothing to compare with.
        std::string err;
        const char* argv[] = {"spectra-px4", "--compare", "/tmp/b.ulg"};
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
        EXPECT_NE(err.find("--compare"), std::string::npos);
    }
    {
        std::string err;
        const char* argv[] = {"spectra-px4", "/tmp/a.ulg", "--compare"};
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
        EXPECT_NE(err.find("--compare"), std::string::npos);
    }
}

TEST(Px4AppShellTest, ParseArgsLink)
{
    std::string err;
    const char* argv[] = {"spectra-px4",
                          "--link",
                          "tcp:127.0.0.1:5760",
                          "--no-heartbeat",
                          "--no-rate-requests"};
    auto cfg = parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);
    EXPECT_TRUE(err.empty()) << err;
    ASSERT_TRUE(cfg.link.has_value());
    EXPECT_EQ(cfg.link->to_string(), "tcp://127.0.0.1:5760");
    EXPECT_TRUE(cfg.auto_connect);
    EXPECT_FALSE(cfg.send_heartbeat);
    EXPECT_FALSE(cfg.rate_requests);

    const char* plain[] = {"spectra-px4"};
    cfg                 = parse_px4_args(1, const_cast<char**>(plain), err);
    EXPECT_FALSE(cfg.link.has_value());
    EXPECT_FALSE(cfg.send_heartbeat);   // only on request: it holds off a failsafe
    EXPECT_TRUE(cfg.rate_requests);

    const char* with_heartbeat[] = {"spectra-px4", "--heartbeat"};
    cfg                          = parse_px4_args(2, const_cast<char**>(with_heartbeat), err);
    EXPECT_TRUE(cfg.send_heartbeat);
    EXPECT_TRUE(cfg.send_heartbeat_from_cli);

    const char* bad[] = {"spectra-px4", "--link", "tcp://nowhere"};
    parse_px4_args(3, const_cast<char**>(bad), err);
    EXPECT_NE(err.find("tcp://nowhere"), std::string::npos) << err;
}

TEST(Px4AppShellTest, PanelConnectsToTheTypedLinkAndKeepsTheSwitches)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    EXPECT_FALSE(shell.bridge().send_heartbeat());
    EXPECT_TRUE(shell.bridge().rate_requests_allowed());

    auto& panel = *shell.live_panel();
    panel.set_link_text("udpp://:14540");
    panel.request_connect();
    EXPECT_FALSE(shell.bridge().is_active());
    EXPECT_NE(panel.link_error().find("udpp://:14540"), std::string::npos);

    panel.set_link_text("udp://127.0.0.1:0");
    panel.request_connect();
    EXPECT_TRUE(shell.bridge().is_connected());
    EXPECT_TRUE(panel.link_error().empty());
    EXPECT_EQ(shell.plot_manager().bridge(), &shell.bridge());
    panel.request_disconnect();
    shell.shutdown();
}

TEST(Px4AppShellTest, ParseArgsAcceptsChunkedAndBudget)
{
    std::string err;
    const char* argv[] = {"spectra-px4", "--chunked", "--budget", "1024", "a.ulg"};

    Px4AppConfig cfg =
        parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);

    EXPECT_TRUE(err.empty());
    EXPECT_TRUE(cfg.use_chunked);
    EXPECT_EQ(cfg.chunked_memory_budget, 1024u);
    EXPECT_EQ(cfg.ulog_file, "a.ulg");
}

TEST(Px4AppShellTest, ParseArgsRejectsUnknownFlagWithUsage)
{
    std::string err;
    const char* argv[] = {"spectra-px4", "--bogus"};

    parse_px4_args(static_cast<int>(std::size(argv)), const_cast<char**>(argv), err);

    EXPECT_FALSE(err.empty());
    EXPECT_NE(err.find("Usage"), std::string::npos);
    EXPECT_NE(err.find("--bogus"), std::string::npos);
}

TEST(Px4AppShellTest, ParseArgsAcceptsPositionalUlogInAnyCase)
{
    std::string err;
    const char* upper[] = {"spectra-px4", "FLIGHT.ULG"};
    const char* ulog[]  = {"spectra-px4", "x.ulog"};

    EXPECT_EQ(parse_px4_args(2, const_cast<char**>(upper), err).ulog_file, "FLIGHT.ULG");
    EXPECT_EQ(parse_px4_args(2, const_cast<char**>(ulog), err).ulog_file, "x.ulog");
    EXPECT_TRUE(err.empty());
}

TEST(Px4AppShellTest, PanelConnectAttachesBridgeToEveryPlotManagerAndSurvivesFailedOpen)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    ASSERT_NE(shell.live_panel(), nullptr);

    // Port 0: the OS picks a free port, so the test never collides with a
    // real MAVLink listener.
    shell.live_panel()->set_port(0);
    shell.live_panel()->request_connect();

    EXPECT_EQ(shell.plot_manager().bridge(), &shell.bridge());
    EXPECT_EQ(shell.config().port, 0);

    // A failed ULog open clears the plots but must keep the live link.
    EXPECT_FALSE(shell.open_ulog_blocking("/tmp/this_file_should_not_exist_ulog.ulg"));
    EXPECT_EQ(shell.plot_manager().bridge(), &shell.bridge());

    shell.live_panel()->request_disconnect();
    EXPECT_FALSE(shell.bridge().is_connected());
    shell.shutdown();
}

TEST(Px4AppShellTest, OpenUlogLoadsReaderAndPlotManager)
{
    ULogBuilder builder;
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll");
    builder.add_subscription(0, 1, "vehicle_attitude");

    float       roll = 1.25f;
    std::string path = builder.write_to_file(temp_path("open_success"));
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&roll), sizeof(roll));

    // Rewrite with data included.
    path = builder.write_to_file(path);

    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_TRUE(shell.plot_manager().has_ulog_data());

    auto topics = shell.plot_manager().available_topics();
    ASSERT_EQ(topics.size(), 1u);
    EXPECT_EQ(topics[0], "vehicle_attitude");

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, FailedOpenKeepsLoadedPlotState)
{
    ULogBuilder builder;
    builder.add_format("vehicle_local_position:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "vehicle_local_position");

    float x = 3.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&x), sizeof(x));
    std::string path = builder.write_to_file(temp_path("open_then_fail"));

    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    ASSERT_TRUE(shell.plot_manager().has_ulog_data());
    shell.toasts().clear();

    EXPECT_FALSE(shell.open_ulog_blocking("/tmp/this_file_should_not_exist_ulog.ulg"));
    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_EQ(shell.reader().metadata().path, path);
    EXPECT_TRUE(shell.plot_manager().has_ulog_data());
    ASSERT_EQ(shell.plot_manager().available_topics().size(), 1u);
    ASSERT_EQ(shell.toasts().size(), 1u);
    EXPECT_EQ(shell.toasts().toasts().back().kind, spectra::ui::ToastKind::Error);

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, PollSyncsSelectedUlogFieldToCanvasFigure)
{
    ULogBuilder builder;
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll");
    builder.add_subscription(0, 1, "vehicle_attitude");

    float roll1 = 1.25f;
    float roll2 = 2.50f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&roll1), sizeof(roll1));
    builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(&roll2), sizeof(roll2));

    std::string path = builder.write_to_file(temp_path("canvas_sync"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);

    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.plot_manager().add_field("vehicle_attitude", "roll");
    shell.poll();

    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_NE(fig.axes()[0], nullptr);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);

    auto* line = dynamic_cast<spectra::LineSeries*>(fig.axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->label(), "vehicle_attitude.roll");
    ASSERT_EQ(line->point_count(), 2u);
    EXPECT_FLOAT_EQ(line->x_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(line->x_data()[1], 2.0f);
    EXPECT_FLOAT_EQ(line->y_data()[0], 1.25f);
    EXPECT_FLOAT_EQ(line->y_data()[1], 2.50f);

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, FailedOpenKeepsCanvasSeries)
{
    ULogBuilder builder;
    builder.add_format("vehicle_local_position:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "vehicle_local_position");

    float x = 3.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&x), sizeof(x));
    std::string path = builder.write_to_file(temp_path("canvas_clear"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);

    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.plot_manager().add_field("vehicle_local_position", "x");
    shell.poll();

    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);

    EXPECT_FALSE(shell.open_ulog_blocking("/tmp/this_file_should_not_exist_canvas_clear.ulg"));
    shell.poll();

    // The previous log and its series are still there.
    EXPECT_FALSE(shell.empty_state_visible());
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);

    std::remove(path.c_str());
}

namespace
{

std::string write_four_group_ulog(const std::string& name);   // defined further down

// A small valid log whose single sample value is `v`; `name` keeps files apart.
std::string write_value_ulog(const std::string& name, float v)
{
    ULogBuilder builder;
    builder.add_format("vehicle_local_position:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "vehicle_local_position");
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    return builder.write_to_file(temp_path(name));
}

// poll() until the in-flight load has been applied (bounded).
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

}   // namespace

TEST(Px4AppShellTest, AsyncOpenLoadsFieldsAndAutoPlots)
{
    const std::string path = write_four_group_ulog("async_open");

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 1000, .height = 640});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog(path));
    EXPECT_TRUE(shell.loading());
    EXPECT_NE(shell.load_status_text().find("Loading"), std::string::npos);

    ASSERT_TRUE(pump_until_loaded(shell));
    EXPECT_TRUE(shell.load_status_text().empty());
    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_FALSE(shell.plot_manager().available_topics().empty());
    EXPECT_EQ(fig.axes().size(), 4u);   // auto-plot ran

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AsyncFailedOpenKeepsPreviousLogAndRecordsError)
{
    const std::string good = write_value_ulog("async_keep_good", 1.0f);
    const std::string bad  = temp_path("async_keep_bad");
    {
        std::ofstream ofs(bad, std::ios::binary);
        ofs << "not a ulog file at all, just text";
    }

    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.open_ulog_blocking(good));
    shell.toasts().clear();

    ASSERT_TRUE(shell.open_ulog(bad));
    // Still the first log while the job runs.
    EXPECT_EQ(shell.reader().metadata().path, good);
    ASSERT_TRUE(pump_until_loaded(shell));

    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_EQ(shell.reader().metadata().path, good);
    EXPECT_TRUE(shell.plot_manager().has_ulog_data());
    ASSERT_EQ(shell.toasts().size(), 1u);
    EXPECT_EQ(shell.toasts().toasts().back().kind, spectra::ui::ToastKind::Error);

    std::remove(good.c_str());
    std::remove(bad.c_str());
}

TEST(Px4AppShellTest, RapidReopenKeepsOnlyTheLastLog)
{
    const std::string a = write_value_ulog("rapid_a", 1.0f);
    const std::string b = write_value_ulog("rapid_b", 2.0f);

    Px4AppShell shell(Px4AppConfig{});
    for (int i = 0; i < 50; ++i)
    {
        ASSERT_TRUE(shell.open_ulog(a));
        ASSERT_TRUE(shell.open_ulog(b));
    }
    ASSERT_TRUE(pump_until_loaded(shell));

    EXPECT_TRUE(shell.reader().is_open());
    EXPECT_EQ(shell.reader().metadata().path, b);
    // One log was applied, so exactly one "Opened" toast.
    EXPECT_EQ(shell.toasts().size(), 1u);

    std::remove(a.c_str());
    std::remove(b.c_str());
}

TEST(Px4AppShellTest, DestroyingShellDuringLoadCancelsTheJob)
{
    const std::string path = write_four_group_ulog("async_destroy");
    {
        Px4AppShell shell(Px4AppConfig{});
        ASSERT_TRUE(shell.open_ulog(path));
    }   // must join the worker without hanging or crashing
    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Empty state: with nothing loaded the canvas figure has no axes, so the
// viewer shows an "Open ULog" empty state instead of an empty 0-1 plot.
// ---------------------------------------------------------------------------

TEST(Px4AppShellTest, EmptyStateWhenNothingLoaded)
{
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1);   // a default axes, as a fresh figure may have
    shell.set_canvas_figure(&fig);

    EXPECT_TRUE(shell.empty_state_visible());
    shell.poll();
    EXPECT_TRUE(fig.axes().empty());

    // Repeated polls keep the figure empty.
    shell.poll();
    EXPECT_TRUE(fig.axes().empty());
}

TEST(Px4AppShellTest, EmptyStateHiddenOnceUlogIsOpen)
{
    ULogBuilder builder;
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll");
    builder.add_subscription(0, 1, "vehicle_attitude");
    float roll = 0.5f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&roll), sizeof(roll));
    std::string path = builder.write_to_file(temp_path("empty_state_hidden"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    shell.poll();
    ASSERT_TRUE(fig.axes().empty());

    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    EXPECT_FALSE(shell.empty_state_visible());
    // No known auto-plot topics: a single (empty) axes ready for manual fields.
    ASSERT_EQ(fig.axes().size(), 1u);

    shell.plot_manager().add_field("vehicle_attitude", "roll");
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);

    std::remove(path.c_str());
}

#ifdef SPECTRA_USE_IMGUI
// ---------------------------------------------------------------------------
// Nav rail: each PX4 panel appears once (custom items, no registry duplicates).
// ---------------------------------------------------------------------------

TEST(Px4AppShellTest, NavRailListsEachPanelOnce)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    EXPECT_TRUE(shell.nav_rail_visible());

    std::vector<spectra::ui::shell::NavItem> items;
    shell.nav_rail().build_items(items);

    int ulog_items = 0;
    int live_items = 0;
    for (const auto& item : items)
    {
        if (item.is_section_header)
            continue;
        if (item.label == "ULog File")
            ++ulog_items;
        if (item.label == "PX4 Live")
            ++live_items;
    }
    EXPECT_EQ(ulog_items, 1);
    EXPECT_EQ(live_items, 1);

    // S7-39: the domain panels, then the items every app's rail ends with, named
    // as in Spectra and spectra-ros.
    std::vector<std::string> labels;
    for (const auto& item : items)
        if (!item.is_section_header)
            labels.push_back(item.label);
    EXPECT_EQ(
        labels,
        (std::vector<std::string>{"ULog File", "PX4 Live", "Reset Layout", "Settings", "Help"}));
}
#endif

// ---------------------------------------------------------------------------
// AutoPlotUlog: verifies that opening a ULog with known interesting topics
// triggers multi-subplot auto-plot mode.
// ---------------------------------------------------------------------------

TEST(Px4AppShellTest, AutoPlotUlogCreatesSubplotsForKnownTopics)
{
    // Build a ULog with battery_status (voltage_v, current_a) — one of the
    // predefined auto-plot groups.
    ULogBuilder builder;
    // Format: timestamp + two floats
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_subscription(0, 1, "battery_status");

    struct BatRow
    {
        float voltage_v;
        float current_a;
    };
    BatRow row1{12.0f, 5.0f};
    BatRow row2{11.9f, 5.2f};
    BatRow row3{11.8f, 5.3f};
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&row1), sizeof(row1));
    builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(&row2), sizeof(row2));
    builder.add_data(1, 3000000, reinterpret_cast<const uint8_t*>(&row3), sizeof(row3));

    std::string path = builder.write_to_file(temp_path("auto_plot_battery"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);

    ASSERT_TRUE(shell.open_ulog_blocking(path));

    // Auto-plot should be active since battery_status is a known topic.
    // There should be at least one subplot (for battery).
    EXPECT_GE(fig.axes().size(), 1u);

    // Verify at least one axes has a non-empty series (battery voltage/current).
    bool has_battery_series = false;
    for (const auto& ax : fig.axes())
    {
        if (ax && ax->series().size() >= 1)
        {
            has_battery_series = true;
            break;
        }
    }
    EXPECT_TRUE(has_battery_series);

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// AutoPlotUlog: a ULog with no known topics should NOT produce any subplots
// beyond the placeholder empty axes.
// ---------------------------------------------------------------------------

TEST(Px4AppShellTest, AutoPlotUlogNoMatchingTopicsGivesEmptyPlot)
{
    ULogBuilder builder;
    builder.add_format("unknown_topic:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "unknown_topic");

    float x = 1.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&x), sizeof(x));

    std::string path = builder.write_to_file(temp_path("auto_plot_no_match"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);

    ASSERT_TRUE(shell.open_ulog_blocking(path));

    // No auto-plot groups should be created; figure should have 1 placeholder axes.
    ASSERT_EQ(fig.axes().size(), 1u);
    // The placeholder axes has no data series.
    EXPECT_TRUE(fig.axes()[0]->series().empty());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// CloseAllPlots: verifies that close_all_plots() clears auto-plot state and
// reverts to a single empty subplot.
// ---------------------------------------------------------------------------

TEST(Px4AppShellTest, CloseAllPlotsRevertsToSingleEmptySubplot)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_subscription(0, 1, "battery_status");

    struct BatRow
    {
        float voltage_v;
        float current_a;
    };
    BatRow row{12.0f, 5.0f};
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&row), sizeof(row));

    std::string path = builder.write_to_file(temp_path("close_all"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);

    ASSERT_TRUE(shell.open_ulog_blocking(path));
    // After auto-plot there should be at least 1 axes with data.
    EXPECT_GE(fig.axes().size(), 1u);

    // Close all plots.
    shell.close_all_plots();
    shell.poll();

    // Figure should be back to a single empty axes.
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_TRUE(fig.axes()[0]->series().empty());
    // It says how to plot the log that is still open, not "no data" (QA S7-19).
    EXPECT_NE(fig.axes()[0]->title().find("Auto Plot"), std::string::npos)
        << fig.axes()[0]->title();
    EXPECT_EQ(fig.axes()[0]->title().find("no data"), std::string::npos);
    EXPECT_EQ(fig.axes()[0]->get_xlabel(), "");
    // Manual fields should also be gone.
    EXPECT_EQ(shell.plot_manager().field_count(), 0u);

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// CloseAllPlots: manually added fields are also removed.
// ---------------------------------------------------------------------------

TEST(Px4AppShellTest, CloseAllPlotsRemovesManuallyAddedFields)
{
    ULogBuilder builder;
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll");
    builder.add_subscription(0, 1, "vehicle_attitude");

    float roll = 1.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&roll), sizeof(roll));

    std::string path = builder.write_to_file(temp_path("close_all_manual"));

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);

    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.plot_manager().add_field("vehicle_attitude", "roll");
    shell.poll();

    // There should be at least 1 series after adding the field.
    ASSERT_FALSE(fig.axes().empty());
    bool has_series = false;
    for (const auto& ax : fig.axes())
        if (ax && !ax->series().empty())
        {
            has_series = true;
            break;
        }
    EXPECT_TRUE(has_series);

    shell.close_all_plots();
    shell.poll();

    // All fields and series should be gone.
    EXPECT_EQ(shell.plot_manager().field_count(), 0u);
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_TRUE(fig.axes()[0]->series().empty());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Auto-plot layout: four or more groups are tiled so they fit the canvas.
// ---------------------------------------------------------------------------

namespace
{

// ULog with battery_status, vehicle_local_position (altitude + velocity) and
// airspeed: four auto-plot groups.
std::string write_four_group_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v");
    builder.add_format(
        "vehicle_local_position:uint64_t timestamp;float z;float vx;float vy;float vz");
    builder.add_format(
        "airspeed:uint64_t timestamp;float indicated_airspeed_m_s;float true_airspeed_m_s");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_local_position");
    builder.add_subscription(0, 3, "airspeed");

    for (uint64_t t = 1; t <= 3; ++t)
    {
        const float bat[1] = {12.0f - 0.1f * static_cast<float>(t)};
        const float pos[4] = {-1.0f * static_cast<float>(t), 0.5f, 0.25f, -0.1f};
        const float air[2] = {10.0f + static_cast<float>(t), 11.0f + static_cast<float>(t)};
        builder.add_data(1, t * 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, t * 1000000, reinterpret_cast<const uint8_t*>(pos), sizeof(pos));
        builder.add_data(3, t * 1000000, reinterpret_cast<const uint8_t*>(air), sizeof(air));
    }
    return builder.write_to_file(temp_path(name));
}

std::string temp_dir(const std::string& name)
{
    auto dir = std::filesystem::temp_directory_path() / ("spectra_px4_test_" + name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

}   // namespace

TEST(Px4AppShellTest, AutoPlotGridTilesFourOrMoreGroups)
{
    EXPECT_EQ(Px4AppShell::auto_plot_grid(1), std::make_pair(1, 1));
    EXPECT_EQ(Px4AppShell::auto_plot_grid(3), std::make_pair(3, 1));
    EXPECT_EQ(Px4AppShell::auto_plot_grid(4), std::make_pair(2, 2));
    EXPECT_EQ(Px4AppShell::auto_plot_grid(6), std::make_pair(3, 2));
    EXPECT_EQ(Px4AppShell::auto_plot_grid(8), std::make_pair(4, 2));
    EXPECT_EQ(Px4AppShell::auto_plot_grid(9), std::make_pair(3, 3));
    for (int n = 1; n <= 12; ++n)
    {
        const auto [rows, cols] = Px4AppShell::auto_plot_grid(n);
        EXPECT_GE(rows * cols, n) << n;
        EXPECT_LE(rows, 4) << n;
    }
}

TEST(Px4AppShellTest, FourAutoPlotGroupsFitTheCanvas)
{
    const std::string path = write_four_group_ulog("four_groups");

    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 1000, .height = 640});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    ASSERT_EQ(fig.axes().size(), 4u);
    EXPECT_EQ(fig.grid_rows(), 2);
    EXPECT_EQ(fig.grid_cols(), 2);
    for (const auto& ax : fig.axes())
    {
        ASSERT_TRUE(ax);
        EXPECT_FALSE(ax->series().empty());
    }

    // Same layout the window runtime computes for the canvas: the grid must
    // fit the canvas height without scrolling.
    const auto&      st = fig.style();
    spectra::Margins m{st.margin_left, st.margin_right, st.margin_bottom, st.margin_top};
    float            content_h = 0.0f;
    const float      canvas_h  = 600.0f;
    const auto       rects     = spectra::compute_subplot_layout(1000.0f,
                                                       canvas_h,
                                                       fig.grid_rows(),
                                                       fig.grid_cols(),
                                                       m,
                                                       st.min_subplot_height,
                                                       &content_h);
    EXPECT_LE(content_h, canvas_h);
    ASSERT_GE(rects.size(), 4u);
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_GT(rects[i].h, 0.0f);
        EXPECT_LE(rects[i].y + rects[i].h, canvas_h);
    }

    // Closing the plots goes back to a single 1x1 axes.
    shell.close_all_plots();
    shell.poll();
    EXPECT_EQ(fig.grid_rows(), 1);
    EXPECT_EQ(fig.grid_cols(), 1);
    EXPECT_EQ(fig.axes().size(), 1u);

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Recent files store.
// ---------------------------------------------------------------------------

// The store keeps absolute, normalised paths; on Windows that adds the drive
// letter and backslashes, so expectations go through the same transform.
static std::string stored_form(const std::string& p)
{
    return std::filesystem::absolute(std::filesystem::path(p)).lexically_normal().string();
}

TEST(Px4RecentFilesTest, PushMovesToFrontDedupesAndCaps)
{
    Px4RecentFiles recent({}, 3);
    recent.push("/logs/a.ulg");
    recent.push("/logs/b.ulg");
    recent.push("/logs/a.ulg");
    ASSERT_EQ(recent.entries().size(), 2u);
    EXPECT_EQ(recent.entries()[0], stored_form("/logs/a.ulg"));
    EXPECT_EQ(recent.entries()[1], stored_form("/logs/b.ulg"));

    recent.push("/logs/c.ulg");
    recent.push("/logs/d.ulg");
    ASSERT_EQ(recent.entries().size(), 3u);
    EXPECT_EQ(recent.entries()[0], stored_form("/logs/d.ulg"));
    EXPECT_EQ(recent.entries()[2], stored_form("/logs/a.ulg"));

    recent.remove("/logs/c.ulg");
    EXPECT_EQ(recent.entries().size(), 2u);
    recent.clear();
    EXPECT_TRUE(recent.empty());
}

TEST(Px4RecentFilesTest, DefaultsToTenEntriesInSpectraConfigDir)
{
    Px4RecentFiles recent;
    EXPECT_EQ(recent.max_entries(), 10u);
    // Follows the user config dir, which SPECTRA_CONFIG_DIR may redirect
    // (QA runs set it to keep the real config untouched).
    const std::filesystem::path p(Px4RecentFiles::default_path());
    EXPECT_EQ(p, spectra::user_config_dir() / "px4_recent.json");

    // Without overrides that is <home>/.config/spectra.
    spectra::test::EnvGuard spectra_dir{"SPECTRA_CONFIG_DIR"};
    spectra::test::EnvGuard xdg{"XDG_CONFIG_HOME"};
    spectra::test::EnvGuard home{"HOME"};
    spectra_dir.unset();
    xdg.unset();
    home.set((std::filesystem::temp_directory_path() / "px4_recent_home").string());
    const std::filesystem::path d(Px4RecentFiles::default_path());
    EXPECT_EQ(d.filename(), "px4_recent.json");
    EXPECT_EQ(d.parent_path().filename(), "spectra");
    EXPECT_EQ(d.parent_path().parent_path().filename(), ".config");
}

TEST(Px4RecentFilesTest, RelativePathsAreStoredAbsolute)
{
    Px4RecentFiles recent;
    recent.push("flight.ulg");
    ASSERT_EQ(recent.entries().size(), 1u);
    EXPECT_TRUE(std::filesystem::path(recent.entries()[0]).is_absolute());
    EXPECT_EQ(std::filesystem::path(recent.entries()[0]).filename(), "flight.ulg");
}

TEST(Px4RecentFilesTest, PersistsAcrossInstancesWithEscapedPaths)
{
    const std::string dir  = temp_dir("recent_roundtrip");
    const std::string file = dir + "/sub/px4_recent.json";   // parent created on save

    const std::string odd = "/logs/with \"quotes\" and \\backslash\\/x.ulg";
    {
        Px4RecentFiles recent(file);
        recent.push("/logs/one.ulg");
        recent.push(odd);
    }
    Px4RecentFiles loaded(file);
    ASSERT_TRUE(loaded.load());
    ASSERT_EQ(loaded.entries().size(), 2u);
    EXPECT_EQ(loaded.entries()[0], stored_form(odd));
    EXPECT_EQ(loaded.entries()[1], stored_form("/logs/one.ulg"));

    Px4RecentFiles missing(dir + "/does_not_exist.json");
    EXPECT_FALSE(missing.load());
    EXPECT_TRUE(missing.entries().empty());

    std::filesystem::remove_all(dir);
}

TEST(Px4RecentFilesTest, ParseArgsUsesDefaultRecentPath)
{
    const char* argv[] = {"spectra-px4"};
    std::string err;
    const auto  cfg = parse_px4_args(1, const_cast<char**>(argv), err);
    EXPECT_EQ(cfg.recent_files_path, Px4RecentFiles::default_path());
}

TEST(Px4AppShellTest, OpeningUlogRecordsAndPersistsRecentFile)
{
    const std::string dir    = temp_dir("shell_recent");
    const std::string store  = dir + "/px4_recent.json";
    const std::string ulog_a = write_four_group_ulog("recent_a");
    const std::string ulog_b = write_four_group_ulog("recent_b");

    {
        Px4AppConfig cfg;
        cfg.recent_files_path = store;
        Px4AppShell shell(cfg);
        ASSERT_TRUE(shell.init());
        EXPECT_TRUE(shell.recent_files().empty());

        ASSERT_TRUE(shell.open_ulog_blocking(ulog_a));
        ASSERT_TRUE(shell.open_ulog_blocking(ulog_b));
        EXPECT_FALSE(shell.open_ulog_blocking(dir + "/missing.ulg"));   // failures are not recorded
        ASSERT_EQ(shell.recent_files().entries().size(), 2u);
        EXPECT_EQ(shell.recent_files().entries()[0], stored_form(ulog_b));
    }

    // A new session (e.g. after restart) sees the same list.
    Px4AppConfig cfg;
    cfg.recent_files_path = store;
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());
    ASSERT_EQ(shell.recent_files().entries().size(), 2u);
    EXPECT_EQ(shell.recent_files().entries()[0], stored_form(ulog_b));
    EXPECT_EQ(shell.recent_files().entries()[1], stored_form(ulog_a));

    // Re-opening from the list promotes it; an entry whose file is gone is dropped.
    ASSERT_TRUE(shell.open_recent(ulog_a));
    ASSERT_TRUE(pump_until_loaded(shell));
    EXPECT_EQ(shell.recent_files().entries()[0], stored_form(ulog_a));
    std::remove(ulog_b.c_str());
    EXPECT_FALSE(shell.open_recent(ulog_b));
    ASSERT_EQ(shell.recent_files().entries().size(), 1u);
    EXPECT_EQ(shell.recent_files().entries()[0], stored_form(ulog_a));

    std::remove(ulog_a.c_str());
    std::filesystem::remove_all(dir);
}

#ifdef SPECTRA_USE_IMGUI
namespace
{
const spectra::ui::shell::MenuAction* find_action(
    const std::vector<spectra::ui::shell::MenuAction>& items,
    const std::string&                                 label)
{
    for (const auto& a : items)
        if (a.label == label)
            return &a;
    return nullptr;
}

// The main app's commands that the px4 menus point at.  They need a whole window
// context to register for real, so the tests register stand-ins through the
// same register_descriptors() call, which also binds the shortcut strings.
struct SharedCommand
{
    const char* menu;
    const char* item;
    const char* id;
    const char* shortcut;
};

// Same menu and label as in Spectra (S7-39).  Items of a cascade (File >
// Export) are found inside it.
constexpr SharedCommand kSharedCommands[] = {
    {"File", "New Figure", "figure.new", "Ctrl+T"},
    {"File", "Open...", "file.open", "Ctrl+O"},
    {"File", "PNG Image...", "file.export_png", ""},
    {"File", "SVG Image...", "file.export_svg", ""},
    {"File", "Exit", "app.quit", "Ctrl+Q"},
    {"Edit", "Undo", "edit.undo", ""},
    {"Edit", "Redo", "edit.redo", ""},
    {"View", "Crosshair", "view.toggle_crosshair", ""},
    {"Tools", "Measure", "tool.measure", ""},
    {"Tools", "Appearance...", "panel.open_appearance", ""},
    {"Tools", "Command Palette", "app.command_palette", ""},
    {"Help", "Keyboard Shortcuts and Mouse Gestures", "help.shortcuts", "F1"},
    {"Help", "Online Documentation", "help.show", ""},
};

const spectra::ui::shell::MenuAction* find_action_deep(
    const std::vector<spectra::ui::shell::MenuAction>& items,
    const std::string&                                 label)
{
    for (const auto& a : items)
    {
        if (a.label == label)
            return &a;
        if (const auto* inner = find_action_deep(a.submenu, label))
            return inner;
    }
    return nullptr;
}

void register_shared_commands(spectra::CommandRegistry&    registry,
                              spectra::ShortcutManager&    shortcuts,
                              const std::function<void()>& on_quit)
{
    std::vector<spectra::CommandDescriptor> descriptors;
    for (const SharedCommand& cmd : kSharedCommands)
    {
        const bool is_quit = std::string(cmd.id) == "app.quit";
        descriptors.push_back({cmd.id,
                               cmd.item,
                               cmd.shortcut,
                               "App",
                               0,
                               is_quit ? on_quit : std::function<void()>([] {})});
    }
    spectra::register_descriptors(registry, shortcuts, descriptors);
}
}   // namespace

TEST(Px4AppShellTest, MenusPointAtTheMainAppCommandsAndExitAppearsOnce)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());

    spectra::CommandRegistry registry;
    spectra::ShortcutManager shortcuts;
    shortcuts.set_command_registry(&registry);

    // Disabled while no registry can run them.
    const auto* undo = find_action(shell.menu_bar().menu("Edit").items(), "Undo");
    ASSERT_NE(undo, nullptr);
    EXPECT_FALSE(undo->enabled());

    register_shared_commands(registry, shortcuts, [&] { shell.request_shutdown(); });
    shell.register_commands(registry, shortcuts);

    for (const SharedCommand& cmd : kSharedCommands)
    {
        const auto* action = find_action_deep(shell.menu_bar().menu(cmd.menu).items(), cmd.item);
        ASSERT_NE(action, nullptr) << cmd.item;
        EXPECT_EQ(action->command_id, cmd.id);
        EXPECT_NE(registry.find(action->command_id), nullptr) << cmd.id;
        EXPECT_TRUE(action->enabled()) << cmd.item;
    }

    const auto& file = shell.menu_bar().menu("File").items();
    EXPECT_EQ(
        std::count_if(file.begin(), file.end(), [](const auto& a) { return a.label == "Exit"; }),
        1);
    const auto commands = registry.all_commands();
    EXPECT_EQ(std::count_if(commands.begin(),
                            commands.end(),
                            [](const auto* c) { return c->label == "Exit"; }),
              1);

    // Clicking Exit runs app.quit.
    find_action(file, "Exit")->on_click();
    EXPECT_TRUE(shell.shutdown_requested());

    shell.unregister_commands();
    EXPECT_NE(registry.find("app.quit"), nullptr);   // not the px4 shell's to remove
}

// QA S7-27: the docs said the --window-s default was 30 while --help and the code use 60.
TEST(Px4AppShellTest, DocsGiveTheWindowDefaultTheCodeUses)
{
    std::ifstream in(std::filesystem::path(SPECTRA_SOURCE_DIR) / "docs/px4-adapter.html");
    ASSERT_TRUE(in.good());
    const std::string html{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const size_t      row = html.find("<code>--window-s SEC</code>");
    ASSERT_NE(row, std::string::npos);
    const size_t row_end = html.find("</tr>", row);
    const size_t cell    = html.rfind("<code>", row_end);
    ASSERT_GT(cell, row);
    const double documented = std::stod(html.substr(cell + 6));
    EXPECT_DOUBLE_EQ(documented, spectra::adapters::px4::Px4AppConfig{}.time_window_s);
}

// The stand-ins above are only meaningful if the main app registers these ids.
TEST(Px4AppShellTest, SharedCommandIdsExistInTheMainApp)
{
    const std::filesystem::path dir =
        std::filesystem::path(SPECTRA_SOURCE_DIR) / "src/ui/app/commands";
    std::string sources;
    for (const auto& entry : std::filesystem::directory_iterator(dir))
    {
        std::ifstream in(entry.path());
        sources.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    for (const SharedCommand& cmd : kSharedCommands)
        EXPECT_NE(sources.find('"' + std::string(cmd.id) + '"'), std::string::npos) << cmd.id;
}

TEST(Px4AppShellTest, FileMenuListsRecentFiles)
{
    const std::string dir  = temp_dir("menu_recent");
    const std::string ulog = write_four_group_ulog("menu_recent");

    Px4AppConfig cfg;
    cfg.recent_files_path = dir + "/px4_recent.json";
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());

    auto&       file   = shell.menu_bar().menu("File");
    const auto* recent = find_action(file.items(), "Open Recent");
    ASSERT_NE(recent, nullptr);
    ASSERT_EQ(recent->submenu.size(), 3u);   // "No Recent Files", separator, "Clear"
    EXPECT_EQ(recent->submenu[0].label, "No Recent Files");
    EXPECT_FALSE(recent->submenu[0].enabled());

    ASSERT_TRUE(shell.open_ulog_blocking(ulog));
    shell.poll();   // menu is rebuilt outside of menu drawing
    recent = find_action(file.items(), "Open Recent");
    ASSERT_NE(recent, nullptr);
    ASSERT_EQ(recent->submenu.size(), 3u);
    EXPECT_EQ(recent->submenu[0].label, std::filesystem::path(ulog).filename().string());
    EXPECT_TRUE(static_cast<bool>(recent->submenu[0].on_click));
    EXPECT_EQ(recent->submenu[2].label, "Clear Recent Files");
    EXPECT_TRUE(recent->submenu[2].enabled());

    recent->submenu[2].on_click();
    shell.poll();
    EXPECT_TRUE(shell.recent_files().empty());
    recent = find_action(file.items(), "Open Recent");
    EXPECT_EQ(recent->submenu[0].label, "No Recent Files");

    std::remove(ulog.c_str());
    std::filesystem::remove_all(dir);
}

// S7-39: Ctrl+O ran px4's Open ULog... although Spectra's Open... (shown on
// the same key in File) declares it.  Ctrl+O is now Open... in every app; a
// ULog opened that way (or from the start page) loads in the px4 shell.
TEST(Px4AppShellTest, CtrlOIsOpenAndCtrlQQuits)
{
    constexpr int kKeyO = 79, kKeyQ = 81, kPress = 1, kModCtrl = 0x2;

    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());

    spectra::CommandRegistry registry;
    spectra::ShortcutManager shortcuts;
    shortcuts.set_command_registry(&registry);
    shortcuts.register_defaults();

    // Before registration the menu must not advertise unbound shortcuts.
    const auto& resolve = shell.menu_bar().shortcut_resolver();
    const auto* open    = find_action(shell.menu_bar().menu("File").items(), "Open...");
    const auto* ulog    = find_action(shell.menu_bar().menu("File").items(), "Open ULog...");
    const auto* quit    = find_action(shell.menu_bar().menu("File").items(), "Exit");
    ASSERT_NE(open, nullptr);
    ASSERT_NE(ulog, nullptr);
    ASSERT_NE(quit, nullptr);
    EXPECT_EQ(resolve(open->command_id), "");
    EXPECT_FALSE(shortcuts.on_key(kKeyO, kPress, kModCtrl));

    register_shared_commands(registry, shortcuts, [&] { shell.request_shutdown(); });
    shell.register_commands(registry, shortcuts);
    EXPECT_EQ(open->command_id, "file.open");
    EXPECT_EQ(resolve(open->command_id), shown("Ctrl+O"));
    EXPECT_EQ(shortcuts.command_for_shortcut(spectra::Shortcut::from_string("Ctrl+O")),
              "file.open");
    EXPECT_NE(registry.find(ulog->command_id), nullptr);   // still in the palette
    EXPECT_EQ(resolve(ulog->command_id), "");
    EXPECT_EQ(quit->command_id, "app.quit");
    EXPECT_EQ(resolve(quit->command_id), shown("Ctrl+Q"));
    EXPECT_EQ(registry.find("px4.app.quit"), nullptr);

    EXPECT_FALSE(shell.shutdown_requested());
    EXPECT_TRUE(shortcuts.on_key(kKeyQ, kPress, kModCtrl));
    EXPECT_TRUE(shell.shutdown_requested());

    shell.unregister_commands();
    EXPECT_EQ(shortcuts.command_for_shortcut(spectra::Shortcut::from_string("Ctrl+O")),
              "file.open");   // the main app's, not px4's to remove
    EXPECT_EQ(registry.find("px4.file.open_ulog"), nullptr);
}

// The window title names the open log ("flight.ulg — Spectra PX4"); it was
// the core's "Figure 1 — Spectra".
TEST(Px4AppShellTest, WindowTitleNamesTheOpenLog)
{
    const std::string log = write_four_group_ulog("window_title");
    Px4AppShell       shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    EXPECT_EQ(shell.window_document_name(), "");
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    EXPECT_EQ(shell.window_document_name(), std::filesystem::path(log).filename().string());
    std::remove(log.c_str());
}

// The window's open path (Open... on Ctrl+O, the start page) opens a ULog in
// the px4 shell and passes any other file on.
TEST(Px4AppShellTest, AppFileOpenLoadsUlogsInTheShell)
{
    const std::string log = write_four_group_ulog("app_file_open");

    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    std::vector<std::string> passed_on;
    auto                     open = shell.app_file_open(
        [&passed_on](const std::string& path)
        {
            passed_on.push_back(path);
            return true;
        });

    EXPECT_TRUE(open("/data/run.csv"));
    EXPECT_EQ(passed_on, std::vector<std::string>{"/data/run.csv"});

    EXPECT_TRUE(open(log));
    EXPECT_EQ(passed_on.size(), 1u);
    ASSERT_TRUE(pump_until_loaded(shell));
    EXPECT_TRUE(shell.reader().is_open());

    // Without a main-app path other files are not handled.
    EXPECT_FALSE(shell.app_file_open(nullptr)("/data/run.csv"));
    std::remove(log.c_str());
}

// S7-39: one key runs one command, and spectra-px4 uses Spectra's key for
// every action the two share.
TEST(Px4AppShellTest, ShortcutsAgreeWithTheMainApp)
{
    spectra::test::MainAppWindow       window;
    const spectra::test::ShortcutTable spectra_keys(window.commands(), window.shortcuts());
    Px4AppShell                        shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    shell.register_commands(window.commands(), window.shortcuts());
    Px4AppShell::hide_core_commands(window.commands(), window.shortcuts());

    const auto equivalents = Px4AppShell::core_command_equivalents();
    EXPECT_EQ(
        spectra::test::shortcut_table_problems(window.commands(), window.shortcuts(), equivalents),
        std::vector<std::string>{});
    EXPECT_EQ(spectra::test::shortcut_disagreements(spectra_keys.commands,
                                                    spectra_keys.keys,
                                                    window.commands(),
                                                    window.shortcuts(),
                                                    equivalents),
              std::vector<std::string>{});

    // Every px4 menu item that runs a command runs one this window has.
    for (const std::string& name : shell.menu_bar().menu_names())
    {
        std::vector<const spectra::ui::shell::MenuAction*> stack;
        for (const auto& item : shell.menu_bar().menu(name).items())
            stack.push_back(&item);
        while (!stack.empty())
        {
            const auto* item = stack.back();
            stack.pop_back();
            for (const auto& sub : item->submenu)
                stack.push_back(&sub);
            if (!item->command_id.empty())
            {
                EXPECT_NE(window.commands().find(item->command_id), nullptr)
                    << name << " > " << item->label << " (" << item->command_id << ")";
            }
        }
    }
    shell.unregister_commands();
}

// S7-39: the same top-level menus, in the same order, as Spectra and spectra-ros.
TEST(Px4AppShellTest, MenuBarFollowsTheSharedSkeleton)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    EXPECT_EQ(
        shell.menu_bar().menu_names(),
        (std::vector<std::string>{"File", "Edit", "View", "Plot", "Connection", "Tools", "Help"}));
    const auto* about = find_action(shell.menu_bar().menu("Help").items(), "About Spectra PX4");
    ASSERT_NE(about, nullptr);
    EXPECT_EQ(about->command_id, "px4.help.about");
}

// Closing the window frees its command registry and shortcut manager before
// the px4 shell shuts down; forget_commands() must drop them untouched
// (unregister_commands() on them was a use-after-free, a crash on Windows).
TEST(Px4AppShellTest, ForgetCommandsAfterTheWindowContextIsGone)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    {
        auto registry  = std::make_unique<spectra::CommandRegistry>();
        auto shortcuts = std::make_unique<spectra::ShortcutManager>();
        shortcuts->set_command_registry(registry.get());
        shell.register_commands(*registry, *shortcuts);
        EXPECT_NE(registry->find("px4.file.open_ulog"), nullptr);
    }   // the window's context goes away
    shell.forget_commands();
    const auto& resolve = shell.menu_bar().shortcut_resolver();
    EXPECT_EQ(resolve("px4.file.open_ulog"), "");
    shell.run_command("app.quit");   // no registry: a no-op
    EXPECT_FALSE(shell.shutdown_requested());
    shell.unregister_commands();   // nothing left to unregister
}
#endif

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

// New figures and split panes: each figure keeps its own plots and new fields
// go to the figure the user is looking at.
TEST(Px4AppShellTest, FieldsGoToTheActiveFigureAndClosedFiguresDropTheirPlots)
{
    ULogBuilder builder;
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll;float pitch");
    builder.add_subscription(0, 1, "vehicle_attitude");
    const float row1[2] = {1.0f, 2.0f};
    const float row2[2] = {3.0f, 4.0f};
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(row1), sizeof(row1));
    builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(row2), sizeof(row2));
    const std::string path = builder.write_to_file(temp_path("multi_figure"));

    spectra::FigureRegistry registry;
    const spectra::FigureId id1 =
        registry.register_figure(std::make_unique<spectra::Figure>(spectra::FigureConfig{}));
    const spectra::FigureId id2 =
        registry.register_figure(std::make_unique<spectra::Figure>(spectra::FigureConfig{}));
    spectra::Figure* fig1 = registry.get(id1);
    spectra::Figure* fig2 = registry.get(id2);
    fig2->subplot(1, 1, 1);   // "New Figure" starts with one empty axes

    spectra::FigureId active = id1;
    Px4AppShell       shell(Px4AppConfig{});
    shell.set_canvas_figure(fig1);
    shell.set_figure_source(&registry, [&active]() { return active; });

    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.close_all_plots();   // the fixture has no auto-plot topics
    shell.plot_manager().add_field("vehicle_attitude", "roll");
    shell.poll();
    EXPECT_EQ(shell.target_figure(), fig1);

    // Switch to the second figure: its plot set starts empty and the first
    // figure's series are left alone.
    active = id2;
    shell.poll();
    EXPECT_EQ(shell.target_figure(), fig2);
    EXPECT_EQ(shell.plotted_figure_count(), 2u);
    EXPECT_TRUE(shell.plot_manager().has_ulog_data());
    EXPECT_EQ(shell.plot_manager().field_count(), 0u);
    ASSERT_EQ(fig2->axes().size(), 1u);
    EXPECT_TRUE(fig2->axes()[0]->series().empty());

    shell.plot_manager().add_field("vehicle_attitude", "pitch");
    shell.poll();

    ASSERT_EQ(fig1->axes().size(), 1u);
    ASSERT_EQ(fig1->axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig1->axes()[0]->series()[0]->label(), "vehicle_attitude.roll");
    ASSERT_EQ(fig2->axes().size(), 1u);
    ASSERT_EQ(fig2->axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig2->axes()[0]->series()[0]->label(), "vehicle_attitude.pitch");

    // Close All Plots only clears the active figure.
    shell.close_all_plots();
    shell.poll();
    EXPECT_TRUE(fig2->axes()[0]->series().empty());
    EXPECT_EQ(fig1->axes()[0]->series().size(), 1u);

    // Closing the second figure drops its plot set; plots go back to the first.
    registry.unregister_figure(id2);
    active = id1;
    shell.poll();
    EXPECT_EQ(shell.plotted_figure_count(), 1u);
    EXPECT_EQ(shell.target_figure(), fig1);
    EXPECT_EQ(shell.plot_manager().field_count(), 1u);

    std::remove(path.c_str());
}

// Drag and drop from the ULog panel: a field or a whole topic lands in the
// dropped-on figure; on an auto-plot it joins the subplot under the cursor.
TEST(Px4AppShellTest, DroppedFieldsAndTopicsArePlottedWhereTheyLand)
{
    ULogBuilder builder;
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll;float pitch");
    builder.add_format(
        "battery_status:uint64_t timestamp;float voltage_v;float current_a;float spare");
    builder.add_subscription(0, 1, "vehicle_attitude");
    builder.add_subscription(0, 2, "battery_status");
    const float att[2] = {1.0f, 2.0f};
    const float bat[3] = {16.0f, 3.0f, 7.0f};
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(att), sizeof(att));
    builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(att), sizeof(att));
    builder.add_data(2, 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
    builder.add_data(2, 2000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
    const std::string path = builder.write_to_file(temp_path("drop_fields"));

    spectra::FigureRegistry registry;
    const spectra::FigureId id1 =
        registry.register_figure(std::make_unique<spectra::Figure>(spectra::FigureConfig{}));
    const spectra::FigureId id2 =
        registry.register_figure(std::make_unique<spectra::Figure>(spectra::FigureConfig{}));
    spectra::Figure* fig1 = registry.get(id1);
    spectra::Figure* fig2 = registry.get(id2);
    fig2->subplot(1, 1, 1);

    Px4AppShell shell(Px4AppConfig{});
    shell.set_canvas_figure(fig1);
    shell.set_figure_source(&registry, [id1]() { return id1; });
    ASSERT_TRUE(shell.open_ulog_blocking(path));   // auto-plots the Battery group into fig1
    shell.poll();
    ASSERT_EQ(fig1->axes().size(), 2u);   // battery voltage, battery current
    ASSERT_EQ(fig1->axes()[0]->series().size(), 1u);

    // A field dropped on the auto-plot subplot joins it.
    EXPECT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll"), fig1, 0));
    shell.poll();
    ASSERT_EQ(fig1->axes()[0]->series().size(), 2u);
    EXPECT_EQ(fig1->axes()[0]->series()[1]->label(), "vehicle_attitude.roll");

    // A whole topic dropped on the second (non-active) figure adds every
    // field but the timestamp, without touching the first figure.
    EXPECT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", ""), fig2, 0));
    shell.poll();
    ASSERT_EQ(fig2->axes().size(), 1u);
    ASSERT_EQ(fig2->axes()[0]->series().size(), 2u);
    EXPECT_EQ(fig2->axes()[0]->series()[0]->label(), "vehicle_attitude.roll");
    EXPECT_EQ(fig2->axes()[0]->series()[1]->label(), "vehicle_attitude.pitch");
    EXPECT_EQ(fig1->axes()[0]->series().size(), 2u);

    // Unknown topics plot nothing, and say why.
    shell.toasts().clear();
    EXPECT_FALSE(shell.drop_field(make_field_drag_payload("no_such_topic", ""), fig2, 0));
    EXPECT_EQ(shell.toasts().size(), 1u);

    // A double-clicked field joins the subplot last clicked in the active
    // figure; with none selected, or with Shift, it gets its own subplot.
    EXPECT_EQ(shell.selected_subplot(), -1);
    shell.select_subplot(fig1, 1);
    EXPECT_EQ(shell.selected_subplot(), 1);
    EXPECT_TRUE(shell.activate_field(make_field_drag_payload("vehicle_attitude", "pitch")));
    shell.poll();
    ASSERT_EQ(fig1->axes().size(), 2u) << "no new subplot, no reflow";
    ASSERT_EQ(fig1->axes()[1]->series().size(), 2u);
    EXPECT_EQ(fig1->axes()[1]->series()[1]->label(), "vehicle_attitude.pitch");
    // A selection in another figure does not apply to the active one.
    shell.select_subplot(fig2, 0);
    EXPECT_EQ(shell.selected_subplot(), -1);
    shell.select_subplot(fig1, 0);
    EXPECT_TRUE(shell.activate_field(make_field_drag_payload("battery_status", "spare"), true));
    shell.poll();
    EXPECT_EQ(fig1->axes().size(), 3u) << "Shift makes a subplot of its own";

    std::remove(path.c_str());
}

// Opening another log while a different figure is active must not leave the
// first figure's auto-plot showing the previous flight's samples.
TEST(Px4AppShellTest, OpeningAnotherLogRefreshesAutoPlotsInOtherFigures)
{
    auto write_battery_log = [](const std::string& name, float voltage)
    {
        ULogBuilder builder;
        builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
        builder.add_subscription(0, 1, "battery_status");
        const float row[2] = {voltage, 3.0f};
        builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(row), sizeof(row));
        builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(row), sizeof(row));
        return builder.write_to_file(temp_path(name));
    };
    const std::string first  = write_battery_log("reload_first", 16.0f);
    const std::string second = write_battery_log("reload_second", 12.0f);

    spectra::FigureRegistry registry;
    const spectra::FigureId id1 =
        registry.register_figure(std::make_unique<spectra::Figure>(spectra::FigureConfig{}));
    const spectra::FigureId id2 =
        registry.register_figure(std::make_unique<spectra::Figure>(spectra::FigureConfig{}));
    spectra::Figure* fig1 = registry.get(id1);
    registry.get(id2)->subplot(1, 1, 1);

    spectra::FigureId active = id1;
    Px4AppShell       shell(Px4AppConfig{});
    shell.set_canvas_figure(fig1);
    shell.set_figure_source(&registry, [&active]() { return active; });

    ASSERT_TRUE(shell.open_ulog_blocking(first));   // auto-plots the Battery group into fig1
    shell.poll();
    ASSERT_EQ(fig1->axes().size(), 2u);   // battery voltage and current
    ASSERT_FALSE(fig1->axes()[0]->series().empty());
    auto* voltage = dynamic_cast<spectra::LineSeries*>(fig1->axes()[0]->series()[0].get());
    ASSERT_NE(voltage, nullptr);
    ASSERT_FALSE(voltage->y_data().empty());
    EXPECT_FLOAT_EQ(voltage->y_data()[0], 16.0f);

    active = id2;
    shell.poll();
    ASSERT_TRUE(shell.open_ulog_blocking(second));
    shell.poll();

    ASSERT_EQ(fig1->axes().size(), 2u);
    ASSERT_FALSE(fig1->axes()[0]->series().empty());
    voltage = dynamic_cast<spectra::LineSeries*>(fig1->axes()[0]->series()[0].get());
    ASSERT_NE(voltage, nullptr);
    ASSERT_FALSE(voltage->y_data().empty());
    EXPECT_FLOAT_EQ(voltage->y_data()[0], 12.0f);

    std::remove(first.c_str());
    std::remove(second.c_str());
}

// ---------------------------------------------------------------------------
// Auto-plot units, X linking and toasts (WO-04).
// ---------------------------------------------------------------------------

namespace
{

std::string write_units_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format(
        "vehicle_attitude_setpoint:uint64_t timestamp;float roll_body;float pitch_body;float "
        "yaw_body");
    builder.add_format("vehicle_local_position:uint64_t timestamp;float z");
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_subscription(0, 1, "vehicle_attitude_setpoint");
    builder.add_subscription(0, 2, "vehicle_local_position");
    builder.add_subscription(0, 3, "battery_status");
    for (uint64_t i = 0; i < 3; ++i)
    {
        const float att[3] = {0.5f, 0.0f, 0.0f};
        builder.add_data(1,
                         1000000 + i * 1000000,
                         reinterpret_cast<const uint8_t*>(att),
                         sizeof(att));
        const float z = -10.0f - static_cast<float>(i);
        builder.add_data(2, 1000000 + i * 1000000, reinterpret_cast<const uint8_t*>(&z), sizeof(z));
        const float bat[2] = {12.0f, 5.0f};
        builder.add_data(3,
                         1000000 + i * 1000000,
                         reinterpret_cast<const uint8_t*>(bat),
                         sizeof(bat));
    }
    return builder.write_to_file(temp_path(name));
}

const spectra::LineSeries* find_line(const spectra::Figure& fig, const std::string& label)
{
    for (const auto& ax : fig.axes())
        if (ax)
            for (const auto& s : ax->series())
                if (auto* l = dynamic_cast<const spectra::LineSeries*>(s.get());
                    l && l->label() == label)
                    return l;
    return nullptr;
}

}   // namespace

TEST(Px4AppShellTest, AutoPlotConvertsAttitudeSetpointToDegrees)
{
    const std::string path = write_units_ulog("units_att");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    const auto* roll = find_line(fig, "roll sp");
    ASSERT_NE(roll, nullptr);
    ASSERT_FALSE(roll->y_data().empty());
    EXPECT_NEAR(roll->y_offset() + roll->y_data()[0], 28.65, 0.01);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AutoPlotAltitudeIsNegatedNedZ)
{
    const std::string path = write_units_ulog("units_alt");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    const auto* alt = find_line(fig, "altitude (−z)");
    ASSERT_NE(alt, nullptr);
    ASSERT_EQ(alt->y_data().size(), 3u);
    EXPECT_NEAR(alt->y_offset() + alt->y_data()[0], 10.0, 1e-4);
    EXPECT_NEAR(alt->y_offset() + alt->y_data()[2], 12.0, 1e-4);
    std::remove(path.c_str());
}

// Close All Plots wiped the layout and Ctrl+Z could not bring it back (QA S7-17).
TEST(Px4AppShellTest, CloseAllPlotsIsUndoneAndRedone)
{
    const std::string    path = write_units_ulog("close_all_undo");
    spectra::UndoManager undo;
    Px4AppShell          shell(Px4AppConfig{});
    spectra::Figure      fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    shell.set_undo_manager(&undo);
    ASSERT_TRUE(shell.open_ulog_blocking(path));   // auto plot

    std::vector<std::string> titles;
    for (const auto& g : shell.capture_session().groups)
        titles.push_back(g.title);
    ASSERT_GE(titles.size(), 2u);

    shell.close_all_plots();
    EXPECT_TRUE(shell.capture_session().groups.empty());
    ASSERT_TRUE(undo.can_undo());
    EXPECT_EQ(undo.undo_description(), "Close All Plots");

    ASSERT_TRUE(undo.undo());
    std::vector<std::string> back;
    for (const auto& g : shell.capture_session().groups)
        back.push_back(g.title);
    EXPECT_EQ(back, titles);
    EXPECT_EQ(fig.axes().size(), titles.size());

    ASSERT_TRUE(undo.redo());
    EXPECT_TRUE(shell.capture_session().groups.empty());
    EXPECT_FALSE(undo.can_redo());
    shell.set_undo_manager(nullptr);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AutoPlotSplitsBatteryVoltageAndCurrent)
{
    const std::string path = write_units_ulog("units_bat");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    const auto* v = find_line(fig, "voltage (V)");
    const auto* a = find_line(fig, "current (A)");
    ASSERT_NE(v, nullptr);
    ASSERT_NE(a, nullptr);
    bool same_axes = false;
    for (const auto& ax : fig.axes())
    {
        bool has_v = false, has_a = false;
        for (const auto& s : ax->series())
        {
            has_v = has_v || s.get() == v;
            has_a = has_a || s.get() == a;
        }
        same_axes = same_axes || (has_v && has_a);
    }
    EXPECT_FALSE(same_axes);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AutoPlotAxesAreXLinkedUntilToggledOff)
{
    const std::string path = write_units_ulog("link_x");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    ASSERT_GE(fig.axes().size(), 2u);
    EXPECT_TRUE(shell.link_x());
    for (const auto& ax : fig.axes())
        EXPECT_TRUE(shell.axis_link_manager().is_linked(ax.get()));

    shell.set_link_x(false);
    for (const auto& ax : fig.axes())
        EXPECT_FALSE(shell.axis_link_manager().is_linked(ax.get()));

    shell.set_link_x(true);
    for (const auto& ax : fig.axes())
        EXPECT_TRUE(shell.axis_link_manager().is_linked(ax.get()));
    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Subplot groups: the shell tracks the series it created (WO-15).
// ---------------------------------------------------------------------------

namespace
{

// battery_status (an Auto Plot preset, two groups) plus vehicle_attitude.
std::string write_groups_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format("vehicle_attitude:uint64_t timestamp;float roll;float pitch");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_attitude");
    for (uint64_t i = 1; i <= 3; ++i)
    {
        const float bat[2] = {12.0f, 5.0f};
        const float att[2] = {0.1f * static_cast<float>(i), 0.2f};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, i * 1000000, reinterpret_cast<const uint8_t*>(att), sizeof(att));
    }
    return builder.write_to_file(temp_path(name));
}

std::vector<std::string> series_labels(const spectra::Figure& fig)
{
    std::vector<std::string> out;
    for (const auto& ax : fig.axes())
        if (ax)
            for (const auto& s : ax->series())
                out.push_back(s->label());
    return out;
}

}   // namespace

TEST(Px4AppShellTest, DoubleClickAddsANewGroupAndKeepsTheFirstUnchanged)
{
    const std::string path = write_groups_ulog("groups_add");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    const size_t groups_before = fig.axes().size();
    ASSERT_GE(groups_before, 1u);
    const auto first_before = series_labels(fig);
    const auto first_count  = fig.axes()[0]->series().size();
    const auto first_title  = fig.axes()[0]->title();

    // The double-click path: no subplot under the cursor.
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll")));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), groups_before + 1);
    EXPECT_EQ(fig.axes()[0]->series().size(), first_count);
    EXPECT_EQ(fig.axes()[0]->title(), first_title);
    ASSERT_EQ(fig.axes().back()->series().size(), 1u);
    EXPECT_EQ(fig.axes().back()->series()[0]->label(), "vehicle_attitude.roll");

    // A field that is already plotted is not added twice.
    EXPECT_FALSE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll")));
    shell.poll();
    EXPECT_EQ(fig.axes().size(), groups_before + 1);

    // The labels of the earlier groups are still there, in order.
    const auto after = series_labels(fig);
    ASSERT_EQ(after.size(), first_before.size() + 1);
    for (size_t i = 0; i < first_before.size(); ++i)
        EXPECT_EQ(after[i], first_before[i]);

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, ForeignSeriesSurvivesSyncFrames)
{
    const std::string path = write_groups_ulog("groups_foreign");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    spectra::Axes&            ax    = *fig.axes()[0];
    const size_t              owned = ax.series().size();
    auto&                     mine  = ax.line();
    const std::vector<double> x{0.0, 1.0};
    const std::vector<float>  y{1.0f, 2.0f};
    mine.set_x(std::span<const double>(x));
    mine.set_y(std::span<const float>(y));
    mine.label("transform result");
    const spectra::Series* mine_ptr = &mine;

    shell.poll();
    shell.poll();

    ASSERT_EQ(fig.axes()[0]->series().size(), owned + 1);
    bool found = false;
    for (const auto& s : fig.axes()[0]->series())
        found = found || s.get() == mine_ptr;
    EXPECT_TRUE(found);

    // A new group (grid change) keeps it too.
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "pitch")));
    shell.poll();
    found = false;
    for (const auto& s : fig.axes()[0]->series())
        found = found || s.get() == mine_ptr;
    EXPECT_TRUE(found);

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, CloseAllThenAutoPlotMatchesAFreshOpenAndKeepsManualGroups)
{
    const std::string path = write_groups_ulog("groups_close_auto");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    const auto fresh      = series_labels(fig);
    const auto fresh_axes = fig.axes().size();
    ASSERT_FALSE(fresh.empty());

    shell.close_all_plots();
    shell.poll();
    EXPECT_TRUE(series_labels(fig).empty());

    shell.auto_plot_ulog();
    shell.poll();
    EXPECT_EQ(series_labels(fig), fresh);
    EXPECT_EQ(fig.axes().size(), fresh_axes);

    // Auto Plot again adds nothing: every preset field is already plotted.
    shell.auto_plot_ulog();
    shell.poll();
    EXPECT_EQ(series_labels(fig), fresh);

    // A manual group survives Auto Plot after Close All.
    shell.close_all_plots();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("vehicle_attitude", "roll")));
    shell.auto_plot_ulog();
    shell.poll();
    ASSERT_EQ(fig.axes().size(), fresh_axes + 1);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series()[0]->label(), "vehicle_attitude.roll");

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AxesTitleChangedAfterCreationSurvivesSyncFrames)
{
    const std::string path = write_groups_ulog("groups_title");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    fig.axes()[0]->title("my title");
    fig.axes()[0]->grid(false);
    shell.poll();
    shell.poll();
    EXPECT_EQ(fig.axes()[0]->title(), "my title");
    EXPECT_FALSE(fig.axes()[0]->grid_enabled());

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, FailedOpenQueuesOneErrorToastAndLeavesNoStatusError)
{
    Px4AppShell shell(Px4AppConfig{});
    EXPECT_FALSE(shell.open_ulog_blocking("/tmp/this_file_should_not_exist_ulog.ulg"));
    EXPECT_TRUE(shell.last_open_error().empty());
    ASSERT_EQ(shell.toasts().size(), 1u);
    EXPECT_EQ(shell.toasts().toasts().front().kind, spectra::ui::ToastKind::Error);
}

// The reason was cut off in a one-line toast title, only the name the user typed
// was shown, and the ULog panel said nothing (QA S7-23).
TEST(Px4AppShellTest, FailedOpenNamesTheAbsolutePathInTheToastDetailAndThePanel)
{
    Px4AppShell shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());   // creates the ULog panel
    EXPECT_FALSE(shell.open_ulog_blocking("relative/missing_s723.ulg"));
    ASSERT_FALSE(shell.toasts().empty());
    const auto&       toast = shell.toasts().toasts().back();
    const std::string abs =
        (std::filesystem::current_path() / "relative" / "missing_s723.ulg").string();
    EXPECT_EQ(toast.title, "Could not open missing_s723.ulg");
    EXPECT_EQ(toast.detail, "No such file: " + abs);
    ASSERT_NE(shell.file_panel(), nullptr);
    EXPECT_NE(shell.file_panel()->load_error().find(abs), std::string::npos);

    // A log that opens clears the panel's message.
    const std::string path = write_units_ulog("s723_ok");
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    EXPECT_TRUE(shell.file_panel()->load_error().empty());
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, SuccessfulOpenQueuesOpenedToast)
{
    const std::string path = write_units_ulog("toast_ok");
    Px4AppShell       shell(Px4AppConfig{});
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    ASSERT_EQ(shell.toasts().size(), 1u);
    EXPECT_EQ(shell.toasts().toasts().front().kind, spectra::ui::ToastKind::Success);
    EXPECT_NE(shell.toasts().toasts().front().title.find("Opened"), std::string::npos);
    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Removing / restyling a series the shell created (WO-16).
// ---------------------------------------------------------------------------

namespace
{

// One topic Auto Plot has no preset for, so every plotted field is manual.
std::string write_custom_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("my_topic:uint64_t timestamp;float a;float b;float c");
    builder.add_subscription(0, 1, "my_topic");
    for (uint64_t i = 1; i <= 3; ++i)
    {
        const float v[3] = {1.0f * static_cast<float>(i), 2.0f, 3.0f};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(v), sizeof(v));
    }
    return builder.write_to_file(temp_path(name));
}

size_t total_series(const spectra::Figure& fig)
{
    size_t n = 0;
    for (const auto& ax : fig.axes())
        if (ax)
            n += ax->series().size();
    return n;
}

}   // namespace

// A log given on the command line is opened before the window exists.
TEST(Px4AppShellTest, DamagedLogNoticeReachesTheWindowThatOpensLater)
{
    ULogBuilder b;
    b.add_format("att:uint64_t timestamp;float roll;");
    b.add_subscription(0, 0, "att");
    const float v = 1.0f;
    for (uint64_t i = 1; i <= 40; ++i)
    {
        b.add_data(0, 1000 * i, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
        if (i == 20)
            b.add_bytes(std::vector<uint8_t>(500, 0xFF));
    }
    const std::string path = b.write_to_file(
        (std::filesystem::temp_directory_path() / "spectra_px4_damaged_notice.ulg").string());

    Px4AppConfig cfg;
    cfg.ulog_file = path;
    Px4AppShell shell(cfg);
    ASSERT_TRUE(shell.init());

    spectra::ui::ToastQueue window;
    shell.set_toast_queue(&window);
    ASSERT_EQ(window.size(), 2u);
    EXPECT_EQ(window.toasts()[1].kind, spectra::ui::ToastKind::Warning);
    EXPECT_NE(window.toasts()[1].title.find("damaged"), std::string::npos);
    EXPECT_NE(window.toasts()[1].detail.find("bytes"), std::string::npos);
    shell.set_toast_queue(nullptr);
    EXPECT_TRUE(shell.toasts().empty());
    std::filesystem::remove(path);
}

TEST(Px4AppShellTest, RemovedSeriesIsForgottenAndNotRecreated)
{
    const std::string path = write_custom_ulog("remove_writeback");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    // Groups: [a] (through the plot manager) and [b, c] (c dropped on b's subplot).
    shell.plot_manager().add_field("my_topic", "a");
    shell.poll();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("my_topic", "b")));
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("my_topic", "c"), nullptr, 1));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 2u);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    ASSERT_EQ(fig.axes()[1]->series().size(), 2u);
    ASSERT_EQ(shell.plot_manager().field_count(), 1u);

    // Remove b (the way the axes menu does): the field goes, c stays, the
    // subplot stays, and later frames do not bring b back.
    ASSERT_TRUE(fig.axes()[1]->remove_series(0));
    shell.poll();
    shell.poll();
    EXPECT_EQ(fig.axes().size(), 2u);
    ASSERT_EQ(fig.axes()[1]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[1]->series()[0]->label(), "my_topic.c");

    // Removing the only field of a group drops the subplot count by one.
    ASSERT_TRUE(fig.axes()[1]->remove_series(0));
    shell.poll();
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(shell.plot_manager().field_count(), 1u);

    // A field that lives in the plot manager leaves it as well.
    ASSERT_TRUE(fig.axes()[0]->remove_series(0));
    shell.poll();
    shell.poll();
    EXPECT_EQ(shell.plot_manager().field_count(), 0u);
    EXPECT_EQ(total_series(fig), 0u);
    EXPECT_EQ(fig.axes().size(), 1u);   // the empty placeholder subplot

    std::remove(path.c_str());
}

TEST(Px4AppShellTest, RemovingAMiddleGroupKeepsTheOthersSeriesAndStyling)
{
    const std::string path = write_custom_ulog("remove_middle");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("my_topic", "a")));
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("my_topic", "b")));
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("my_topic", "c")));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 3u);

    spectra::Series* c_series = fig.axes()[2]->series()[0].get();
    c_series->label("my c");

    ASSERT_TRUE(fig.axes()[1]->remove_series(0));
    shell.poll();
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 2u);
    ASSERT_EQ(fig.axes()[1]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[1]->series()[0].get(), c_series);   // not re-created
    EXPECT_EQ(c_series->label(), "my c");

    std::remove(path.c_str());
}

namespace
{

uint16_t live_x25(const uint8_t* d, size_t n, uint8_t extra)
{
    uint16_t crc = 0xFFFF;
    auto     acc = [&crc](uint8_t b)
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

// MAVLink v1 ATTITUDE (id 30, CRC_EXTRA 39) with time_boot_ms and roll.
std::vector<uint8_t> live_attitude_frame(uint32_t time_boot_ms, float roll, uint8_t seq)
{
    std::vector<uint8_t> f(8 + 28, 0);
    f[0] = 0xFE;
    f[1] = 28;
    f[2] = seq;
    f[3] = 1;
    f[4] = 1;
    f[5] = 30;
    std::memcpy(f.data() + 6, &time_boot_ms, sizeof(time_boot_ms));
    std::memcpy(f.data() + 10, &roll, sizeof(roll));
    const uint16_t crc = live_x25(f.data() + 1, 5 + 28, 39);
    f[6 + 28]          = static_cast<uint8_t>(crc & 0xFF);
    f[7 + 28]          = static_cast<uint8_t>(crc >> 8);
    return f;
}

}   // namespace

TEST(Px4AppShellTest, LiveSeriesGrowsByAppendKeepsTheWindowAndTheUsersView)
{
    double      now = 0.0;
    Px4AppShell shell(Px4AppConfig{});
    shell.bridge().set_clock([&now]() { return now; });
    shell.bridge().begin_listening();
    spectra::Figure fig({.width = 800, .height = 600});
    shell.set_canvas_figure(&fig);
    shell.plot_manager().set_bridge(&shell.bridge());
    shell.plot_manager().set_time_window(2.0);

    uint32_t next = 0;
    auto     run  = [&](uint32_t count)
    {
        const uint32_t end = next + count;
        for (; next < end; ++next)
        {
            now        = 0.01 * next;   // 100 Hz
            auto frame = live_attitude_frame(5000 + 10 * next,
                                             static_cast<float>(next),
                                             static_cast<uint8_t>(next));
            shell.bridge().process_datagram(frame.data(), frame.size());
            if (next % 5 == 4)
                shell.poll();
        }
        shell.poll();
    };

    run(50);   // 0.5 s of data before anything is plotted
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("ATTITUDE", "roll", -1, true)));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    auto* line = dynamic_cast<spectra::LineSeries*>(fig.axes()[0]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 50u);   // backfilled from the bridge's ring
    EXPECT_TRUE(shell.follow_live());

    // New samples are appended to the same series; only the window is kept.
    run(500);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series()[0].get(), line);
    EXPECT_GE(line->point_count(), 200u);
    EXPECT_LE(line->point_count(), 202u);
    const double newest = 0.01 * 549;
    EXPECT_NEAR(fig.axes()[0]->x_limits().max, newest, 1e-6);
    EXPECT_NEAR(fig.axes()[0]->x_limits().min, newest - 2.0, 0.011);   // first kept sample
    EXPECT_TRUE(shell.follow_live());

    // The user zooms: the view stays put while data keeps coming.
    fig.axes()[0]->xlim(1.0, 1.5);
    run(100);
    EXPECT_FALSE(shell.follow_live());
    EXPECT_DOUBLE_EQ(fig.axes()[0]->x_limits().min, 1.0);
    EXPECT_DOUBLE_EQ(fig.axes()[0]->x_limits().max, 1.5);
    EXPECT_EQ(fig.axes()[0]->series()[0].get(), line);   // and the series is the same one

    // Following again snaps back to the newest sample.
    shell.set_follow_live(true);
    shell.poll();
    EXPECT_NEAR(fig.axes()[0]->x_limits().max, 0.01 * 649, 1e-6);
}

TEST(Px4AppShellTest, RenamedHiddenAndRecolouredSeriesSurviveSyncFrames)
{
    const std::string path = write_groups_ulog("restyle_survives");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    ASSERT_FALSE(fig.axes()[0]->series().empty());

    spectra::Series* s = fig.axes()[0]->series()[0].get();
    s->label("my name");
    s->color(spectra::Color(0.9f, 0.1f, 0.2f, 1.0f));
    s->visible(false);

    shell.poll();
    shell.poll();

    ASSERT_FALSE(fig.axes()[0]->series().empty());
    EXPECT_EQ(fig.axes()[0]->series()[0].get(), s);
    EXPECT_EQ(s->label(), "my name");
    EXPECT_FLOAT_EQ(s->color().r, 0.9f);
    EXPECT_FLOAT_EQ(s->color().g, 0.1f);
    EXPECT_FLOAT_EQ(s->color().b, 0.2f);
    EXPECT_FALSE(s->visible());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Flight-mode bands and event lines
// ---------------------------------------------------------------------------

namespace
{

// battery_status (an Auto Plot preset) plus vehicle_status: three modes
// (Manual, Position, Hold) and an arm / disarm pair.
std::string write_modes_ulog(const std::string& name, uint8_t last_nav = 4)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_status");
    const uint8_t nav[4] = {0, 2, 2, last_nav};
    const uint8_t arm[4] = {1, 1, 2, 1};   // armed at 3 s, disarmed at 4 s
    const float   bat[2] = {12.0f, 5.0f};
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const uint8_t st[3] = {nav[i - 1], arm[i - 1], 0};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, i * 1000000, st, sizeof(st));
    }
    return builder.write_to_file(temp_path(name));
}

struct DecorCount
{
    size_t bands{0};
    size_t lines{0};   // reference lines (event markers)
    size_t other{0};   // field series
};

DecorCount count_decor(const spectra::Axes& ax)
{
    DecorCount c;
    for (const auto& s : ax.series())
    {
        if (dynamic_cast<const spectra::BandSeries*>(s.get()))
            ++c.bands;
        else if (s->is_reference_line())
            ++c.lines;
        else
            ++c.other;
    }
    return c;
}

}   // namespace

TEST(Px4AppShellTest, OwnedAxesHoldOneBandPerModeSpanAndOneLinePerEvent)
{
    const std::string path = write_modes_ulog("modes_bands");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    ASSERT_EQ(shell.timeline().spans.size(), 3u);
    ASSERT_EQ(shell.timeline().events.size(), 2u);   // armed, disarmed
    ASSERT_FALSE(fig.axes().empty());
    EXPECT_TRUE(shell.show_flight_modes());
    EXPECT_TRUE(shell.show_events());
    for (const auto& ax : fig.axes())
    {
        ASSERT_NE(ax, nullptr);
        const DecorCount c = count_decor(*ax);
        EXPECT_EQ(c.bands, 3u);
        EXPECT_EQ(c.lines, 2u);
        EXPECT_GE(c.other, 1u);
    }
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, BandsStayFullHeightRectanglesWhenTheYRangeChanges)
{
    const std::string path = write_modes_ulog("modes_band_rect");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());

    // A far Y range, then a tight one: the bands follow.
    fig.axes()[0]->ylim(1000.0, 2000.0);
    shell.poll();
    {
        const auto& ax = *fig.axes()[0];
        for (const auto& s : ax.series())
            if (const auto* b = dynamic_cast<const spectra::BandSeries*>(s.get()))
            {
                EXPECT_LE(b->lower_values()[0], 1000.0f);
                EXPECT_GE(b->upper_values()[0], 2000.0f);
                EXPECT_FLOAT_EQ(b->lower_values()[0], b->lower_values()[1]);
                EXPECT_FLOAT_EQ(b->upper_values()[0], b->upper_values()[1]);
            }
    }
    fig.axes()[0]->ylim(1500.0, 1501.0);
    shell.poll();
    {
        const auto& ax = *fig.axes()[0];
        for (const auto& s : ax.series())
            if (const auto* b = dynamic_cast<const spectra::BandSeries*>(s.get()))
            {
                EXPECT_LE(b->lower_values()[0], 1500.0f);
                EXPECT_GE(b->upper_values()[0], 1501.0f);
                EXPECT_LT(b->upper_values()[0] - b->lower_values()[0], 100.0f);
            }
    }
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, TurningTheTogglesOffRemovesBandsAndLinesAndKeepsTheFields)
{
    const std::string path = write_modes_ulog("modes_toggle");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    const size_t fields = count_decor(*fig.axes()[0]).other;

    shell.set_show_flight_modes(false);
    for (const auto& ax : fig.axes())
    {
        const DecorCount c = count_decor(*ax);
        EXPECT_EQ(c.bands, 0u);
        EXPECT_EQ(c.lines, 2u);
    }
    shell.set_show_events(false);
    for (const auto& ax : fig.axes())
    {
        const DecorCount c = count_decor(*ax);
        EXPECT_EQ(c.bands, 0u);
        EXPECT_EQ(c.lines, 0u);
        EXPECT_EQ(c.other, fields);
    }

    shell.set_show_flight_modes(true);
    shell.poll();
    for (const auto& ax : fig.axes())
        EXPECT_EQ(count_decor(*ax).bands, 3u);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, SecondLoadReplacesTheBandsInsteadOfDoublingThem)
{
    const std::string first = write_modes_ulog("modes_first");
    const std::string second =
        write_modes_ulog("modes_second", 2);   // last mode equals the one before
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(first));
    shell.poll();
    ASSERT_TRUE(shell.open_ulog_blocking(first));
    shell.poll();
    shell.poll();
    for (const auto& ax : fig.axes())
        EXPECT_EQ(count_decor(*ax).bands, 3u);

    // A different log: the new timeline (two modes) replaces the old one.
    ASSERT_TRUE(shell.open_ulog_blocking(second));
    shell.poll();
    ASSERT_EQ(shell.timeline().spans.size(), 2u);
    for (const auto& ax : fig.axes())
        EXPECT_EQ(count_decor(*ax).bands, 2u);

    shell.close_all_plots();
    shell.poll();
    for (const auto& ax : fig.axes())
        EXPECT_EQ(count_decor(*ax).bands, 0u);
    std::remove(first.c_str());
    std::remove(second.c_str());
}

TEST(Px4AppShellTest, FieldColoursDoNotShiftWhenBandsAreDrawn)
{
    const std::string path = write_modes_ulog("modes_colours");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    const auto& series = fig.axes()[0]->series();
    ASSERT_FALSE(series.empty());
    // The first field line keeps palette slot 0, as without a timeline.
    EXPECT_EQ(series[0]->auto_color_index(), 0);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, CenterPlotsOnKeepsTheXSpan)
{
    const std::string path = write_modes_ulog("modes_center");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    fig.axes()[0]->xlim(1.0, 3.0);

    EXPECT_TRUE(shell.center_plots_on(10.0));

    const spectra::AxisLimits xl = fig.axes()[0]->x_limits();
    EXPECT_NEAR(xl.min, 9.0, 1e-9);
    EXPECT_NEAR(xl.max, 11.0, 1e-9);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, OnlyPlottedFieldSeriesAreFieldSeriesNotBandsOrEventLines)
{
    const std::string path = write_modes_ulog("modes_field_series");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    EXPECT_FALSE(shell.is_field_series(nullptr));
    size_t fields = 0;
    size_t decor  = 0;
    for (const auto& ax : fig.axes())
    {
        ASSERT_NE(ax, nullptr);
        for (const auto& s : ax->series())
        {
            const bool is_decor =
                dynamic_cast<const spectra::BandSeries*>(s.get()) || s->is_reference_line();
            EXPECT_EQ(shell.is_field_series(s.get()), !is_decor) << s->label();
            (is_decor ? decor : fields)++;
        }
    }
    EXPECT_GE(fields, 1u);
    EXPECT_GE(decor, 5u);   // three bands, two event lines per subplot
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, ARenamedSeriesKeepsItsNameInTheSession)
{
    const std::string path = write_modes_ulog("modes_rename_session");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    spectra::Series* renamed = nullptr;
    for (const auto& s : fig.axes()[0]->series())
        if (shell.is_field_series(s.get()))
        {
            renamed = s.get();
            break;
        }
    ASSERT_NE(renamed, nullptr);
    renamed->label("my voltage");
    shell.poll();
    shell.poll();

    EXPECT_EQ(renamed->label(), "my voltage");
    const Px4Session session = shell.capture_session();
    ASSERT_FALSE(session.groups.empty());
    ASSERT_FALSE(session.groups[0].fields.empty());
    EXPECT_EQ(session.groups[0].fields[0].label, "my voltage");
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AnAppliedLayoutLabelWinsOverTheNameTheSeriesHad)
{
    const std::string path = write_modes_ulog("modes_rename_preset");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    // The layout as a preset would hold it, saved before the rename.
    auto saved = shell.capture_session().groups;
    ASSERT_FALSE(saved.empty());
    ASSERT_FALSE(saved[0].fields.empty());
    const std::string preset_label = saved[0].fields[0].label;
    ASSERT_FALSE(preset_label.empty());

    spectra::Series* renamed = nullptr;
    for (const auto& s : fig.axes()[0]->series())
        if (shell.is_field_series(s.get()))
        {
            renamed = s.get();
            break;
        }
    ASSERT_NE(renamed, nullptr);
    renamed->label("my voltage");
    shell.poll();
    ASSERT_EQ(shell.capture_session().groups[0].fields[0].label, "my voltage");

    // Applying the saved layout brings its label back; the old series name
    // must not overwrite it.
    shell.apply_groups(saved);
    shell.poll();
    shell.poll();
    EXPECT_EQ(shell.capture_session().groups[0].fields[0].label, preset_label);
    bool found = false;
    for (const auto& s : fig.axes()[0]->series())
        if (shell.is_field_series(s.get()) && s->label() == preset_label)
            found = true;
    EXPECT_TRUE(found);
    std::remove(path.c_str());
}

namespace
{

// battery_status 1..3 s and vehicle_local_position 1..10 s: the two Auto Plot subplots are
// fitted to different X ranges unless the shell brings them together.
std::string write_uneven_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("vehicle_local_position:uint64_t timestamp;float z");
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_subscription(0, 1, "vehicle_local_position");
    builder.add_subscription(0, 2, "battery_status");
    for (uint64_t i = 1; i <= 10; ++i)
    {
        const float z = -static_cast<float>(i);
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(&z), sizeof(z));
        if (i <= 3)
        {
            const float bat[2] = {12.0f, 5.0f};
            builder.add_data(2, i * 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        }
    }
    return builder.write_to_file(temp_path(name));
}

}   // namespace

TEST(Px4AppShellTest, LinkedSubplotsShareOneXRangeCoveringAllTheData)
{
    const std::string path = write_uneven_ulog("uneven_x");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();

    ASSERT_GE(fig.axes().size(), 2u);
    ASSERT_TRUE(shell.link_x());
    const spectra::AxisLimits first = fig.axes()[0]->x_limits();
    EXPECT_LE(first.min, 1.0);
    EXPECT_GE(first.max, 10.0);
    for (const auto& ax : fig.axes())
    {
        EXPECT_DOUBLE_EQ(ax->x_limits().min, first.min);
        EXPECT_DOUBLE_EQ(ax->x_limits().max, first.max);
    }
    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Time origin
// ---------------------------------------------------------------------------

namespace
{

// First X of the first field line of `ax`, in logical (offset included) terms.
double first_field_x(const spectra::Axes& ax)
{
    for (const auto& s : ax.series())
        if (auto* line = dynamic_cast<const spectra::LineSeries*>(s.get());
            line && !line->is_reference_line() && !line->x_data().empty())
            return line->x_offset() + static_cast<double>(line->x_data()[0]);
    return -1.0e30;
}

double first_band_x(const spectra::Axes& ax)
{
    for (const auto& s : ax.series())
        if (auto* band = dynamic_cast<const spectra::BandSeries*>(s.get());
            band && !band->x_values().empty())
            return band->x_offset() + static_cast<double>(band->x_values()[0]);
    return -1.0e30;
}

double first_event_line_x(const spectra::Axes& ax)
{
    for (const auto& s : ax.series())
        if (auto* line = dynamic_cast<const spectra::LineSeries*>(s.get());
            line && line->is_reference_line() && !line->x_data().empty())
            return line->x_offset() + static_cast<double>(line->x_data()[0]);
    return -1.0e30;
}

}   // namespace

TEST(Px4AppShellTest, SwitchingTheTimeOriginShiftsSeriesBandsAndViewAndBackIsExact)
{
    const std::string path = write_modes_ulog("origin_switch");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    spectra::Axes& ax = *fig.axes()[0];
    EXPECT_EQ(shell.time_origin(), TimeOrigin::Boot);

    const double x0     = first_field_x(ax);
    const double band0  = first_band_x(ax);
    const double event0 = first_event_line_x(ax);
    EXPECT_NEAR(x0, 1.0, 1e-9);
    EXPECT_NEAR(event0, 3.0, 1e-9);   // armed
    ax.xlim(1.0, 3.0);

    ASSERT_TRUE(shell.set_time_origin(TimeOrigin::LogStart));
    shell.poll();
    EXPECT_EQ(shell.time_origin(), TimeOrigin::LogStart);
    EXPECT_NEAR(shell.origin_offset(), 1.0, 1e-9);
    EXPECT_NEAR(first_field_x(ax), 0.0, 1e-9);
    EXPECT_NEAR(first_band_x(ax), band0 - 1.0, 1e-9);
    EXPECT_NEAR(first_event_line_x(ax), event0 - 1.0, 1e-9);
    // The user keeps looking at the same data.
    EXPECT_NEAR(ax.x_limits().min, 0.0, 1e-9);
    EXPECT_NEAR(ax.x_limits().max, 2.0, 1e-9);
    EXPECT_EQ(ax.xlabel(), "Time since log start [s]");

    ASSERT_TRUE(shell.set_time_origin(TimeOrigin::Arming));
    shell.poll();
    EXPECT_NEAR(first_field_x(ax), -2.0, 1e-9);
    EXPECT_NEAR(first_event_line_x(ax), 0.0, 1e-9);
    EXPECT_EQ(ax.xlabel(), "Time since arming [s]");

    // Back to Boot after several shifts: the original values, exactly.
    ASSERT_TRUE(shell.set_time_origin(TimeOrigin::Boot));
    shell.poll();
    EXPECT_EQ(first_field_x(ax), x0);
    EXPECT_EQ(first_band_x(ax), band0);
    EXPECT_EQ(first_event_line_x(ax), event0);
    EXPECT_EQ(ax.x_limits().min, 1.0);
    EXPECT_EQ(ax.x_limits().max, 3.0);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, AnUnavailableTimeOriginIsRefusedAndChangesNothing)
{
    const std::string path = write_modes_ulog("origin_refused");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    const double x0 = first_field_x(*fig.axes()[0]);

    EXPECT_FALSE(shell.origin_offset_for(TimeOrigin::Utc).has_value());
    EXPECT_FALSE(shell.time_origin_unavailable_reason(TimeOrigin::Utc).empty());
    EXPECT_TRUE(shell.time_origin_unavailable_reason(TimeOrigin::Arming).empty());
    EXPECT_FALSE(shell.set_time_origin(TimeOrigin::Utc));
    shell.poll();
    EXPECT_EQ(shell.time_origin(), TimeOrigin::Boot);
    EXPECT_EQ(first_field_x(*fig.axes()[0]), x0);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, CenterPlotsOnTakesLogBootSecondsUnderAnotherOrigin)
{
    const std::string path = write_modes_ulog("origin_center");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.poll();
    ASSERT_TRUE(shell.set_time_origin(TimeOrigin::Arming));   // offset 3 s
    shell.poll();
    fig.axes()[0]->xlim(-1.0, 1.0);

    EXPECT_TRUE(shell.center_plots_on(4.0));   // boot 4 s = 1 s after arming

    EXPECT_NEAR(fig.axes()[0]->x_limits().min, 0.0, 1e-9);
    EXPECT_NEAR(fig.axes()[0]->x_limits().max, 2.0, 1e-9);
    std::remove(path.c_str());
}

TEST(Px4AppShellTest, SessionKeepsTheOriginAndFallsBackToBootWhenTheLogLacksIt)
{
    const std::string log = write_modes_ulog("origin_session");
    const std::string session =
        std::filesystem::temp_directory_path().string() + "/spectra_px4_origin_session.json";
    Px4AppConfig cfg;
    cfg.session_path      = session;
    cfg.recent_files_path = session + ".recent";

    {
        Px4Session s;
        s.time_origin = TimeOrigin::Arming;
        std::string err;
        ASSERT_TRUE(s.save(session, err)) << err;
        Px4AppShell     shell(cfg);
        spectra::Figure fig({.width = 800, .height = 1200});
        shell.set_canvas_figure(&fig);
        ASSERT_TRUE(shell.init());
        ASSERT_TRUE(shell.open_ulog_blocking(log));
        shell.poll();
        EXPECT_EQ(shell.time_origin(), TimeOrigin::Arming);
        EXPECT_NEAR(shell.origin_offset(), 3.0, 1e-9);
        EXPECT_EQ(shell.capture_session().time_origin, TimeOrigin::Arming);
    }
    {
        // A log without a GPS UTC time: a saved UTC origin falls back to Boot.
        Px4Session s;
        s.time_origin = TimeOrigin::Utc;
        std::string err;
        ASSERT_TRUE(s.save(session, err)) << err;
        Px4AppShell     shell(cfg);
        spectra::Figure fig({.width = 800, .height = 1200});
        shell.set_canvas_figure(&fig);
        ASSERT_TRUE(shell.init());
        ASSERT_TRUE(shell.open_ulog_blocking(log));
        shell.poll();
        EXPECT_EQ(shell.time_origin(), TimeOrigin::Boot);
        EXPECT_EQ(shell.origin_offset(), 0.0);
    }
    std::remove(log.c_str());
    std::remove(session.c_str());
    std::remove((session + ".recent").c_str());
}

// ---------------------------------------------------------------------------
// Second log side by side
// ---------------------------------------------------------------------------

namespace
{

// battery_status + sensor_test (+ vehicle_status when `with_arming`) sampled at
// t0, t0+1, t0+2 and t0+3 seconds; the vehicle arms at t0+2.
std::string write_flight_ulog(const std::string& name, uint32_t t0_s, bool with_arming)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format("sensor_test:uint64_t timestamp;float a;float b");
    builder.add_format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "sensor_test");
    if (with_arming)
        builder.add_subscription(0, 3, "vehicle_status");
    const uint8_t nav[4] = {0, 2, 2, 4};
    const uint8_t arm[4] = {1, 1, 2, 1};
    for (uint32_t i = 0; i < 4; ++i)
    {
        const uint64_t t         = static_cast<uint64_t>(t0_s + i) * 1000000u;
        const float    bat[2]    = {12.0f, 5.0f};
        const float    sensor[2] = {static_cast<float>(i), 1.0f};
        const uint8_t  st[3]     = {nav[i], arm[i], 0};
        builder.add_data(1, t, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, t, reinterpret_cast<const uint8_t*>(sensor), sizeof(sensor));
        if (with_arming)
            builder.add_data(3, t, st, sizeof(st));
    }
    return builder.write_to_file(temp_path(name));
}

spectra::Series* find_series(const spectra::Axes& ax, const std::string& label)
{
    for (const auto& s : ax.series())
        if (s->label() == label)
            return s.get();
    return nullptr;
}

double series_first_x(const spectra::Series* s)
{
    const auto* line = dynamic_cast<const spectra::LineSeries*>(s);
    if (!line || line->x_data().empty())
        return -1.0e30;
    return line->x_offset() + static_cast<double>(line->x_data()[0]);
}

size_t count_field_series(const spectra::Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (!dynamic_cast<const spectra::BandSeries*>(s.get()) && !s->is_reference_line())
            ++n;
    return n;
}

}   // namespace

// QA S7-15: the automatic legend sat outside with two grid columns and jumped inside, over
// the curves, when a seventh subplot made three narrower columns.  Two columns now hold up to
// eight subplots.
TEST(Px4AppShellTest, AddingSubplotsKeepsTwoColumnsSoLegendsStayBeside)
{
    const std::string path = write_flight_ulog("legend_outside", 1, true);
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 1000, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));

    auto groups_of = [](size_t n)
    {
        static const std::pair<const char*, const char*> FIELDS[] = {
            {"sensor_test", "a"},
            {"sensor_test", "b"},
            {"battery_status", "voltage_v"},
            {"battery_status", "current_a"},
            {"vehicle_status", "nav_state"},
            {"vehicle_status", "arming_state"},
            {"vehicle_status", "failsafe"}};
        std::vector<SubplotGroup> groups;
        for (size_t k = 0; k < n; ++k)
        {
            SubplotGroup g;
            g.title = "g" + std::to_string(k);
            AutoPlotField f;
            f.topic = FIELDS[k].first;
            f.field = FIELDS[k].second;
            g.fields.push_back(f);
            groups.push_back(g);
        }
        return groups;
    };
    // The legend strip beside each plot is sized from the column width: a third
    // column moved every automatic legend inside, over the curves.
    shell.apply_groups(groups_of(4));
    shell.poll();
    EXPECT_EQ(fig.grid_cols(), 2);
    shell.apply_groups(groups_of(7));
    shell.poll();
    EXPECT_EQ(fig.grid_cols(), 2);
    EXPECT_EQ(fig.grid_rows(), 4);
}

// QA S7-09: hovering a field row said only how to add it; it now gives the type,
// the sample count and rate, and the value range.
TEST(Px4AppShellTest, FieldHoverTextGivesTypeSamplesRateAndRange)
{
    const std::string path = write_flight_ulog("field_hover", 1, true);
    Px4AppShell       shell(Px4AppConfig{});
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    const ULogReader* reader = shell.log_reader(0);
    ASSERT_NE(reader, nullptr);
    EXPECT_EQ(log_field_type(*reader, "sensor_test", "a"), "float");
    EXPECT_EQ(log_field_type(*reader, "vehicle_status", "nav_state"), "uint8_t");
    EXPECT_EQ(log_field_type(*reader, "sensor_test", "roll_deg"), "");
    EXPECT_EQ(log_field_type(*reader, "no_such_topic", "a"), "");

    std::vector<double>   times;
    std::vector<float>    values;
    const Px4TopicLister& lister = shell.plot_manager();
    ASSERT_TRUE(lister.field_samples("sensor_test", 0, "a", times, values));
    EXPECT_EQ(log_field_summary(log_field_type(*reader, "sensor_test", "a"), times, values),
              "float, 4 samples, 1.0 Hz\nmin 0, max 3");
}

// QA S7-07: with a comparison log open the status bar named only the primary log, so
// nothing said which file the "B: ..." series came from.
TEST(Px4AppShellTest, StatusBarNamesBothLogsWithTheirTags)
{
    const std::string a = write_flight_ulog("status_a", 1, true);
    const std::string b = write_flight_ulog("status_b", 11, true);
    Px4AppShell       shell(Px4AppConfig{});
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    auto texts = [&]()
    {
        std::vector<std::string> out;
        for (const auto& item : shell.log_status_items())
            out.push_back(item.text);
        return out;
    };
    const std::string name_a = std::filesystem::path(a).filename().string();
    const std::string name_b = std::filesystem::path(b).filename().string();
    auto              one    = texts();
    ASSERT_FALSE(one.empty());
    EXPECT_EQ(one[0], "ULog: " + name_a);

    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();
    auto two = texts();
    ASSERT_GE(two.size(), 2u);
    EXPECT_EQ(two[0], "A: " + name_a);
    EXPECT_EQ(two[1], "B: " + name_b);
}

TEST(Px4AppShellTest, SecondLogPlotsBesideTheFirstWithItsOwnKeyLabelAndDashes)
{
    const std::string a = write_flight_ulog("cmp_a", 1, true);
    const std::string b = write_flight_ulog("cmp_b", 11, true);
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    EXPECT_FALSE(shell.comparison_open());
    EXPECT_EQ(shell.log_reader(1), nullptr);
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();
    EXPECT_TRUE(shell.comparison_open());
    EXPECT_EQ(shell.comparison_file(), b);
    ASSERT_NE(shell.log_reader(0), nullptr);
    ASSERT_NE(shell.log_reader(1), nullptr);
    EXPECT_NE(shell.log_reader(0), shell.log_reader(1));

    // The same field from each log, dropped on one subplot.
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a")));
    shell.poll();
    const size_t last = fig.axes().size() - 1;
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a", -1, false, 0, 1),
                                 nullptr,
                                 static_cast<int>(last)));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), last + 1);

    const spectra::Axes& ax = *fig.axes()[last];
    EXPECT_EQ(count_field_series(ax), 2u);
    spectra::Series* sa = find_series(ax, "sensor_test.a");
    spectra::Series* sb = find_series(ax, "B: sensor_test.a");
    ASSERT_NE(sa, nullptr);
    ASSERT_NE(sb, nullptr);
    EXPECT_NE(sa->line_style(), spectra::LineStyle::Dashed);
    EXPECT_EQ(sb->line_style(), spectra::LineStyle::Dashed);
    EXPECT_NEAR(series_first_x(sa), 1.0, 1e-9);
    EXPECT_NEAR(series_first_x(sb), 11.0, 1e-9);

    // Two fields with the same path, told apart by their log.
    std::vector<SeriesKey> keys;
    for (const auto& g : shell.capture_session().groups)
        for (const auto& f : g.fields)
            if (f.topic == "sensor_test")
                keys.push_back(f.key());
    ASSERT_EQ(keys.size(), 2u);
    EXPECT_FALSE(keys[0] == keys[1]);
    EXPECT_EQ(keys[0].path(), keys[1].path());
    EXPECT_EQ(keys[0].log_id, 0);
    EXPECT_EQ(keys[1].log_id, 1);

    // Bands and events are the primary log's only.
    const DecorCount decor = count_decor(ax);
    EXPECT_EQ(decor.bands, shell.timeline().spans.size());
    EXPECT_EQ(decor.lines, shell.timeline().events.size());

    // Closing the comparison log removes only its series.
    shell.close_comparison_ulog();
    shell.poll();
    EXPECT_FALSE(shell.comparison_open());
    EXPECT_EQ(shell.log_reader(1), nullptr);
    ASSERT_EQ(fig.axes().size(), last + 1);
    EXPECT_EQ(count_field_series(*fig.axes()[last]), 1u);
    EXPECT_EQ(find_series(*fig.axes()[last], "sensor_test.a"), sa);
    EXPECT_EQ(find_series(*fig.axes()[last], "B: sensor_test.a"), nullptr);
    EXPECT_TRUE(shell.reader().is_open());
    std::remove(a.c_str());
    std::remove(b.c_str());
}

TEST(Px4AppShellTest, AnOldPayloadWithoutALogIdMeansThePrimaryLog)
{
    const std::string a = write_flight_ulog("cmp_old_a", 1, true);
    const std::string b = write_flight_ulog("cmp_old_b", 11, true);
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();

    // The payload layout of before logs had ids: the new byte is zero.
    Px4FieldDragPayload old{};
    std::memcpy(old.topic, "sensor_test", sizeof("sensor_test"));
    std::memcpy(old.field, "b", sizeof("b"));
    old.multi_id = 0;
    EXPECT_EQ(old.log_id, 0);
    EXPECT_EQ(make_field_drag_payload("sensor_test", "b").log_id, 0);
    EXPECT_EQ(make_field_drag_payload("sensor_test", "b", -1, false, 0, 1).log_id, 1);

    ASSERT_TRUE(shell.drop_field(old));
    shell.poll();
    const spectra::Axes& ax = *fig.axes().back();
    EXPECT_NE(find_series(ax, "sensor_test.b"), nullptr);
    EXPECT_EQ(find_series(ax, "B: sensor_test.b"), nullptr);
    EXPECT_NEAR(series_first_x(find_series(ax, "sensor_test.b")), 1.0, 1e-9);

    // A comparison payload with no comparison log open plots nothing.
    shell.close_comparison_ulog();
    shell.toasts().clear();
    EXPECT_FALSE(shell.drop_field(make_field_drag_payload("sensor_test", "a", -1, false, 0, 1)));
    EXPECT_EQ(shell.toasts().size(), 1u);
    std::remove(a.c_str());
    std::remove(b.c_str());
}

// QA S7-05: presets and Auto Plot drew the primary log only; each field of the
// comparison log had to be dragged in by hand.
TEST(Px4AppShellTest, PresetsAndAutoPlotOverlayTheComparisonLog)
{
    const std::string a = write_flight_ulog("cmp_preset_a", 1, true);
    const std::string b = write_flight_ulog("cmp_preset_b", 11, true);
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();

    auto voltage_axes = [&]() -> const spectra::Axes*
    {
        for (const auto& ax : fig.axes())
            if (ax && find_series(*ax, "voltage (V)"))
                return ax.get();
        return nullptr;
    };
    auto check = [&](const char* how)
    {
        SCOPED_TRACE(how);
        const spectra::Axes* ax = voltage_axes();
        ASSERT_NE(ax, nullptr);
        spectra::Series* sb = find_series(*ax, "B: voltage (V)");
        ASSERT_NE(sb, nullptr);
        EXPECT_EQ(sb->line_style(), spectra::LineStyle::Dashed);
        EXPECT_NEAR(series_first_x(sb), 11.0, 1e-9);
    };

    ASSERT_TRUE(shell.apply_builtin_preset("Flight Overview"));
    shell.poll();
    check("built-in preset");

    shell.close_all_plots();
    shell.auto_plot_ulog();
    shell.poll();
    check("Auto Plot");

    // Without a comparison log the same preset draws the primary log only.
    shell.close_comparison_ulog();
    ASSERT_TRUE(shell.apply_builtin_preset("Flight Overview"));
    shell.poll();
    ASSERT_NE(voltage_axes(), nullptr);
    EXPECT_EQ(find_series(*voltage_axes(), "B: voltage (V)"), nullptr);

    // spectra-px4 a.ulg --compare b.ulg: the first Auto Plot waits for log B.
    Px4AppConfig cfg;
    cfg.ulog_file    = a;
    cfg.compare_file = b;
    Px4AppShell started(cfg);
    ASSERT_TRUE(started.init());
    for (int i = 0; i < 500 && started.loading(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        started.poll();
    }
    ASSERT_TRUE(started.comparison_open());
    bool overlaid = false;
    for (const auto& g : started.capture_session().groups)
        for (const auto& f : g.fields)
            overlaid = overlaid || (f.log_id == 1 && f.topic == "battery_status");
    EXPECT_TRUE(overlaid);
    std::remove(a.c_str());
    std::remove(b.c_str());
}

// QA S7-06: adding a comparison-log field fitted every linked subplot to the
// union of both logs, so a short primary flight became a sliver.
TEST(Px4AppShellTest, AComparisonFieldKeepsTheLinkedXRangeOnThePrimaryLog)
{
    const std::string a = write_flight_ulog("cmp_span_a", 1, true);     // 1..4 s
    const std::string b = write_flight_ulog("cmp_span_b", 200, true);   // 200..203 s
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a")));
    shell.poll();
    // The comparison field in a subplot of its own, and in the primary's.
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "b", -1, false, 0, 1)));
    shell.poll();
    ASSERT_TRUE(
        shell.drop_field(make_field_drag_payload("sensor_test", "a", -1, false, 0, 1), nullptr, 0));
    shell.poll();
    ASSERT_GE(fig.axes().size(), 3u);
    for (const auto& ax : fig.axes())
    {
        const spectra::AxisLimits xl = ax->x_limits();
        EXPECT_LT(xl.min, 1.0);
        EXPECT_GT(xl.min, 0.0);
        EXPECT_GT(xl.max, 4.0);
        EXPECT_LT(xl.max, 5.0);
    }
    std::remove(a.c_str());
    std::remove(b.c_str());
}

TEST(Px4AppShellTest, AligningAtArmingPutsBothLogsArmingAtZero)
{
    const std::string a = write_flight_ulog("cmp_align_a", 1, true);    // arms at 3 s
    const std::string b = write_flight_ulog("cmp_align_b", 11, true);   // arms at 13 s
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a")));
    const size_t last = fig.axes().size() - 1;
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a", -1, false, 0, 1),
                                 nullptr,
                                 static_cast<int>(last)));
    shell.poll();
    spectra::Axes&   ax = *fig.axes()[last];
    spectra::Series* sa = find_series(ax, "sensor_test.a");
    spectra::Series* sb = find_series(ax, "B: sensor_test.a");
    ASSERT_NE(sa, nullptr);
    ASSERT_NE(sb, nullptr);
    EXPECT_TRUE(shell.align_logs_unavailable_reason().empty());

    // Each log has its own origin: moving B alone leaves A where it was.
    ASSERT_TRUE(shell.set_comparison_time_origin(TimeOrigin::LogStart));
    shell.poll();
    EXPECT_NEAR(series_first_x(find_series(ax, "sensor_test.a")), 1.0, 1e-9);
    EXPECT_NEAR(series_first_x(find_series(ax, "B: sensor_test.a")), 0.0, 1e-9);
    EXPECT_EQ(shell.time_origin(), TimeOrigin::Boot);
    EXPECT_EQ(shell.comparison_time_origin(), TimeOrigin::LogStart);

    ASSERT_TRUE(shell.align_logs_at_arming());
    shell.poll();
    EXPECT_EQ(shell.time_origin(), TimeOrigin::Arming);
    EXPECT_EQ(shell.comparison_time_origin(), TimeOrigin::Arming);
    EXPECT_NEAR(shell.origin_offset(), 3.0, 1e-9);
    EXPECT_NEAR(shell.comparison_origin_offset(), 13.0, 1e-9);
    // Samples are 1 and 11 s after the log's first one; arming is the third.
    EXPECT_NEAR(series_first_x(find_series(ax, "sensor_test.a")), -2.0, 1e-9);
    EXPECT_NEAR(series_first_x(find_series(ax, "B: sensor_test.a")), -2.0, 1e-9);
    // The primary log's arming event line sits at 0 too.
    EXPECT_NEAR(first_event_line_x(ax), 0.0, 1e-9);
    std::remove(a.c_str());
    std::remove(b.c_str());
}

TEST(Px4AppShellTest, AligningWithoutAnArmingEventSaysSoAndChangesNothing)
{
    const std::string armed   = write_flight_ulog("cmp_noarm_a", 1, true);
    const std::string unarmed = write_flight_ulog("cmp_noarm_b", 11, false);
    {
        // The comparison log never arms.
        Px4AppShell     shell(Px4AppConfig{});
        spectra::Figure fig({.width = 800, .height = 1200});
        shell.set_canvas_figure(&fig);
        ASSERT_TRUE(shell.open_ulog_blocking(armed));
        EXPECT_FALSE(shell.align_logs_at_arming());   // no comparison log yet
        ASSERT_TRUE(shell.open_comparison_ulog_blocking(unarmed));
        shell.poll();
        ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a")));
        const size_t last = fig.axes().size() - 1;
        ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a", -1, false, 0, 1),
                                     nullptr,
                                     static_cast<int>(last)));
        shell.poll();
        const spectra::Axes& ax = *fig.axes()[last];

        shell.toasts().clear();
        EXPECT_FALSE(shell.align_logs_unavailable_reason().empty());
        EXPECT_FALSE(shell.align_logs_at_arming());
        EXPECT_EQ(shell.toasts().size(), 1u);
        EXPECT_EQ(shell.time_origin(), TimeOrigin::Boot);
        EXPECT_EQ(shell.comparison_time_origin(), TimeOrigin::Boot);
        EXPECT_EQ(shell.origin_offset(), 0.0);
        EXPECT_EQ(shell.comparison_origin_offset(), 0.0);
        EXPECT_NEAR(series_first_x(find_series(ax, "sensor_test.a")), 1.0, 1e-9);
        EXPECT_NEAR(series_first_x(find_series(ax, "B: sensor_test.a")), 11.0, 1e-9);
    }
    {
        // The primary log never arms.
        Px4AppShell shell(Px4AppConfig{});
        ASSERT_TRUE(shell.open_ulog_blocking(unarmed));
        ASSERT_TRUE(shell.open_comparison_ulog_blocking(armed));
        shell.toasts().clear();
        EXPECT_FALSE(shell.align_logs_at_arming());
        EXPECT_EQ(shell.toasts().size(), 1u);
        EXPECT_EQ(shell.time_origin(), TimeOrigin::Boot);
        EXPECT_EQ(shell.comparison_time_origin(), TimeOrigin::Boot);
    }
    std::remove(armed.c_str());
    std::remove(unarmed.c_str());
}

TEST(Px4AppShellTest, OpeningANewPrimaryLogKeepsTheComparisonAndClosingThePrimaryClosesBoth)
{
    const std::string a  = write_flight_ulog("cmp_keep_a", 1, true);
    const std::string a2 = write_flight_ulog("cmp_keep_a2", 21, true);
    const std::string b  = write_flight_ulog("cmp_keep_b", 11, true);
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 800, .height = 1200});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    ASSERT_TRUE(shell.open_comparison_ulog_blocking(b));
    shell.poll();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a")));
    const size_t last = fig.axes().size() - 1;
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a", -1, false, 0, 1),
                                 nullptr,
                                 static_cast<int>(last)));
    shell.poll();

    ASSERT_TRUE(shell.open_ulog_blocking(a2));
    shell.poll();
    EXPECT_TRUE(shell.comparison_open());
    EXPECT_EQ(shell.comparison_file(), b);
    ASSERT_EQ(fig.axes().size(), last + 1);
    EXPECT_EQ(count_field_series(*fig.axes()[last]), 2u);
    EXPECT_NEAR(series_first_x(find_series(*fig.axes()[last], "sensor_test.a")), 21.0, 1e-9);
    EXPECT_NEAR(series_first_x(find_series(*fig.axes()[last], "B: sensor_test.a")), 11.0, 1e-9);

    shell.close_ulog();
    shell.poll();
    EXPECT_FALSE(shell.comparison_open());
    EXPECT_FALSE(shell.reader().is_open());
    for (const auto& g : shell.capture_session().groups)
        EXPECT_TRUE(g.fields.empty());
    std::remove(a.c_str());
    std::remove(a2.c_str());
    std::remove(b.c_str());
}

#ifdef SPECTRA_USE_IMGUI
// QA S7-40: "Follow Live Data" was ticked while a log file was reviewed with no live link.
TEST(Px4AppShellTest, FollowLiveDataIsOffWithoutALiveLink)
{
    const std::string a = write_flight_ulog("follow_menu", 1, true);
    Px4AppShell       shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());
    ASSERT_TRUE(shell.open_ulog_blocking(a));
    const spectra::ui::shell::MenuAction* follow = nullptr;
    const spectra::ui::shell::MenuAction* autop  = nullptr;
    for (const auto& item : shell.menu_bar().menu("Plot").items())
    {
        if (item.label == "Follow Live Data")
            follow = &item;
        if (item.label == "Auto Plot")
            autop = &item;
    }
    ASSERT_NE(follow, nullptr);
    ASSERT_TRUE(follow->enabled && follow->checked && follow->tooltip);
    EXPECT_FALSE(follow->enabled());
    EXPECT_FALSE(follow->checked());
    EXPECT_NE(follow->tooltip().find("Connect"), std::string::npos);
    ASSERT_NE(autop, nullptr);
    ASSERT_TRUE(static_cast<bool>(autop->tooltip));
    EXPECT_FALSE(autop->tooltip().empty());
    std::remove(a.c_str());
}

TEST(Px4AppShellTest, ComparisonMenuItemsFollowTheStateAndHonourNoNativeDialogs)
{
    const std::string a = write_flight_ulog("cmp_menu_a", 1, true);
    const std::string b = write_flight_ulog("cmp_menu_b", 11, true);
    Px4AppShell       shell(Px4AppConfig{});
    ASSERT_TRUE(shell.init());

    const auto find =
        [](const std::vector<spectra::ui::shell::MenuAction>& items, const std::string& label)
    {
        for (const auto& item : items)
            if (item.label == label)
                return &item;
        return static_cast<const spectra::ui::shell::MenuAction*>(nullptr);
    };
    const auto* open_cmp  = find(shell.menu_bar().menu("File").items(), "Open Comparison Log...");
    const auto* close_cmp = find(shell.menu_bar().menu("File").items(), "Close Comparison Log");
    const auto* align     = find(shell.menu_bar().menu("Plot").items(), "Align Logs at Arming");
    ASSERT_NE(open_cmp, nullptr);
    ASSERT_NE(close_cmp, nullptr);
    ASSERT_NE(align, nullptr);
    EXPECT_FALSE(open_cmp->enabled());
    EXPECT_FALSE(close_cmp->enabled());
    EXPECT_FALSE(align->enabled());

    ASSERT_TRUE(shell.open_ulog_blocking(a));
    EXPECT_TRUE(open_cmp->enabled());
    EXPECT_FALSE(close_cmp->enabled());

    // The command goes through the same chooser as Open ULog.
    int chooser_calls = 0;
    shell.set_file_chooser(
        [&]()
        {
            ++chooser_calls;
            return b;
        });
    open_cmp->on_click();
    EXPECT_EQ(chooser_calls, 1);
    ASSERT_TRUE(pump_until_loaded(shell));
    EXPECT_TRUE(shell.comparison_open());
    EXPECT_TRUE(close_cmp->enabled());
    EXPECT_TRUE(align->enabled());
    EXPECT_TRUE(align->tooltip().empty());
    close_cmp->on_click();
    EXPECT_FALSE(shell.comparison_open());

    // With native dialogs off the built-in chooser returns nothing at once.
    Px4AppShell quiet(Px4AppConfig{});
    ASSERT_TRUE(quiet.init());
    ASSERT_TRUE(quiet.open_ulog_blocking(a));
    const bool dialogs_were_on = spectra::native_dialogs_enabled();
    spectra::set_native_dialogs_enabled(false);
    const auto* quiet_open = find(quiet.menu_bar().menu("File").items(), "Open Comparison Log...");
    ASSERT_NE(quiet_open, nullptr);
    quiet_open->on_click();
    spectra::set_native_dialogs_enabled(dialogs_were_on);
    EXPECT_FALSE(quiet.loading());
    EXPECT_FALSE(quiet.comparison_open());
    std::remove(a.c_str());
    std::remove(b.c_str());
}
#endif

namespace
{

// 4 s of a 10 Hz sine at 100 Hz in sensor_test.a, and a local position track.
std::string write_spectrum_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("sensor_test:uint64_t timestamp;float a;float b");
    builder.add_format("vehicle_local_position:uint64_t timestamp;float x;float y");
    builder.add_subscription(0, 1, "sensor_test");
    builder.add_subscription(0, 2, "vehicle_local_position");
    for (uint32_t i = 0; i < 400; ++i)
    {
        const uint64_t t      = 1000000u + static_cast<uint64_t>(i) * 10000u;
        const float    ts     = static_cast<float>(i) * 0.01f;
        const float    v[2]   = {std::sin(2.0f * 3.14159265f * 10.0f * ts), 0.0f};
        const float    pos[2] = {ts, 2.0f * ts};
        builder.add_data(1, t, reinterpret_cast<const uint8_t*>(v), sizeof(v));
        builder.add_data(2, t, reinterpret_cast<const uint8_t*>(pos), sizeof(pos));
    }
    return builder.write_to_file(temp_path(name));
}

size_t count_kind(const Px4AppShell& shell, SubplotKind kind)
{
    const auto groups = shell.capture_session().groups;
    return static_cast<size_t>(std::count_if(groups.begin(),
                                             groups.end(),
                                             [&](const SubplotGroup& g)
                                             { return g.kind == kind; }));
}

}   // namespace

// QA S7-16 / S7-20: Show Spectrum, Show Spectrogram and Add Trajectory added the same
// subplot again each time, the spectrum ignored the zoomed part of the log, and the
// spectrogram's colour bar had no unit.
TEST(Px4AppShellTest, FrequencyViewsAndTrajectoryAreNotAddedTwiceAndSpectrumUsesTheZoom)
{
    const std::string path = write_spectrum_ulog("spectrum_reuse");
    Px4AppShell       shell(Px4AppConfig{});
    spectra::Figure   fig({.width = 1200, .height = 900});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(path));
    shell.close_all_plots();
    ASSERT_TRUE(shell.drop_field(make_field_drag_payload("sensor_test", "a")));
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    spectra::Axes*   time_ax = fig.axes()[0].get();
    spectra::Series* s       = find_series(*time_ax, "sensor_test.a");
    ASSERT_NE(s, nullptr);

    ASSERT_TRUE(shell.show_spectrum_for_series(s));
    shell.poll();
    EXPECT_EQ(count_kind(shell, SubplotKind::Spectrum), 1u);
    const size_t axes_after_one = fig.axes().size();
    ASSERT_TRUE(shell.show_spectrum_for_series(s));   // the same again: nothing new
    shell.poll();
    EXPECT_EQ(count_kind(shell, SubplotKind::Spectrum), 1u);
    EXPECT_EQ(fig.axes().size(), axes_after_one);

    // Zoomed in on one second: the spectrum subplot is updated to that part.
    time_ax                      = fig.axes()[0].get();
    const spectra::AxisLimits xl = time_ax->x_limits();
    const double              lo = xl.min + (xl.max - xl.min) * 0.25;
    time_ax->xlim(lo, lo + 1.0);
    ASSERT_TRUE(shell.show_spectrum_for_series(s));
    shell.poll();
    EXPECT_EQ(count_kind(shell, SubplotKind::Spectrum), 1u);
    EXPECT_EQ(fig.axes().size(), axes_after_one);
    const auto groups = shell.capture_session().groups;
    const auto spec =
        std::find_if(groups.begin(),
                     groups.end(),
                     [](const SubplotGroup& g) { return g.kind == SubplotKind::Spectrum; });
    ASSERT_NE(spec, groups.end());
    EXPECT_TRUE(spec->has_range());
    EXPECT_NEAR(spec->range_to - spec->range_from, 1.0, 1e-9);
    EXPECT_NE(spec->title.find(" s)"), std::string::npos) << spec->title;
    EXPECT_NE(shell.capture_session().to_json_text().find("\"range_s\""), std::string::npos);

    ASSERT_TRUE(shell.show_spectrogram_for_series(s));
    ASSERT_TRUE(shell.show_spectrogram_for_series(s));
    shell.poll();
    EXPECT_EQ(count_kind(shell, SubplotKind::Spectrogram), 1u);
    bool labelled = false;
    for (const auto& ax : fig.axes())
        labelled = labelled || (ax->colorbar_visible() && ax->colorbar_label() == "PSD [dB]");
    EXPECT_TRUE(labelled);

    ASSERT_TRUE(shell.add_trajectory_xy());
    ASSERT_TRUE(shell.add_trajectory_xy());
    shell.poll();
    EXPECT_EQ(count_kind(shell, SubplotKind::Trajectory), 1u);
    std::remove(path.c_str());
}
