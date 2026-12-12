// Tests for the Log Browser panel (src/ui/logs/): opening dropped log files
// through the registry, plotting a field into axes with double-precision
// timestamps, the axes-provider fallback, and an ImGui draw smoke test.

#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "io/logs/log_reader_registry.hpp"
#include "io/logs/px4/px4_log_helpers.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/logs/px4/px4_log_view.hpp"
#include "ui/theme/theme.hpp"
#include "ulog_builder.hpp"

#ifdef SPECTRA_HAS_MCAP
    #include <mcap/writer.hpp>
#endif

using spectra::Axes;
using spectra::Figure;
using spectra::LineSeries;
using spectra::ui::logs::LogBrowserPanel;
using spectra::ui::logs::LogFieldDragPayload;

namespace
{

std::string fixture_ulog()
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";
}

std::string temp_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_log_panel_" + name)).string();
}

double x_at(const LineSeries& s, size_t i)
{
    return s.x_offset() + static_cast<double>(s.x_data()[i]);
}

// Series that are fields: a ULog's flight-mode bands and event lines are
// reference lines (the fixture's two warnings add two event lines).
size_t field_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (!s->is_reference_line())
            ++n;
    return n;
}

}   // namespace

TEST(LogBrowserPanel, DroppedULogOpensAndPlotsIntoAxes)
{
    spectra::logs::LogReaderRegistry reg;
    spectra::logs::register_builtin_log_readers(reg);
    LogBrowserPanel panel;
    panel.set_registry(&reg);

    // What the app's file-drop handler checks before opening.
    EXPECT_TRUE(panel.can_open(fixture_ulog()));
    EXPECT_FALSE(panel.can_open(temp_path("data.csv")));

    EXPECT_FALSE(panel.is_visible());
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    EXPECT_TRUE(panel.is_visible());   // opening shows the panel
    EXPECT_FALSE(panel.status_is_error());
    ASSERT_EQ(panel.files().size(), 1u);

    const auto& file = panel.files()[0];
    EXPECT_EQ(file.name, "px4_fixture.ulg");
    ASSERT_EQ(file.tree.children.size(), 3u);   // three topics
    EXPECT_EQ(file.tree.children[1].name, "sensor_combined");

    const auto idx = file.reader->find_field("sensor_combined", "gyro_rad[2]");
    ASSERT_TRUE(idx.has_value());

    Figure fig({.width = 640, .height = 480});
    Axes&  ax = fig.subplot(1, 1, 1);

    // A drag payload dropped on the axes.
    LogFieldDragPayload payload{file.id, static_cast<uint32_t>(*idx)};
    LineSeries*         line = panel.plot_payload(payload, &ax);
    ASSERT_NE(line, nullptr) << panel.status();
    ASSERT_EQ(field_count(ax), 1u);
    EXPECT_EQ(line->label(), "sensor_combined/gyro_rad[2]");
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    ASSERT_EQ(line->x_data().size(), 10u);
    for (size_t i = 0; i < 10; ++i)
    {
        EXPECT_NEAR(x_at(*line, i), 1.0 + 0.1 * static_cast<double>(i), 1e-6);
        EXPECT_FLOAT_EQ(line->y_data()[i], 0.5f * static_cast<float>(i));
    }

    // A second field adds a second series to the same axes.
    ASSERT_NE(panel.plot_field(file.id, 0, &ax), nullptr);
    EXPECT_EQ(field_count(ax), 2u);
}

TEST(LogBrowserPanel, UsesAxesProviderWithoutTarget)
{
    LogBrowserPanel panel;   // no registry wired: built-in readers
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    const uint32_t id = panel.files()[0].id;

    // No provider and no target: nothing to plot into.
    EXPECT_FALSE(panel.has_axes_provider());
    EXPECT_EQ(panel.plot_field(id, 0), nullptr);
    EXPECT_TRUE(panel.status_is_error());

    Figure fig({.width = 640, .height = 480});
    int    calls = 0;
    panel.set_axes_provider(
        [&]() -> Axes*
        {
            ++calls;
            return &fig.subplot(1, 1, 1);
        });
    ASSERT_NE(panel.plot_field(id, 0), nullptr);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(field_count(*fig.axes().front()), 1u);

    // Bad indices fail without touching the axes.
    EXPECT_EQ(panel.plot_field(id, 999), nullptr);
    EXPECT_EQ(panel.plot_field(id + 100, 0), nullptr);
    EXPECT_EQ(field_count(*fig.axes().front()), 1u);
}

