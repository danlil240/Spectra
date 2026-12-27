// Plots of PX4 logs shared by spectra-px4 and the main app's log browser
// (adapters/px4/ui/px4_log_plots.hpp): flight-mode bands and event lines, one field
// as a series, preset figures and centring the view on a time.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"
#include "ulog_builder.hpp"

using namespace spectra;
using namespace spectra::px4;

namespace
{

// battery_status at 1..4 s; vehicle_status with three modes (Manual 1-2 s,
// Position 2-4 s, Hold from 4 s), armed at 3 s and disarmed at 4 s; sensor_test.a,
// a 10 Hz sine sampled at 100 Hz from 1 s to 5 s.
std::string write_flight_log(const std::string& name)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    builder.add_format("sensor_test:uint64_t timestamp;float a");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_status");
    builder.add_subscription(0, 3, "sensor_test");
    const uint8_t nav[4] = {0, 2, 2, 4};
    const uint8_t arm[4] = {1, 1, 2, 1};
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const float   bat[2] = {12.0f - 0.1f * static_cast<float>(i), 5.0f};
        const uint8_t st[3]  = {nav[i - 1], arm[i - 1], 0};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, i * 1000000, st, sizeof(st));
    }
    for (uint64_t k = 0; k < 400; ++k)
    {
        const double t = 1.0 + static_cast<double>(k) / 100.0;
        const float  a = static_cast<float>(std::sin(2.0 * std::numbers::pi * 10.0 * t));
        builder.add_data(3,
                         static_cast<uint64_t>(std::llround(t * 1e6)),
                         reinterpret_cast<const uint8_t*>(&a),
                         sizeof(a));
    }
    const auto path =
        std::filesystem::temp_directory_path() / ("spectra_px4_log_plots_" + name + ".ulg");
    return builder.write_to_file(path.string());
}

struct Decor
{
    size_t bands{0};
    size_t lines{0};
    size_t fields{0};
};

Decor count(const Axes& ax)
{
    Decor d;
    for (const auto& s : ax.series())
    {
        if (dynamic_cast<const BandSeries*>(s.get()))
            ++d.bands;
        else if (s->is_reference_line())
            ++d.lines;
        else
            ++d.fields;
    }
    return d;
}

Px4Session parse(const std::string& json)
{
    Px4Session  s;
    std::string err;
    EXPECT_TRUE(s.from_json_text(json, err)) << err;
    return s;
}

class Px4LogPlotsTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        path_ = write_flight_log(::testing::UnitTest::GetInstance()->current_test_info()->name());
        ASSERT_TRUE(reader_.open(path_));
    }
    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    std::string         path_;
    logs::ULogLogReader reader_;
};

}   // namespace

TEST_F(Px4LogPlotsTest, PlotFieldReadsTheLoggedValues)
{
    const Px4LogFields log(reader_);
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::string        error;
    LineSeries*        line = plot_px4_field(ax, log, "battery_status", "voltage_v", 0, error);
    ASSERT_NE(line, nullptr) << error;
    EXPECT_EQ(line->label(), "battery_status.voltage_v");
    ASSERT_EQ(line->y_data().size(), 4u);
    EXPECT_FLOAT_EQ(line->y_data()[0], 11.9f);
    EXPECT_NEAR(line->x_offset() + static_cast<double>(line->x_data()[3]), 4.0, 1e-6);

    EXPECT_EQ(plot_px4_field(ax, log, "battery_status", "no_such_field", 0, error), nullptr);
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(ax.series().size(), 1u);
}