TEST(LogBrowserPanel, ReopenReplacesAndCloseRemoves)
{
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    const uint32_t first = panel.files()[0].id;
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    ASSERT_EQ(panel.files().size(), 1u);
    EXPECT_NE(panel.files()[0].id, first);   // stale drag payloads cannot resolve
    EXPECT_EQ(panel.find_file(first), nullptr);

    panel.close_file(panel.files()[0].id);
    EXPECT_TRUE(panel.files().empty());
}

TEST(LogBrowserPanel, OpenFailureIsReported)
{
    const std::string bad = temp_path("broken.ulg");
    {
        std::ofstream out(bad, std::ios::binary);
        out << "definitely not a ulog";
    }
    LogBrowserPanel panel;
    EXPECT_FALSE(panel.open_file(bad));
    EXPECT_TRUE(panel.status_is_error());
    EXPECT_FALSE(panel.status().empty());
    EXPECT_TRUE(panel.files().empty());
    EXPECT_TRUE(panel.is_visible());   // so the error is seen
    std::filesystem::remove(bad);
}

#ifdef SPECTRA_HAS_MCAP
TEST(LogBrowserPanel, McapEpochTimestampsKeepPrecision)
{
    const std::string path = temp_path("epoch.mcap");
    {
        mcap::McapWriter        writer;
        mcap::McapWriterOptions opts("spectra-test");
        opts.compression = mcap::Compression::None;
        ASSERT_TRUE(writer.open(path, opts).ok());
        mcap::Schema schema("Value", "jsonschema", "{}");
        writer.addSchema(schema);
        mcap::Channel ch("/value", "json", schema.id);
        writer.addChannel(ch);
        for (int i = 0; i < 4; ++i)
        {
            const std::string json = "{\"v\": " + std::to_string(i) + "}";
            mcap::Message     m;
            m.channelId   = ch.id;
            m.sequence    = 0;
            m.logTime     = 1'700'000'000'123'000'000ull + static_cast<uint64_t>(i) * 1'000'000ull;
            m.publishTime = m.logTime;
            m.data        = reinterpret_cast<const std::byte*>(json.data());
            m.dataSize    = json.size();
            ASSERT_TRUE(writer.write(m).ok());
        }
        writer.close();
    }

    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    Figure      fig({.width = 640, .height = 480});
    LineSeries* line = panel.plot_field(panel.files()[0].id, 0, &fig.subplot(1, 1, 1));
    ASSERT_NE(line, nullptr) << panel.status();
    EXPECT_NE(line->x_offset(), 0.0);
    // 1 ms steps on top of ~1.7e9 s survive (float alone would round to 128 s).
    for (size_t i = 0; i < 4; ++i)
        EXPECT_NEAR(x_at(*line, i), 1'700'000'000.123 + 0.001 * static_cast<double>(i), 1e-6);
    std::filesystem::remove(path);
}
#endif

TEST(LogBrowserPanel, DrawsWithImGui)
{
    spectra::ui::ThemeManager theme;   // the panel takes its colours from the theme
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    LogBrowserPanel panel;
    panel.set_visible(true);
    for (int frame = 0; frame < 2; ++frame)   // empty state
    {
        ImGui::NewFrame();
        panel.draw();
        ImGui::Render();
    }
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    for (const char* filter : {"", "gyro", "no-such-field"})   // tree, filtered, no match
    {
        panel.set_filter(filter);
        ImGui::NewFrame();
        panel.draw();
        ImGui::Render();
    }
    EXPECT_STREQ(panel.filter(), "no-such-field");
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
    EXPECT_EQ(panel.files().size(), 1u);
}

// ─── PX4 ULog ────────────────────────────────────────────────────────────────

namespace
{

// battery_status at 1..4 s; vehicle_status with three modes (Manual, Position,
// Hold), armed at 3 s and disarmed at 4 s.
std::string write_flight_ulog(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_status");
    const uint8_t nav[4] = {0, 2, 2, 4};
    const uint8_t arm[4] = {1, 1, 2, 1};
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const float   bat[2] = {12.0f - 0.1f * static_cast<float>(i), 5.0f};
        const uint8_t st[3]  = {nav[i - 1], arm[i - 1], 0};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, i * 1000000, st, sizeof(st));
    }
    return builder.write_to_file(temp_path(name + ".ulg"));
}

size_t band_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (dynamic_cast<const spectra::BandSeries*>(s.get()))
            ++n;
    return n;
}

size_t event_line_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (s->is_reference_line() && !dynamic_cast<const spectra::BandSeries*>(s.get()))
            ++n;
    return n;
}

class LogBrowserPx4Test : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        const std::string name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
        path_                  = write_flight_ulog(name);
        presets_dir_           = temp_path(name + "_presets");
        std::filesystem::remove_all(presets_dir_);
        panel_.set_px4_presets_dir(presets_dir_);
        ASSERT_TRUE(panel_.open_file(path_)) << panel_.status();
        id_ = panel_.files().front().id;
        panel_.set_figure_factory(
            [this](const std::string& title) -> Figure*
            {
                titles_.push_back(title);
                figures_.push_back(std::make_unique<Figure>(spectra::FigureConfig{}));
                return figures_.back().get();
            });
    }
    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
        std::filesystem::remove_all(presets_dir_, ec);
    }

    LogBrowserPanel                      panel_;
    std::string                          path_;
    std::string                          presets_dir_;
    uint32_t                             id_ = 0;
    std::vector<std::string>             titles_;
    std::vector<std::unique_ptr<Figure>> figures_;
};

}   // namespace

TEST_F(LogBrowserPx4Test, AULogGetsThePx4View)
{
    const auto& file = panel_.files().front();
    ASSERT_NE(file.px4, nullptr);
    EXPECT_EQ(file.px4->timeline().spans.size(), 3u);
    EXPECT_TRUE(file.px4->fields().has_field("battery_status", 0, "voltage_v"));
}

TEST_F(LogBrowserPx4Test, FieldsComeWithFlightModesAndEventsThatToggle)
{
    Figure fig;
    Axes&  ax   = fig.subplot(1, 1, 1);
    auto*  line = panel_.plot_px4_field(id_, "battery_status", "voltage_v", 0, &ax);
    ASSERT_NE(line, nullptr) << panel_.status();
    EXPECT_EQ(line->label(), "battery_status.voltage_v");
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    EXPECT_EQ(field_count(ax), 1u);
    EXPECT_EQ(band_count(ax), 3u);
    const size_t events = panel_.files().front().px4->timeline().events.size();
    EXPECT_GE(events, 2u);   // armed, disarmed
    EXPECT_EQ(event_line_count(ax), events);

    // A second field on the same axes does not add the decorations again.
    ASSERT_NE(panel_.plot_px4_field(id_, "battery_status", "current_a", 0, &ax), nullptr);
    EXPECT_EQ(field_count(ax), 2u);
    EXPECT_EQ(band_count(ax), 3u);

    // The toggles apply when the figure is next on screen.
    auto& view = *panel_.files().front().px4;
    view.set_show_modes(false);
    panel_.update_figure(fig);
    EXPECT_EQ(band_count(ax), 0u);
    EXPECT_EQ(event_line_count(ax), events);
    view.set_show_events(false);
    panel_.update_figure(fig);
    EXPECT_EQ(event_line_count(ax), 0u);
    view.set_show_modes(true);
    view.set_show_events(true);
    panel_.update_figure(fig);
    EXPECT_EQ(band_count(ax), 3u);
    EXPECT_EQ(field_count(ax), 2u);

    // The bands follow the Y range.
    ax.ylim(-1000.0, 1000.0);
    panel_.update_figure(fig);
    for (const auto& s : ax.series())
    {
        if (auto* band = dynamic_cast<const spectra::BandSeries*>(s.get()))
        {
            EXPECT_LE(static_cast<double>(band->lower_values()[0]), -1000.0);
        }
    }

    EXPECT_EQ(panel_.plot_px4_field(id_, "battery_status", "nope", 0, &ax), nullptr);
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(panel_.plot_px4_field(id_ + 100, "battery_status", "voltage_v", 0, &ax), nullptr);
}