// Rows of (double latitude, int64 clock): 1e-10 of a degree and one microsecond
// apart, which a float cannot tell apart.
TEST_F(Px4LogPlotsTest, DoublesAndLargeIntegersReachThePlotWithEveryDigit)
{
    ULogBuilder builder;
    builder.add_format("fix:uint64_t timestamp;double lat;int64_t utc_us");
    builder.add_subscription(0, 1, "fix");
    const double  lat[2] = {12.3456789012, 12.3456789013};
    const int64_t utc[2] = {1700000000123456, 1700000000123457};
    for (int i = 0; i < 2; ++i)
    {
        uint8_t row[16];
        std::memcpy(row, &lat[i], 8);
        std::memcpy(row + 8, &utc[i], 8);
        builder.add_data(1, 1000000 + static_cast<uint64_t>(i) * 100000, row, sizeof(row));
    }
    const std::string path = builder.write_to_file(
        (std::filesystem::temp_directory_path() / "spectra_px4_log_plots_digits_fix.ulg").string());
    logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::string        error;
    const LineSeries*  a  = plot_px4_field(ax, log, "fix", "lat", 0, error);
    const LineSeries*  b  = plot_px4_field(ax, log, "fix", "utc_us", 0, error);
    const LineSeries*  c  = plot_px4_field(ax, log, "formula", "fix.lat * 2", 0, error);
    const LineSeries*  e7 = plot_px4_field(ax, log, "fix", "lat", 0, error, "", 1e7);
    ASSERT_TRUE(a && b && c && e7) << error;
    for (size_t i = 0; i < 2; ++i)
    {
        EXPECT_DOUBLE_EQ(a->y_offset() + a->y_at(i), lat[i]);
        EXPECT_DOUBLE_EQ(b->y_offset() + b->y_at(i), static_cast<double>(utc[i]));
        EXPECT_DOUBLE_EQ(c->y_offset() + c->y_at(i), 2.0 * lat[i]);
        EXPECT_DOUBLE_EQ(e7->y_offset() + e7->y_at(i), 1e7 * lat[i]);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// A mode, a flag or a count has no values in between; a text has no numbers at all.
TEST_F(Px4LogPlotsTest, WholeNumberFieldsAreDrawnAsSteps)
{
    ULogBuilder builder;
    builder.add_format(
        "st:uint64_t timestamp;float a;uint8_t mode;bool on;char[4] word;uint8_t[2] n");
    builder.add_subscription(0, 1, "st");
    for (uint8_t i = 0; i < 3; ++i)
    {
        uint8_t row[12] = {0, 0, 0, 0, i, uint8_t(i % 2), 'a', 'b', 0, 0, i, 7};
        builder.add_data(1, 1000000 + static_cast<uint64_t>(i) * 100000, row, sizeof(row));
    }
    const std::string path = builder.write_to_file(
        (std::filesystem::temp_directory_path() / "spectra_px4_log_plots_steps.ulg").string());
    {
        logs::ULogLogReader reader;
        ASSERT_TRUE(reader.open(path));
        const Px4LogFields log(reader);
        Figure             fig;
        Axes&              ax    = fig.subplot(1, 1, 1);
        const auto         style = [&](const char* field, const char* topic = "st")
        {
            std::string       error;
            const LineSeries* line = plot_px4_field(ax, log, topic, field, 0, error);
            EXPECT_NE(line, nullptr) << error;
            return line ? line->draw_style() : DrawStyle::StepsMid;
        };
        EXPECT_EQ(style("mode"), DrawStyle::StepsPost);
        EXPECT_EQ(style("on"), DrawStyle::StepsPost);
        EXPECT_EQ(style("n[1]"), DrawStyle::StepsPost);
        EXPECT_EQ(style("a"), DrawStyle::Default);
        EXPECT_EQ(style("st.mode * 2", "formula"), DrawStyle::Default);

        std::string error;
        EXPECT_TRUE(reader.find_field("st", "word"));
        EXPECT_EQ(plot_px4_field(ax, log, "st", "word", 0, error), nullptr);
        EXPECT_FALSE(log.has_field("st", 0, "word"));
        const auto fields = log.topic_fields("st");
        EXPECT_EQ(std::count(fields.begin(), fields.end(), "word"), 0);
        EXPECT_EQ(std::count(fields.begin(), fields.end(), "mode"), 1);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// A dropout of 0.8 s between two stretches at 50 Hz: the line breaks there, and a
// band marks it.
TEST_F(Px4LogPlotsTest, ADropoutBreaksTheLineAndIsMarked)
{
    ULogBuilder builder;
    builder.add_format("imu:uint64_t timestamp;float a");
    builder.add_subscription(0, 1, "imu");
    const float a   = 2.0f;
    const auto  row = [&](uint64_t us)
    { builder.add_data(1, us, reinterpret_cast<const uint8_t*>(&a), sizeof(a)); };
    for (uint64_t i = 0; i < 50; ++i)
        row(1000000 + i * 20000);
    builder.add_dropout(800);
    for (uint64_t i = 0; i < 50; ++i)
        row(2780000 + i * 20000);
    const std::string path = builder.write_to_file(
        (std::filesystem::temp_directory_path() / "spectra_px4_log_plots_dropout.ulg").string());
    logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::string        error;
    const LineSeries*  line = plot_px4_field(ax, log, "imu", "a", 0, error);
    ASSERT_NE(line, nullptr) << error;
    ASSERT_EQ(line->point_count(), 101u);
    EXPECT_TRUE(std::isnan(line->y_at(50)));

    const Px4Timeline timeline = build_px4_timeline(reader.ulog());
    ASSERT_EQ(timeline.dropouts.size(), 1u);
    EXPECT_NEAR(timeline.dropouts[0].t0, 1.98, 1e-6);
    EXPECT_NEAR(timeline.dropouts[0].t1, 2.78, 1e-6);
    const std::vector<Series*> decor = add_timeline(ax, timeline, true, true);
    ASSERT_EQ(decor.size(), 1u);
    EXPECT_EQ(decor[0]->label(), "Dropout 800 ms");
    EXPECT_TRUE(decor[0]->excluded_from_autoscale());
    EXPECT_EQ(add_timeline(ax, timeline, true, false).size(), 0u);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST_F(Px4LogPlotsTest, TimelineAddsBandsAndEventLinesOutsideAutoscaleAndLegend)
{
    const Px4Timeline timeline = build_px4_timeline(reader_.ulog());
    ASSERT_EQ(timeline.spans.size(), 3u);
    ASSERT_GE(timeline.events.size(), 2u);   // armed, disarmed

    const Px4LogFields log(reader_);
    Figure             fig;
    Axes&              ax = fig.subplot(1, 1, 1);
    std::string        error;
    ASSERT_NE(plot_px4_field(ax, log, "battery_status", "voltage_v", 0, error), nullptr);
    ax.auto_fit();

    std::vector<Series*> decor = add_timeline(ax, timeline, true, true);
    EXPECT_EQ(decor.size(), timeline.spans.size() + timeline.events.size());
    const Decor d = count(ax);
    EXPECT_EQ(d.bands, 3u);
    EXPECT_EQ(d.lines, timeline.events.size());
    EXPECT_EQ(d.fields, 1u);
    for (Series* s : decor)
    {
        EXPECT_TRUE(s->excluded_from_autoscale());
        EXPECT_FALSE(s->show_in_legend());
    }
    EXPECT_EQ(decor.front()->label(), timeline.spans.front().name);

    // Only modes, then only events.
    remove_series_from(ax, decor);
    EXPECT_TRUE(decor.empty());
    EXPECT_EQ(count(ax).bands + count(ax).lines, 0u);
    decor = add_timeline(ax, timeline, true, false);
    EXPECT_EQ(count(ax).bands, 3u);
    EXPECT_EQ(count(ax).lines, 0u);
    remove_series_from(ax, decor);
    decor = add_timeline(ax, timeline, false, true);
    EXPECT_EQ(count(ax).bands, 0u);
    EXPECT_EQ(count(ax).lines, timeline.events.size());

    // A time origin moves them with the data.
    remove_series_from(ax, decor);
    decor      = add_timeline(ax, timeline, true, false, 1.0);
    auto* band = dynamic_cast<BandSeries*>(decor.front());
    ASSERT_NE(band, nullptr);
    EXPECT_NEAR(band->x_offset() + static_cast<double>(band->x_values()[0]),
                timeline.spans.front().t0 - 1.0,
                1e-6);
}

TEST_F(Px4LogPlotsTest, ModeBandsFollowTheYRange)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.ylim(0.0, 1.0);
    std::vector<Series*> decor;
    decor.push_back(add_mode_band(ax, 1.0, 2.0, 0, "Manual"));
    auto* band = dynamic_cast<BandSeries*>(decor.front());
    ASSERT_NE(band, nullptr);

    ax.ylim(-500.0, 500.0);
    refit_mode_bands(ax, decor);
    EXPECT_LE(static_cast<double>(band->lower_values()[0]), -500.0);
    EXPECT_GE(static_cast<double>(band->upper_values()[0]), 500.0);
    EXPECT_TRUE(axes_hold(ax, band));

    // A band no longer on the axes is left alone.
    std::vector<Series*> gone = decor;
    remove_series_from(ax, decor);
    EXPECT_FALSE(axes_hold(ax, gone.front()));
}

TEST_F(Px4LogPlotsTest, RefitNeverTouchesASeriesTheAxesNoLongerHold)
{
    // A decoration deleted in the Inspector leaves a freed pointer in the
    // list.  Stand in for freed memory with zeroed bytes (no vtable): refit
    // must reject the pointer before it dereferences it.
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.ylim(0.0, 1.0);
    std::vector<Series*> decor;
    decor.push_back(add_mode_band(ax, 1.0, 2.0, 0, "Manual"));
    alignas(std::max_align_t) unsigned char freed[256] = {};
    decor.insert(decor.begin(), reinterpret_cast<Series*>(freed));

    ax.ylim(-500.0, 500.0);
    refit_mode_bands(ax, decor);
    auto* band = dynamic_cast<BandSeries*>(decor.back());
    ASSERT_NE(band, nullptr);
    EXPECT_LE(static_cast<double>(band->lower_values()[0]), -500.0);
}

// The warnings stay behind arming, failsafes and errors.
TEST_F(Px4LogPlotsTest, WarningsAreFainterThanTheOtherEvents)
{
    Px4Timeline timeline;
    timeline.events = {{1.0, 1.0, Px4EventKind::Armed, "Armed"},
                       {2.0, 2.0, Px4EventKind::Message, "a warning", 4},
                       {3.0, 3.0, Px4EventKind::Message, "an error", 3}};
    Figure     fig;
    const auto lines = add_timeline(fig.subplot(1, 1, 1), timeline, false, true);
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_LT(lines[1]->opacity(), 0.5f * lines[0]->opacity());
    EXPECT_FLOAT_EQ(lines[2]->opacity(), lines[0]->opacity());
}

TEST_F(Px4LogPlotsTest, PresetFigureHasOneSubplotPerGroupThatTheLogHolds)
{
    const Px4LogFields   log(reader_);
    const BuiltinPreset* power = find_builtin_preset("Power");
    ASSERT_NE(power, nullptr);
    Px4Session    s = parse(power->json);
    Figure        fig;
    Px4PresetPlot out = plot_px4_preset(fig, s.groups, log);

    // Voltage and current are logged; the charge group's fields are not.
    EXPECT_EQ(out.groups, 1u);
    EXPECT_GE(out.missing.size(), 1u);
    ASSERT_EQ(fig.axes().size(), 1u);
    Axes& ax = *fig.axes().front();
    EXPECT_EQ(ax.title(), "Battery voltage and current");
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    ASSERT_NE(ax.twin(), nullptr);   // current on the right axis
    EXPECT_EQ(ax.twin()->ylabel(), "A");
    EXPECT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(ax.twin()->series().size(), 1u);
    ASSERT_EQ(out.fields.size(), 2u);
    EXPECT_EQ(out.fields[1].path, "current_a");
    ASSERT_EQ(out.time_axes.size(), 1u);
    EXPECT_EQ(out.time_axes.front(), &ax);
}

TEST_F(Px4LogPlotsTest, PresetFigureDrawsSpectrumAndSpectrogramGroups)
{
    const Px4LogFields log(reader_);
    Px4Session         s = parse(R"({"version":1,"groups":[
        {"title":"Signal","fields":[{"topic":"sensor_test","field":"a"}]},
        {"title":"PSD","kind":"spectrum","fields":[{"topic":"sensor_test","field":"a"}]},
        {"title":"Over time","kind":"spectrogram","fields":[{"topic":"sensor_test","field":"a"}]},
        {"title":"Absent","fields":[{"topic":"nothing","field":"x"}]}]})");
    Figure             fig;
    Px4PresetPlot      out = plot_px4_preset(fig, s.groups, log);

    EXPECT_EQ(out.groups, 3u);
    EXPECT_EQ(out.missing, std::vector<std::string>{"nothing.x"});
    ASSERT_EQ(fig.axes().size(), 3u);
    EXPECT_EQ(out.time_axes.size(), 1u);   // decorations go on the time subplot only

    const Axes& psd = *fig.axes()[1];
    EXPECT_EQ(psd.xlabel(), "Frequency [Hz]");
    ASSERT_EQ(psd.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(psd.series().front().get());
    ASSERT_NE(line, nullptr);
    const auto db   = line->y_data();
    size_t     peak = 0;
    for (size_t i = 1; i < db.size(); ++i)
        if (db[i] > db[peak])
            peak = i;
    EXPECT_NEAR(line->x_offset() + static_cast<double>(line->x_data()[peak]), 10.0, 1.0);

    const Axes& sg = *fig.axes()[2];
    EXPECT_TRUE(sg.colorbar_visible());
    ASSERT_EQ(sg.series().size(), 1u);
    EXPECT_NE(dynamic_cast<const ImageSeries*>(sg.series().front().get()), nullptr);
}

// Two logs: every kind of plot shows both, not only those over time.
TEST_F(Px4LogPlotsTest, ASpectrumAndATrajectoryShowTheComparedLogToo)
{
    ULogBuilder builder;
    builder.add_format("sensor_test:uint64_t timestamp;float a;float b;float c");
    builder.add_subscription(0, 1, "sensor_test");
    for (uint64_t k = 0; k < 400; ++k)
    {
        const double t = 1.0 + static_cast<double>(k) / 100.0;
        // 20 Hz, where the first log has 10 Hz.
        const float v[3] = {static_cast<float>(std::sin(2.0 * std::numbers::pi * 20.0 * t)),
                            static_cast<float>(k),
                            1.0f};
        builder.add_data(1,
                         static_cast<uint64_t>(std::llround(t * 1e6)),
                         reinterpret_cast<const uint8_t*>(v),
                         sizeof(v));
    }
    const std::string   other_path = builder.write_to_file(path_ + ".other.ulg");
    logs::ULogLogReader other_reader;
    ASSERT_TRUE(other_reader.open(other_path));
    const Px4LogFields log(reader_);
    const Px4LogFields other(other_reader);

    Px4Session          s = parse(R"({"version":1,"groups":[
        {"title":"PSD","kind":"spectrum","fields":[{"topic":"sensor_test","field":"a"}]},
        {"title":"Path","kind":"trajectory","fields":[
            {"topic":"sensor_test","field":"a","label":"x"},
            {"topic":"sensor_test","field":"a","label":"way"}]},
        {"title":"Over time","kind":"spectrogram","fields":[
            {"topic":"sensor_test","field":"a"}]}]})");
    Figure              fig;
    const Px4PresetPlot out = plot_px4_layout(fig, s.groups, {&log, &other, {}});
    ASSERT_EQ(out.groups, 3u);
    const auto peak_hz = [](const Series& series)
    {
        const auto& line = dynamic_cast<const LineSeries&>(series);
        const auto  db   = line.y_data();
        size_t      peak = 0;
        for (size_t i = 1; i < db.size(); ++i)
            if (db[i] > db[peak])
                peak = i;
        return line.x_offset() + static_cast<double>(line.x_data()[peak]);
    };
    const Axes& psd = *fig.axes()[0];
    ASSERT_EQ(psd.series().size(), 2u);
    EXPECT_NEAR(peak_hz(*psd.series()[0]), 10.0, 1.0);
    EXPECT_NEAR(peak_hz(*psd.series()[1]), 20.0, 1.0);
    EXPECT_EQ(psd.series()[1]->label().rfind(kComparisonPrefix, 0), 0u) << psd.series()[1]->label();
    ASSERT_EQ(fig.axes()[1]->series().size(), 2u);
    EXPECT_EQ(fig.axes()[1]->series()[1]->label(), "B: way");
    EXPECT_EQ(fig.axes()[2]->series().size(), 1u);   // one image

    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

// A track needs both of its fields in the other log.
TEST_F(Px4LogPlotsTest, ATrajectoryTheComparedLogLacksIsDrawnOnce)
{
    const auto* first = "battery_status:uint64_t timestamp;float voltage_v";   // no current_a
    ULogBuilder builder;
    builder.add_format(first);
    builder.add_subscription(0, 1, "battery_status");
    const float volts = 12.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&volts), sizeof(volts));
    const std::string   other_path = builder.write_to_file(path_ + ".other.ulg");
    logs::ULogLogReader other_reader;
    ASSERT_TRUE(other_reader.open(other_path));
    const Px4LogFields log(reader_);
    const Px4LogFields other(other_reader);
    for (const char* order : {R"({"topic":"battery_status","field":"voltage_v"},
                                 {"topic":"battery_status","field":"current_a"})",
                              R"({"topic":"battery_status","field":"current_a"},
                                 {"topic":"battery_status","field":"voltage_v"})"})
    {
        Px4Session               s = parse(std::string(R"({"version":1,"groups":[
            {"title":"Path","kind":"trajectory","fields":[)")
                             + order + "]}]}");
        std::vector<std::string> missing;
        const auto               plan = px4_plan_layout(s.groups, {&log, &other, {}}, missing);
        ASSERT_EQ(plan.size(), 1u);
        EXPECT_EQ(plan[0].fields.size(), 2u) << order;
    }
    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

// Lines the log has a topic for but not one value of are named, not dropped in silence.
TEST_F(Px4LogPlotsTest, LinesWithoutAValueAreNamed)
{
    ULogBuilder builder;
    builder.add_format("fused:uint64_t timestamp;float good;float empty");
    builder.add_format("actuator_motors:uint64_t timestamp;float control");
    builder.add_subscription(0, 1, "fused");
    builder.add_subscription(0, 2, "actuator_motors");
    const float nan = std::nanf("");
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const float v[2] = {static_cast<float>(i), nan};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(v), sizeof(v));
        builder.add_data(2, i * 1000000, reinterpret_cast<const uint8_t*>(&nan), sizeof(nan));
    }
    const std::string   path = builder.write_to_file(path_ + ".nan.ulg");
    logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields  log(reader);
    Px4Session          s = parse(R"({"version":1,"groups":[{"title":"G","fields":[
        {"topic":"fused","field":"good","label":"good"},
        {"topic":"fused","field":"empty","label":"the empty one"},
        {"topic":"actuator_motors","field":"control","label":"Motor 7"}]}]})");
    Figure              fig;
    const Px4PresetPlot out = plot_px4_preset(fig, s.groups, log);
    EXPECT_EQ(out.no_values, std::vector<std::string>{"G: the empty one"});
    EXPECT_TRUE(out.missing.empty());
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// Five plots in two columns leave a place free: the sixth goes there, the seventh into a new
// row, from the left.
TEST(Px4LogPlots, ANewSubplotTakesTheFreePlaceFirst)
{
    Figure      fig;
    const float x[2] = {0.0f, 1.0f};
    for (int i = 1; i <= 5; ++i)
        fig.subplot(3, 2, i).line(x, x);
    Axes* sixth = empty_subplot(fig);
    ASSERT_NE(sixth, nullptr);
    ASSERT_EQ(fig.axes().size(), 6u);
    EXPECT_EQ(fig.axes()[5].get(), sixth);
    EXPECT_EQ(fig.grid_rows(), 3);
    EXPECT_EQ(empty_subplot(fig), sixth);   // still empty
    sixth->line(x, x);

    Axes* seventh = empty_subplot(fig);
    ASSERT_NE(seventh, nullptr);
    EXPECT_EQ(fig.grid_rows(), 4);
    EXPECT_EQ(fig.grid_cols(), 2);
    ASSERT_GE(fig.axes().size(), 7u);
    EXPECT_EQ(fig.axes()[6].get(), seventh);
}