TEST(LogBrowserPx4, DerivedSignalsAreFieldsOfTheLog)
{
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    const auto& file = panel.files().front();
    ASSERT_NE(file.px4, nullptr);
    const auto fields = file.px4->fields().topic_fields("vehicle_attitude");
    EXPECT_NE(std::find(fields.begin(), fields.end(), "roll_deg"), fields.end());

    Figure fig;
    Axes&  ax   = fig.subplot(1, 1, 1);
    auto*  line = panel.plot_px4_field(file.id, "vehicle_attitude", "roll_deg", 0, &ax);
    ASSERT_NE(line, nullptr) << panel.status();
    EXPECT_EQ(line->y_data().size(), 10u);
}

TEST_F(LogBrowserPx4Test, DroppedFieldOrTopicPlots)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);

    auto payload      = spectra::px4::make_field_drag_payload("battery_status", "voltage_v");
    payload.source_id = id_;
    EXPECT_EQ(panel_.plot_px4_payload(payload, &ax), 1u);
    EXPECT_EQ(field_count(ax), 1u);

    // A whole topic: every field it has.
    auto topic      = spectra::px4::make_field_drag_payload("battery_status", "");
    topic.source_id = id_;
    EXPECT_GE(panel_.plot_px4_payload(topic, &ax), 2u);
    EXPECT_GE(field_count(ax), 3u);

    // A payload of a file that is not open, or of a live channel, plots nothing.
    payload.source_id = id_ + 100;
    EXPECT_EQ(panel_.plot_px4_payload(payload, &ax), 0u);
    auto live      = spectra::px4::make_field_drag_payload("HEARTBEAT", "type", -1, true);
    live.source_id = id_;
    EXPECT_EQ(panel_.plot_px4_payload(live, &ax), 0u);
}

TEST_F(LogBrowserPx4Test, PresetDrawsIntoANewFigure)
{
    const auto names = panel_.px4_preset_names();
    ASSERT_GE(names.size(), 7u);
    EXPECT_EQ(names.front(), "Flight Overview");

    ASSERT_TRUE(panel_.apply_px4_preset(id_, "Power")) << panel_.status();
    ASSERT_EQ(figures_.size(), 1u);
    EXPECT_EQ(titles_.front(), "Power - " + panel_.files().front().name);
    Figure& fig = *figures_.front();
    ASSERT_EQ(fig.axes().size(), 1u);
    Axes& ax = *fig.axes().front();
    EXPECT_EQ(band_count(ax), 3u);   // the time subplot is decorated
    ASSERT_NE(ax.twin(), nullptr);

    // A preset this log has nothing of creates no figure.
    EXPECT_FALSE(panel_.apply_px4_preset(id_, "GPS / EKF Health"));
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(figures_.size(), 1u);
    EXPECT_FALSE(panel_.apply_px4_preset(id_, "No Such Preset"));
    EXPECT_EQ(figures_.size(), 1u);
}