TEST(Px4LogPlots, AWindowScrollsToANewSubplot)
{
    Figure fig;
    Axes&  ax = fig.subplot(2, 1, 1);
    Axes&  lo = fig.subplot(2, 1, 2);
    EXPECT_FALSE(scroll_to_subplot(fig, lo.instance_id(), {0.0f, 0.0f, 800.0f, 600.0f}));

    ax.set_viewport({60.0f, 40.0f, 700.0f, 300.0f});
    lo.set_viewport({60.0f, 700.0f, 700.0f, 300.0f});
    EXPECT_TRUE(scroll_to_subplot(fig, ax.instance_id(), {0.0f, 0.0f, 800.0f, 600.0f}));
    EXPECT_FLOAT_EQ(fig.scroll_offset_y(), 0.0f);   // in view already
    EXPECT_TRUE(scroll_to_subplot(fig, lo.instance_id(), {0.0f, 0.0f, 800.0f, 600.0f}));
    EXPECT_GE(fig.scroll_offset_y(), 400.0f);
    EXPECT_FALSE(scroll_to_subplot(fig, 0, {0.0f, 0.0f, 800.0f, 600.0f}));
}

// The names of the flight modes stand between the plots, not over their curves.
TEST(Px4LogPlots, TheFlightModeStripStandsAboveATitle)
{
    Figure fig;
    Axes&  first  = fig.subplot(2, 1, 1);
    Axes&  second = fig.subplot(2, 1, 2);
    first.title("Attitude");
    second.title("Rates");
    second.sharex(first);
    const Axes* const both[] = {&first, &second};
    const Rect        area{0.0f, 70.0f, 800.0f, 600.0f};

    // Where a window puts them: 40 px of margin above, 50 px between two plots.
    first.set_viewport({60.0f, 110.0f, 700.0f, 150.0f});
    second.set_viewport({60.0f, 310.0f, 700.0f, 150.0f});
    first.set_tick_labels_visible(false, true);
    StripPlace at = place_mode_strip(fig, both, area, 16.0f);
    EXPECT_EQ(at.axes, &first);
    EXPECT_GE(at.y, area.y);
    EXPECT_LE(at.y + 16.0f, 110.0f - 17.0f);   // clear of the title

    // The page is scrolled: the first plot that has the strip in view.
    first.set_viewport({60.0f, 40.0f, 700.0f, 150.0f});
    second.set_viewport({60.0f, 240.0f, 700.0f, 150.0f});
    at = place_mode_strip(fig, both, area, 16.0f);
    EXPECT_EQ(at.axes, &second);
    EXPECT_GT(at.y, 190.0f);
    EXPECT_LE(at.y + 16.0f, 240.0f - 17.0f);

    // Numbers below the plot above leave no room: along the top edge, as a last resort.
    first.set_tick_labels_visible(true, true);
    at = place_mode_strip(fig, both, area, 16.0f);
    EXPECT_EQ(at.axes, &second);
    EXPECT_FLOAT_EQ(at.y, 240.0f);

    first.set_viewport({60.0f, -400.0f, 700.0f, 150.0f});
    second.set_viewport({60.0f, -200.0f, 700.0f, 150.0f});
    EXPECT_EQ(place_mode_strip(fig, both, area, 16.0f).axes, nullptr);
}