TEST_F(LogBrowserPx4Test, SavedPresetsAreListedAndApplied)
{
    std::filesystem::create_directories(presets_dir_);
    std::ofstream(std::filesystem::path(presets_dir_) / "My battery.json")
        << R"({"version":1,"groups":[{"title":"Volts","fields":[
             {"topic":"battery_status","field":"voltage_v"}]}]})";

    const auto names = panel_.px4_preset_names();
    EXPECT_EQ(names.back(), "My battery");
    ASSERT_TRUE(panel_.apply_px4_preset(id_, "My battery")) << panel_.status();
    ASSERT_EQ(figures_.size(), 1u);
    ASSERT_EQ(figures_.front()->axes().size(), 1u);
    EXPECT_EQ(figures_.front()->axes().front()->title(), "Volts");
}

TEST_F(LogBrowserPx4Test, CsvExportWritesThePlottedFields)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(panel_.plot_px4_field(id_, "battery_status", "voltage_v", 0, &ax), nullptr);
    ASSERT_NE(panel_.plot_px4_field(id_, "battery_status", "current_a", 0, &ax), nullptr);
    ASSERT_NE(panel_.plot_px4_field(id_, "battery_status", "voltage_v", 0, &ax), nullptr);

    const std::string csv = temp_path("px4_export.csv");
    ASSERT_TRUE(panel_.export_px4_csv(id_, fig, csv)) << panel_.status();
    std::ifstream     in(csv);
    std::stringstream ss;
    ss << in.rdbuf();
    in.close();
    std::filesystem::remove(csv);
    const std::string text = ss.str();
    EXPECT_EQ(text.substr(0, text.find('\n')),
              "time_s,battery_status.voltage_v,battery_status.current_a");
    EXPECT_NE(text.find("\n1.000000,"), std::string::npos);   // boot time, as plotted
    EXPECT_NE(text.find("11.9"), std::string::npos);

    // Nothing of this log in the figure: an error, and no file.
    Figure empty;
    empty.subplot(1, 1, 1);
    EXPECT_FALSE(panel_.export_px4_csv(id_, empty, csv));
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_FALSE(std::filesystem::exists(csv));
}

TEST_F(LogBrowserPx4Test, SeekCentresThePlotsOfTheLog)
{
    Figure fig;
    Axes&  ax    = fig.subplot(2, 1, 1);
    Axes&  other = fig.subplot(2, 1, 2);
    ASSERT_NE(panel_.plot_px4_field(id_, "battery_status", "voltage_v", 0, &ax), nullptr);
    ax.xlim(1.0, 3.0);
    other.xlim(100.0, 200.0);
    ASSERT_TRUE(panel_.center_px4_plots(id_, fig, 10.0));
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 9.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 11.0);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 100.0);   // not a plot of this log

    Figure none;
    none.subplot(1, 1, 1);
    EXPECT_FALSE(panel_.center_px4_plots(id_, none, 10.0));
}

TEST_F(LogBrowserPx4Test, DrawsTheULogViewWithImGui)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    Figure fig;
    ASSERT_TRUE(panel_.open_file(fixture_ulog()));   // two logs: fixed-height panels
    for (Figure* f : {static_cast<Figure*>(nullptr), &fig, &fig})
    {
        ImGui::NewFrame();
        panel_.draw(f);
        ImGui::Render();
    }
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
    EXPECT_EQ(panel_.files().size(), 2u);
}

// QA S1-18: the rail's Log Browser opened at 380x480 over the plot, too narrow
// for the ULog tabs (cut to "Metad..." / "Param...") and about three rows tall.
TEST_F(LogBrowserPx4Test, OpensWideAndTallEnoughForTheULogTabs)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1500.0f, 950.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    panel_.set_visible(true);
    Figure fig;
    for (int i = 0; i < 2; ++i)
    {
        ImGui::NewFrame();
        panel_.draw(&fig);
        ImGui::Render();
    }
    const ImGuiWindow* w = ImGui::FindWindowByName("Log Browser");
    ASSERT_NE(w, nullptr);
    EXPECT_GE(w->Size.x, 500.0f);
    EXPECT_GE(w->Size.y, 600.0f);
    EXPECT_LE(w->Pos.y + w->Size.y, io.DisplaySize.y);
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}