TEST_F(Px4LogPlotsTest, PresetTimeSubplotsShareTheirXAxis)
{
    const Px4LogFields log(reader_);
    Px4Session         s = parse(R"({"version":1,"groups":[
        {"title":"Volts","fields":[{"topic":"battery_status","field":"voltage_v"}]},
        {"title":"PSD","kind":"spectrum","fields":[{"topic":"sensor_test","field":"a"}]},
        {"title":"Signal","fields":[{"topic":"sensor_test","field":"a"}]}]})");
    Figure             fig;
    Px4PresetPlot      out = plot_px4_preset(fig, s.groups, log);
    ASSERT_EQ(out.time_axes.size(), 2u);
    out.time_axes[0]->xlim(2.0, 3.0);
    EXPECT_DOUBLE_EQ(out.time_axes[1]->x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(out.time_axes[1]->x_limits().max, 3.0);
    // The spectrum keeps its frequency axis.
    EXPECT_GT(fig.axes()[1]->x_limits().max, 10.0);
}

TEST_F(Px4LogPlotsTest, PresetWithNothingLoggedDrawsNothing)
{
    const Px4LogFields log(reader_);
    Px4Session         s = parse(R"({"version":1,"groups":[
        {"title":"Absent","fields":[{"topic":"nothing","field":"x"}]}]})");
    Figure             fig;
    Px4PresetPlot      out = plot_px4_preset(fig, s.groups, log);
    EXPECT_EQ(out.groups, 0u);
    EXPECT_TRUE(fig.axes().empty());
}

TEST(Px4LogPlots, AutoPlotGridKeepsPlotsUsable)
{
    EXPECT_EQ(px4_auto_plot_grid(1), (std::pair<int, int>{1, 1}));
    EXPECT_EQ(px4_auto_plot_grid(3), (std::pair<int, int>{3, 1}));
    EXPECT_EQ(px4_auto_plot_grid(4), (std::pair<int, int>{2, 2}));
    EXPECT_EQ(px4_auto_plot_grid(6), (std::pair<int, int>{3, 2}));
    // Never a third column: the legends beside the plots keep their room (QA S7-15).
    EXPECT_EQ(px4_auto_plot_grid(7), (std::pair<int, int>{4, 2}));
    EXPECT_EQ(px4_auto_plot_grid(8), (std::pair<int, int>{4, 2}));
    EXPECT_EQ(px4_auto_plot_grid(9), (std::pair<int, int>{5, 2}));
    EXPECT_EQ(px4_auto_plot_grid(10), (std::pair<int, int>{5, 2}));
}

TEST(Px4LogPlots, ATimeIsShownWithoutLeavingTheData)
{
    using spectra::AxisLimits;
    const AxisLimits data{0.0, 100.0};
    EXPECT_FALSE(view_showing({0.0, 100.0}, data, 2.0));   // in view: the plot stays
    EXPECT_FALSE(view_showing({10.0, 20.0}, data, 20.0));
    const auto expect = [&](AxisLimits view, double t, double lo, double hi)
    {
        const auto to = view_showing(view, data, t);
        ASSERT_TRUE(to.has_value());
        EXPECT_DOUBLE_EQ(to->min, lo);
        EXPECT_DOUBLE_EQ(to->max, hi);
    };
    expect({10.0, 20.0}, 50.0, 45.0, 55.0);
    expect({10.0, 20.0}, 2.0, 0.0, 10.0);
    expect({10.0, 20.0}, 99.0, 90.0, 100.0);
    expect({10.0, 20.0}, 130.0, 125.0, 135.0);    // outside the data itself
    expect({200.0, 400.0}, 50.0, -50.0, 150.0);   // wider than the data: all of it

    Figure fig;
    Axes&  a = fig.subplot(2, 1, 1);
    Axes&  b = fig.subplot(2, 1, 2);
    a.xlim(0.0, 10.0);
    b.sharex(a);
    std::vector<Axes*> axes{&a, &b, nullptr};
    show_time_on(axes, data, 50.0);
    EXPECT_DOUBLE_EQ(a.x_limits().min, 45.0);
    EXPECT_DOUBLE_EQ(b.x_limits().max, 55.0);
}
