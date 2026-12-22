// Unit tests for the spectra-px4 built-in presets and the ulog:// binding
// resolver (WO-31): the preset JSON, "any_of" alternatives, applying a preset
// to a log, and binding series to log fields by URI.
//
// Every file lives in a per-test temp directory; no OS file dialog is opened.

#include <gtest/gtest.h>

#include "px4_app_shell.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/px4_ulog_binding.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>

#include "ui/workspace/binding_resolver.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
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
        buf_.append(std::begin(magic), std::end(magic));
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

// battery_status (voltage_v, current_a) + vehicle_local_position (z, vx, vy, vz)
// with `with_second_instance`: a second battery_status instance (multi_id 1)
// whose values are 100 higher.
std::string write_basic_log(const std::string& path, bool with_second_instance = false)
{
    LogBuilder b;
    b.format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    b.format("vehicle_local_position:uint64_t timestamp;float z;float vx;float vy;float vz");
    b.subscribe(0, 1, "battery_status");
    b.subscribe(0, 2, "vehicle_local_position");
    if (with_second_instance)
        b.subscribe(1, 3, "battery_status");
    for (uint64_t t = 1; t <= 4; ++t)
    {
        const float ft     = static_cast<float>(t);
        const float bat[2] = {12.0f - 0.1f * ft, 5.0f + ft};
        const float pos[4] = {-ft, 0.5f, 0.25f, -0.1f * ft};
        b.data(1, t * 1000000, bat, 2);
        b.data(2, t * 1000000, pos, 4);
        if (with_second_instance)
        {
            const float bat2[2] = {112.0f - 0.1f * ft, 105.0f + ft};
            b.data(3, t * 1000000, bat2, 2);
        }
    }
    return b.write_to(path);
}

// vehicle_acceleration (xyz[3]) only: no sensor_combined, as on newer PX4.
std::string write_acceleration_log(const std::string& path, uint64_t samples = 3)
{
    LogBuilder b;
    b.format("vehicle_acceleration:uint64_t timestamp;float[3] xyz");
    b.subscribe(0, 1, "vehicle_acceleration");
    for (uint64_t t = 1; t <= samples; ++t)
    {
        const float ft     = static_cast<float>(t);
        const float xyz[3] = {ft, 2.0f * ft, 3.0f * ft};
        b.data(1, t * 1000000, xyz, 3);
    }
    return b.write_to(path);
}

class TempDir
{
   public:
    explicit TempDir(const std::string& name)
        : dir_(fs::temp_directory_path() / ("spectra_px4_presets_" + name))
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

   private:
    fs::path dir_;
};

size_t toast_count(Px4AppShell& shell, const std::string& title)
{
    size_t n = 0;
    for (const auto& t : shell.toasts().toasts())
        if (t.title == title)
            ++n;
    return n;
}

Px4Session parse_preset(const BuiltinPreset& preset)
{
    Px4Session  s;
    std::string err;
    EXPECT_TRUE(s.from_json_text(preset.json, err)) << preset.name << ": " << err;
    return s;
}

}   // namespace

// ---------------------------------------------------------------------------
// The preset data
// ---------------------------------------------------------------------------

TEST(Px4PresetsTest, EveryBuiltinPresetParsesAndHasSignals)
{
    const auto presets = builtin_presets();
    ASSERT_GE(presets.size(), 7u);

    std::set<std::string> names;
    for (const auto& p : presets)
    {
        // Each file names itself.
        EXPECT_FALSE(p.name.empty());
        EXPECT_TRUE(names.insert(p.name).second) << "duplicate preset " << p.name;
        EXPECT_FALSE(p.description.empty()) << p.name;

        const Px4Session s = parse_preset(p);
        EXPECT_FALSE(s.groups.empty()) << p.name;
        for (const auto& g : s.groups)
        {
            EXPECT_FALSE(g.title.empty()) << p.name;
            EXPECT_FALSE(g.fields.empty()) << p.name << ": " << g.title;
            for (const auto& f : g.fields)
            {
                EXPECT_FALSE(f.topic.empty()) << p.name;
                EXPECT_FALSE(f.field.empty()) << p.name;
                EXPECT_FALSE(f.label.empty()) << p.name;
                EXPECT_FALSE(f.live) << p.name << " must not hold live fields";
            }
        }
    }
    for (const char* wanted : {"Flight Overview",
                               "Attitude Tracking",
                               "Rate Tracking",
                               "Position Tracking",
                               "Vibration",
                               "Power",
                               "GPS / EKF Health"})
        EXPECT_NE(find_builtin_preset(wanted), nullptr) << wanted;
    EXPECT_EQ(find_builtin_preset("No Such Preset"), nullptr);
    EXPECT_STREQ(default_preset_name(), "Flight Overview");
}

TEST(Px4PresetsTest, FlightOverviewKeepsTheOldAutoPlotGroups)
{
    const Px4Session s = parse_preset(*find_builtin_preset("Flight Overview"));
    ASSERT_EQ(s.groups.size(), 9u);
    EXPECT_EQ(s.groups[0].title, "Attitude (deg)");
    EXPECT_EQ(s.groups[2].title, "Altitude (m)");
    ASSERT_EQ(s.groups[2].fields.size(), 2u);
    EXPECT_FLOAT_EQ(s.groups[2].fields[0].scale, -1.0f);
    EXPECT_EQ(s.groups[8].title, "Airspeed (m/s)");
    ASSERT_EQ(s.groups[1].fields.size(), 6u);
    EXPECT_EQ(s.groups[1].fields[0].key().path(), "xyz[0]");
}

// PX4 dropped vehicle_attitude_setpoint.roll_body in 2023: the overview read only
// that, so a current log showed no attitude at all (QA S7-02).
TEST(Px4PresetsTest, FlightOverviewShowsAttitudeAndSetpointOfACurrentLog)
{
    TempDir    dir("overview_att");
    LogBuilder b;
    b.format("vehicle_attitude:uint64_t timestamp;float[4] q");
    b.format("vehicle_attitude_setpoint:uint64_t timestamp;float[4] q_d");
    b.subscribe(0, 1, "vehicle_attitude");
    b.subscribe(0, 2, "vehicle_attitude_setpoint");
    // Roll of 30 degrees about X: q = (cos 15, sin 15, 0, 0).
    const float c = std::cos(0.2617994f), s = std::sin(0.2617994f);
    for (uint64_t t = 1; t <= 3; ++t)
    {
        const float q[4] = {c, s, 0.0f, 0.0f};
        b.data(1, t * 1000000, q, 4);
        b.data(2, t * 1000000, q, 4);
    }
    const auto      log = b.write_to(dir.path("flight.ulg"));
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));   // Flight Overview auto-plot

    const auto groups = shell.capture_session().groups;
    ASSERT_FALSE(groups.empty());
    EXPECT_EQ(groups[0].title, "Attitude (deg)");
    std::set<std::string> labels;
    for (const auto& f : groups[0].fields)
        labels.insert(f.label);
    for (const char* wanted : {"roll", "pitch", "yaw", "roll sp", "pitch sp", "yaw sp"})
        EXPECT_TRUE(labels.count(wanted)) << wanted;

    // The derived setpoint is already in degrees: no second conversion.
    for (const auto& ax : fig.axes())
        for (const auto& series : ax->series())
            if (series->label() == "roll sp")
            {
                auto* line = dynamic_cast<const spectra::LineSeries*>(series.get());
                ASSERT_NE(line, nullptr);
                ASSERT_FALSE(line->y_data().empty());
                EXPECT_NEAR(line->y_offset() + line->y_data()[0], 30.0, 0.01);
            }
}

// An alternative may convert units: the old roll_body (rad) stands in for roll_deg.
TEST(Px4PresetsTest, AnAlternativeCarriesItsOwnScale)
{
    const std::string text = R"({"version":1,"groups":[{"title":"Att","fields":[
        {"topic":"vehicle_attitude_setpoint","field":"roll_deg","label":"roll sp",
         "any_of":[{"topic":"vehicle_attitude_setpoint","field":"roll_body","scale":57.3}]}]}]})";
    Px4Session        base;
    std::string       err;
    ASSERT_TRUE(base.from_json_text(text, err)) << err;
    ASSERT_EQ(base.groups[0].fields[0].alternatives.size(), 1u);

    // Round trip keeps the alternative's scale.
    Px4Session again;
    ASSERT_TRUE(again.from_json_text(base.to_json_text(), err)) << err;
    ASSERT_EQ(again.groups[0].fields[0].alternatives.size(), 1u);
    ASSERT_TRUE(again.groups[0].fields[0].alternatives[0].scale.has_value());
    EXPECT_FLOAT_EQ(*again.groups[0].fields[0].alternatives[0].scale, 57.3f);

    // Only the old field: its scale is used.
    auto groups = base.groups;
    resolve_preset_fields(
        groups,
        [](const std::string&, uint8_t, const std::string& path) { return path == "roll_body"; },
        true);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].fields[0].field, "roll_body");
    EXPECT_FLOAT_EQ(groups[0].fields[0].scale, 57.3f);

    // The new field: the field's own scale stays.
    groups = base.groups;
    resolve_preset_fields(
        groups,
        [](const std::string&, uint8_t, const std::string& path) { return path == "roll_deg"; },
        true);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].fields[0].field, "roll_deg");
    EXPECT_FLOAT_EQ(groups[0].fields[0].scale, 1.0f);
}

TEST(Px4PresetsTest, AnyOfRoundTripsThroughTheSessionFormat)
{
    const std::string text = R"({"version":1,"groups":[{"title":"GPS","ylabel":"m",
        "ylabel_right":"sats","fields":[
        {"any_of":[{"topic":"sensor_gps"},{"topic":"vehicle_gps_position","multi_id":1}],
         "field":"eph","label":"eph"},
        {"topic":"sensor_gps","field":"satellites_used","right_axis":true}]}]})";
    Px4Session        s;
    std::string       err;
    ASSERT_TRUE(s.from_json_text(text, err)) << err;
    ASSERT_EQ(s.groups.size(), 1u);
    EXPECT_EQ(s.groups[0].ylabel_right, "sats");
    const auto& eph = s.groups[0].fields[0];
    EXPECT_EQ(eph.topic, "sensor_gps");
    ASSERT_EQ(eph.alternatives.size(), 1u);
    EXPECT_EQ(eph.alternatives[0].topic, "vehicle_gps_position");
    EXPECT_EQ(eph.alternatives[0].field, "eph");   // inherited
    EXPECT_EQ(eph.alternatives[0].multi_id, 1);
    EXPECT_TRUE(s.groups[0].fields[1].right_axis);

    Px4Session again;
    ASSERT_TRUE(again.from_json_text(s.to_json_text(), err)) << err;
    ASSERT_EQ(again.groups.size(), 1u);
    EXPECT_EQ(again.groups[0].ylabel_right, "sats");
    EXPECT_EQ(again.groups[0].fields[0].alternatives.size(), 1u);
    EXPECT_TRUE(again.groups[0].fields[1].right_axis);

    // A field with neither a topic nor alternatives is skipped, not fatal.
    ASSERT_TRUE(again.from_json_text(
        R"({"version":1,"groups":[{"title":"x","fields":[{"field":"a"},{"topic":"t","field":"b"}]}]})",
        err));
    ASSERT_EQ(again.groups.size(), 1u);
    EXPECT_EQ(again.groups[0].fields.size(), 1u);
}

TEST(Px4PresetsTest, AnyOfPicksTheSecondAlternativeWhenTheFirstTopicIsAbsent)
{
    const std::string text = R"({"version":1,"groups":[{"title":"GPS","fields":[
        {"any_of":[{"topic":"sensor_gps"},{"topic":"vehicle_gps_position"}],"field":"eph"},
        {"topic":"no_such_topic","field":"x"}]}]})";
    Px4Session        base;
    std::string       err;
    ASSERT_TRUE(base.from_json_text(text, err)) << err;

    const std::string label_of_first = base.groups[0].fields[0].label;
    EXPECT_EQ(label_of_first, "sensor_gps.eph");

    // Only the old topic is in the log.
    auto groups = base.groups;
    EXPECT_EQ(resolve_preset_fields(
                  groups,
                  [](const std::string& topic, uint8_t, const std::string& path)
                  { return topic == "vehicle_gps_position" && path == "eph"; },
                  /*drop_missing=*/true),
              1u);
    ASSERT_EQ(groups.size(), 1u);
    ASSERT_EQ(groups[0].fields.size(), 1u);   // the field with no source is dropped
    EXPECT_EQ(groups[0].fields[0].topic, "vehicle_gps_position");
    EXPECT_EQ(groups[0].fields[0].label, "vehicle_gps_position.eph");   // default label follows
    EXPECT_TRUE(groups[0].fields[0].alternatives.empty());

    // Both are there: the first wins.
    groups = base.groups;
    resolve_preset_fields(
        groups,
        [](const std::string& topic, uint8_t, const std::string&)
        { return topic == "sensor_gps" || topic == "vehicle_gps_position"; },
        true);
    EXPECT_EQ(groups[0].fields[0].topic, "sensor_gps");

    // Nothing there: dropped fields leave no group; kept fields stay as the first source.
    groups = base.groups;
    EXPECT_EQ(resolve_preset_fields(
                  groups,
                  [](const std::string&, uint8_t, const std::string&) { return false; },
                  true),
              0u);
    EXPECT_TRUE(groups.empty());
    groups = base.groups;
    resolve_preset_fields(
        groups,
        [](const std::string&, uint8_t, const std::string&) { return false; },
        false);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].fields.size(), 2u);
    EXPECT_EQ(groups[0].fields[0].topic, "sensor_gps");
}

// ---------------------------------------------------------------------------
// Applying presets to a log
// ---------------------------------------------------------------------------

TEST(Px4PresetsTest, PowerPresetPutsCurrentOnATwinAxisAndDropsWhatTheLogLacks)
{
    TempDir         dir("power");
    const auto      log = write_basic_log(dir.path("flight.ulg"));
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    ASSERT_TRUE(shell.apply_builtin_preset("Power"));
    shell.poll();

    // Only the voltage / current group resolves (no discharged_mah in this log).
    const auto groups = shell.capture_session().groups;
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].title, "Battery voltage and current");
    EXPECT_EQ(groups[0].ylabel_right, "A");
    ASSERT_EQ(groups[0].fields.size(), 2u);
    EXPECT_FALSE(groups[0].fields[0].right_axis);
    EXPECT_TRUE(groups[0].fields[1].right_axis);
    EXPECT_EQ(shell.last_layout_result().missing, 0u);

    ASSERT_EQ(fig.axes().size(), 1u);
    const spectra::Axes* ax = fig.axes()[0].get();
    ASSERT_EQ(ax->series().size(), 1u);   // voltage on the left
    ASSERT_NE(ax->twin(), nullptr);       // current on the right
    EXPECT_EQ(ax->twin()->series().size(), 1u);
    EXPECT_EQ(ax->twin()->get_ylabel(), "A");

    // The right-axis flag is part of the session, and a sync frame keeps the twin.
    EXPECT_NE(shell.capture_session().to_json_text().find("\"right_axis\": true"),
              std::string::npos);
    shell.poll();
    ASSERT_NE(fig.axes()[0]->twin(), nullptr);
    EXPECT_EQ(fig.axes()[0]->twin()->series().size(), 1u);
}

// QA S7-03: the twin made for Power's current stayed on the subplot as an empty 0..1
// right Y axis when a later layout put a group without a right-axis field there, and on
// the empty figure after Close All Plots.
TEST(Px4PresetsTest, ALayoutWithoutARightAxisFieldDropsTheEmptyTwin)
{
    TempDir         dir("twin_drop");
    const auto      log = write_basic_log(dir.path("flight.ulg"));
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    ASSERT_TRUE(shell.apply_builtin_preset("Power"));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_NE(fig.axes()[0]->twin(), nullptr);

    SubplotGroup g;
    g.title  = "Position";
    g.ylabel = "m";
    AutoPlotField f;
    f.topic = "vehicle_local_position";
    f.field = "z";
    g.fields.push_back(f);
    shell.apply_groups({g});
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->twin(), nullptr);

    ASSERT_TRUE(shell.apply_builtin_preset("Power"));
    shell.poll();
    ASSERT_NE(fig.axes()[0]->twin(), nullptr);
    shell.close_all_plots();
    shell.poll();
    ASSERT_FALSE(fig.axes().empty());
    EXPECT_EQ(fig.axes()[0]->twin(), nullptr);
}

TEST(Px4PresetsTest, AVibrationPresetFallsBackToTheTopicTheLogHas)
{
    TempDir         dir("vibration");
    const auto      log = write_acceleration_log(dir.path("flight.ulg"));
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    ASSERT_TRUE(shell.apply_builtin_preset("Vibration"));
    const auto groups = shell.capture_session().groups;
    // The gyro and IMU groups (and the gyro spectrum) have no source here; the acceleration
    // group and its spectrum do.
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_EQ(groups[1].title, "Accel spectrum");
    EXPECT_EQ(groups[1].kind, SubplotKind::Spectrum);
    EXPECT_EQ(groups[0].title, "Acceleration (m/s\xC2\xB2)");
    ASSERT_EQ(groups[0].fields.size(), 3u);
    EXPECT_EQ(groups[0].fields[0].topic, "vehicle_acceleration");
    EXPECT_EQ(groups[0].fields[1].key().path(), "xyz[1]");
    EXPECT_EQ(groups[0].fields[1].label, "ay");
    EXPECT_EQ(fig.axes().size(), 2u);
}

// The spectrum lines used to stay on the axes and were drawn in the next layout.
TEST(Px4PresetsTest, APresetAppliedOverASpectrumRemovesItsLines)
{
    TempDir    dir("over_spectrum");
    const auto log  = write_acceleration_log(dir.path("flight.ulg"), 512);
    auto       cfg  = Px4AppConfig{};
    cfg.presets_dir = dir.path("presets");
    fs::create_directories(cfg.presets_dir);
    {
        std::ofstream f(fs::path(cfg.presets_dir) / "spec.json");
        f << R"({"version":1,"groups":[{"title":"Spectrum","kind":"spectrum","fields":[
            {"topic":"vehicle_acceleration","field":"xyz[0]","label":"ax"},
            {"topic":"vehicle_acceleration","field":"xyz[1]","label":"ay"}]}]})";
        std::ofstream g(fs::path(cfg.presets_dir) / "time.json");
        g << R"({"version":1,"groups":[{"title":"Accel","fields":[
            {"topic":"vehicle_acceleration","field":"xyz[2]","label":"az"}]}]})";
    }
    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    ASSERT_TRUE(shell.apply_preset("spec"));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_EQ(fig.axes()[0]->series().size(), 2u);

    ASSERT_TRUE(shell.apply_preset("time"));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_EQ(fig.axes()[0]->series().size(), 1u);
    EXPECT_EQ(fig.axes()[0]->series()[0]->label(), "az");

    // And back again: the spectrum is drawn once.
    ASSERT_TRUE(shell.apply_preset("spec"));
    shell.poll();
    EXPECT_EQ(fig.axes()[0]->series().size(), 2u);
}

TEST(Px4PresetsTest, ASpectrogramIsDrawnOnTheTimeAxisAndComesBackFromASession)
{
    TempDir    dir("spectrogram");
    const auto log  = write_acceleration_log(dir.path("flight.ulg"), 512);
    auto       cfg  = Px4AppConfig{};
    cfg.presets_dir = dir.path("presets");
    fs::create_directories(cfg.presets_dir);
    {
        std::ofstream f(fs::path(cfg.presets_dir) / "time.json");
        f << R"({"version":1,"groups":[{"title":"Accel","fields":[
            {"topic":"vehicle_acceleration","field":"xyz[0]","label":"ax"}]}]})";
    }
    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    ASSERT_TRUE(shell.apply_preset("time"));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    const spectra::Series* line = nullptr;
    for (const auto& s : fig.axes()[0]->series())
        if (shell.is_field_series(s.get()))
            line = s.get();
    ASSERT_NE(line, nullptr);

    EXPECT_FALSE(shell.show_spectrogram_for_series(nullptr));
    ASSERT_TRUE(shell.show_spectrogram_for_series(line));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 2u);
    spectra::Axes& ax = *fig.axes_mut()[1];
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* img = dynamic_cast<const spectra::ImageSeries*>(ax.series()[0].get());
    ASSERT_NE(img, nullptr);
    EXPECT_FALSE(shell.is_field_series(img));
    EXPECT_EQ(ax.title(), "ax spectrogram");
    EXPECT_EQ(ax.get_ylabel(), "Frequency [Hz]");
    EXPECT_TRUE(ax.colorbar_visible());
    EXPECT_FALSE(fig.axes()[0]->colorbar_visible());
    EXPECT_NEAR(img->x0(), 1.0, 20.0);   // samples at 1 s to 512 s
    EXPECT_NEAR(img->x1(), 512.0, 20.0);
    EXPECT_NEAR(img->y1(), 0.5, 0.05);   // half of the 1 Hz sample rate
    // Linked with the time plot: the same X range.
    EXPECT_DOUBLE_EQ(ax.x_limits().min, fig.axes()[0]->x_limits().min);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, fig.axes()[0]->x_limits().max);

    // Another time origin moves the image with the lines.
    const double x0 = img->x0();
    ASSERT_TRUE(shell.set_time_origin(TimeOrigin::LogStart));
    shell.poll();
    ASSERT_EQ(ax.series().size(), 1u);
    img = dynamic_cast<const spectra::ImageSeries*>(ax.series()[0].get());
    ASSERT_NE(img, nullptr);
    EXPECT_NEAR(img->x0(), x0 - 1.0, 1e-9);
    EXPECT_NEAR(ax.x_limits().min, fig.axes()[0]->x_limits().min, 1e-9);

    // Saved with the session.
    const Px4Session saved = shell.capture_session();
    Px4Session       back;
    std::string      err;
    ASSERT_TRUE(back.from_json_text(saved.to_json_text(), err)) << err;
    ASSERT_EQ(back.groups.size(), 2u);
    EXPECT_EQ(back.groups[1].kind, SubplotKind::Spectrogram);

    // A layout without it takes the image and the colorbar away.
    ASSERT_TRUE(shell.apply_preset("time"));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    EXPECT_FALSE(fig.axes()[0]->colorbar_visible());
    for (const auto& s : fig.axes()[0]->series())
        EXPECT_EQ(dynamic_cast<const spectra::ImageSeries*>(s.get()), nullptr);
}

// A field that moves to a later subplot used to shift the colours of the one it left.
TEST(Px4PresetsTest, ColoursStartAtTheFirstPaletteSlotAfterALayoutChange)
{
    TempDir    dir("colours");
    const auto log  = write_acceleration_log(dir.path("flight.ulg"));
    auto       cfg  = Px4AppConfig{};
    cfg.presets_dir = dir.path("presets");
    fs::create_directories(cfg.presets_dir);
    {
        std::ofstream f(fs::path(cfg.presets_dir) / "a.json");
        f << R"({"version":1,"groups":[
            {"title":"One","fields":[{"topic":"vehicle_acceleration","field":"xyz[0]"}]},
            {"title":"Two","fields":[{"topic":"vehicle_acceleration","field":"xyz[1]"}]}]})";
        std::ofstream g(fs::path(cfg.presets_dir) / "b.json");
        g << R"({"version":1,"groups":[
            {"title":"One","fields":[{"topic":"vehicle_acceleration","field":"xyz[2]"}]},
            {"title":"Two","fields":[{"topic":"vehicle_acceleration","field":"xyz[0]"}]}]})";
    }
    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));
    ASSERT_TRUE(shell.apply_preset("a"));
    shell.poll();
    ASSERT_TRUE(shell.apply_preset("b"));
    shell.poll();

    ASSERT_EQ(fig.axes().size(), 2u);
    for (const auto& ax : fig.axes())
    {
        ASSERT_EQ(ax->series().size(), 1u);
        EXPECT_EQ(ax->series()[0]->auto_color_index(), 0);
    }
}

TEST(Px4PresetsTest, APresetWithNoneOfItsFieldsChangesNothingAndReportsOnce)
{
    TempDir         dir("none");
    const auto      log = write_basic_log(dir.path("flight.ulg"));
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));   // Flight Overview auto-plot

    const auto before      = shell.capture_session().to_json_text();
    const auto axes_before = fig.axes().size();
    ASSERT_GE(axes_before, 1u);

    EXPECT_FALSE(shell.apply_builtin_preset("GPS / EKF Health"));
    EXPECT_EQ(toast_count(shell, "Preset GPS / EKF Health: no signals in this log"), 1u);
    EXPECT_EQ(shell.capture_session().to_json_text(), before);
    EXPECT_EQ(fig.axes().size(), axes_before);

    EXPECT_FALSE(shell.apply_builtin_preset("Nope"));
}

TEST(Px4PresetsTest, ABuiltinPresetNeedsAnOpenLog)
{
    Px4AppShell shell(Px4AppConfig{});
    EXPECT_FALSE(shell.apply_builtin_preset("Power"));
    EXPECT_EQ(toast_count(shell, "Open a ULog first"), 1u);
}

TEST(Px4PresetsTest, AUserPresetFileMayUseAnyOfAndAnEmptyMatchChangesNothing)
{
    TempDir    dir("user");
    const auto log  = write_acceleration_log(dir.path("flight.ulg"));
    auto       cfg  = Px4AppConfig{};
    cfg.presets_dir = dir.path("presets");
    fs::create_directories(cfg.presets_dir);
    {
        std::ofstream f(fs::path(cfg.presets_dir) / "accel.json");
        f << R"({"version":1,"groups":[{"title":"Accel","ylabel":"m/s2","fields":[
            {"any_of":[{"topic":"sensor_combined","field":"accelerometer_m_s2[0]"},
                       {"topic":"vehicle_acceleration","field":"xyz[0]"}],"label":"ax"}]}]})";
        std::ofstream g(fs::path(cfg.presets_dir) / "empty.json");
        g << R"({"version":1,"groups":[{"title":"Gone","fields":[
            {"topic":"nothing_here","field":"x"}]}]})";
    }
    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    ASSERT_TRUE(shell.apply_preset("accel"));
    auto groups = shell.capture_session().groups;
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].fields[0].topic, "vehicle_acceleration");
    EXPECT_EQ(groups[0].fields[0].label, "ax");

    const auto before = shell.capture_session().to_json_text();
    EXPECT_FALSE(shell.apply_preset("empty"));
    EXPECT_EQ(toast_count(shell, "Preset empty: no signals in this log"), 1u);
    EXPECT_EQ(shell.capture_session().to_json_text(), before);
}

// ---------------------------------------------------------------------------
// ulog:// bindings
// ---------------------------------------------------------------------------

TEST(Px4UlogBindingTest, SplitTopicTakesAnOptionalInstance)
{
    std::string topic;
    uint8_t     multi = 9;
    EXPECT_TRUE(Px4UlogBindingProvider::split_topic("sensor_gps", topic, multi));
    EXPECT_EQ(topic, "sensor_gps");
    EXPECT_EQ(multi, 0);
    EXPECT_TRUE(Px4UlogBindingProvider::split_topic("sensor_gps/2", topic, multi));
    EXPECT_EQ(topic, "sensor_gps");
    EXPECT_EQ(multi, 2);
    EXPECT_FALSE(Px4UlogBindingProvider::split_topic("sensor_gps/", topic, multi));
    EXPECT_FALSE(Px4UlogBindingProvider::split_topic("sensor_gps/x", topic, multi));
    EXPECT_FALSE(Px4UlogBindingProvider::split_topic("sensor_gps/256", topic, multi));
    EXPECT_FALSE(Px4UlogBindingProvider::split_topic("/1", topic, multi));
    EXPECT_FALSE(Px4UlogBindingProvider::split_topic("", topic, multi));
}

TEST(Px4UlogBindingTest, AUriReturnsTheSamplesOfTheDirectFieldAccessor)
{
    TempDir         dir("bind");
    const auto      log = write_basic_log(dir.path("flight.ulg"), /*with_second_instance=*/true);
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    spectra::BindingResolver resolver(nullptr, nullptr, &shell.ulog_binding_provider());
    auto&                    ax = fig.subplot(1, 1, 1);

    // Instance 0.
    auto& line = ax.line();
    auto  res  = resolver.resolve("ulog://vehicle_local_position.vz", line, 0, 0);
    ASSERT_EQ(res.status, spectra::BindingStatus::Bound) << res.message;
    std::vector<double> times;
    std::vector<float>  values;
    ASSERT_TRUE(shell.plot_manager()
                    .extract_ulog_field("vehicle_local_position", "vz", -1, 0, times, values));
    ASSERT_EQ(line.point_count(), values.size());
    ASSERT_EQ(values.size(), 4u);
    for (size_t i = 0; i < values.size(); ++i)
    {
        EXPECT_FLOAT_EQ(line.y_data()[i], values[i]);
        EXPECT_NEAR(line.x_offset() + line.x_data()[i], times[i], 1e-5);
    }

    // The instance form picks the second battery_status, not the first.
    auto& bat0 = ax.line();
    auto& bat1 = ax.line();
    ASSERT_EQ(resolver.resolve("ulog://battery_status.voltage_v", bat0, 0, 0).status,
              spectra::BindingStatus::Bound);
    ASSERT_EQ(resolver.resolve("ulog://battery_status/1.voltage_v", bat1, 0, 0).status,
              spectra::BindingStatus::Bound);
    ASSERT_EQ(bat0.point_count(), 4u);
    ASSERT_EQ(bat1.point_count(), 4u);
    EXPECT_NEAR(bat0.y_data()[0], 11.9f, 1e-4);
    EXPECT_NEAR(bat1.y_data()[0], 111.9f, 1e-3);
}

TEST(Px4UlogBindingTest, BadUrisFailCleanlyAndLeaveTheSeriesEmpty)
{
    TempDir         dir("badbind");
    const auto      log = write_basic_log(dir.path("flight.ulg"));
    Px4AppShell     shell(Px4AppConfig{});
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);

    auto&                    ax   = fig.subplot(1, 1, 1);
    auto&                    line = ax.line();
    spectra::BindingResolver resolver(nullptr, nullptr, &shell.ulog_binding_provider());

    // No log open yet.
    auto res = resolver.resolve("ulog://vehicle_local_position.vz", line, 0, 0);
    EXPECT_EQ(res.status, spectra::BindingStatus::Unresolved);
    EXPECT_NE(res.message.find("no ULog"), std::string::npos);

    ASSERT_TRUE(shell.open_ulog_blocking(log));
    const std::vector<std::pair<std::string, std::string>> bad = {
        {"ulog://no_such_topic.x", "no topic"},
        {"ulog://vehicle_local_position.nope", "no field"},
        {"ulog://vehicle_local_position/x.vz", "bad ULog topic"},
        {"ulog://vehicle_local_position/7.vz", "no topic"},   // that instance is not in the log
        {"ulog://nofield", ""},
    };
    for (const auto& [uri, why] : bad)
    {
        res = resolver.resolve(uri, line, 0, 0);
        EXPECT_EQ(res.status, spectra::BindingStatus::Unresolved) << uri;
        EXPECT_NE(res.message.find(why), std::string::npos) << uri << ": " << res.message;
        EXPECT_EQ(line.point_count(), 0u) << uri;
    }

    // Only line series take log data.
    auto& scatter = ax.scatter();
    res           = resolver.resolve("ulog://vehicle_local_position.vz", scatter, 0, 0);
    EXPECT_EQ(res.status, spectra::BindingStatus::Unresolved);

    // A resolver without the provider still reports ulog:// as unresolved.
    spectra::BindingResolver bare(nullptr, nullptr);
    EXPECT_EQ(bare.resolve("ulog://vehicle_local_position.vz", line, 0, 0).status,
              spectra::BindingStatus::Unresolved);
}

// ---------------------------------------------------------------------------
// Review fixes: comparison-log fields, and fields moved between Y axes
// ---------------------------------------------------------------------------

TEST(Px4PresetsTest, APresetOfComparisonLogFieldsResolvesAgainstTheComparisonLog)
{
    TempDir    dir("cmp");
    const auto primary    = write_acceleration_log(dir.path("a.ulg"));   // no battery_status
    const auto comparison = write_basic_log(dir.path("b.ulg"));
    auto       cfg        = Px4AppConfig{};
    cfg.presets_dir       = dir.path("presets");
    fs::create_directories(cfg.presets_dir);
    {
        std::ofstream f(fs::path(cfg.presets_dir) / "cmp.json");
        f << R"({"version":1,"groups":[{"title":"B battery","fields":[
            {"topic":"battery_status","field":"voltage_v","log":1,"label":"B: v"}]}]})";
    }
    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(primary));

    // Without the comparison log the preset has nothing to plot.
    EXPECT_FALSE(shell.apply_preset("cmp"));

    ASSERT_TRUE(shell.open_comparison_ulog_blocking(comparison));
    ASSERT_TRUE(shell.apply_preset("cmp"));
    const auto groups = shell.capture_session().groups;
    ASSERT_EQ(groups.size(), 1u);
    ASSERT_EQ(groups[0].fields.size(), 1u);
    EXPECT_EQ(groups[0].fields[0].log_id, 1);
    EXPECT_EQ(shell.last_layout_result().missing, 0u);
}

TEST(Px4PresetsTest, AReusedSeriesMovesToTheYAxisTheNextPresetAsksFor)
{
    TempDir    dir("moveaxis");
    const auto log  = write_basic_log(dir.path("flight.ulg"));
    auto       cfg  = Px4AppConfig{};
    cfg.presets_dir = dir.path("presets");
    fs::create_directories(cfg.presets_dir);
    {
        std::ofstream f(fs::path(cfg.presets_dir) / "both_left.json");
        f << R"json({"version":1,"groups":[{"title":"Battery voltage and current","fields":[
            {"topic":"battery_status","field":"voltage_v","label":"voltage (V)"},
            {"topic":"battery_status","field":"current_a","label":"current (A)"}]}]})json";
    }
    Px4AppShell     shell(cfg);
    spectra::Figure fig({.width = 800, .height = 800});
    shell.set_canvas_figure(&fig);
    ASSERT_TRUE(shell.open_ulog_blocking(log));

    ASSERT_TRUE(shell.apply_builtin_preset("Power"));
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    ASSERT_NE(fig.axes()[0]->twin(), nullptr);
    ASSERT_EQ(fig.axes()[0]->twin()->series().size(), 1u);

    ASSERT_TRUE(shell.apply_preset("both_left"));
    shell.poll();
    shell.poll();
    ASSERT_EQ(fig.axes().size(), 1u);
    const spectra::Axes* ax = fig.axes()[0].get();
    EXPECT_EQ(ax->series().size(), 2u);
    EXPECT_TRUE(ax->twin() == nullptr || ax->twin()->series().empty());
    std::set<std::string> labels;
    for (const auto& s : ax->series())
        labels.insert(s->label());
    EXPECT_TRUE(labels.count("voltage (V)") && labels.count("current (A)"));
}

// ---------------------------------------------------------------------------
// Instance choice of presets without an explicit instance
// ---------------------------------------------------------------------------

namespace
{

AutoPlotField make_field(const std::string& topic,
                         const std::string& field,
                         uint8_t            multi_id,
                         bool               auto_instance)
{
    AutoPlotField f;
    f.topic         = topic;
    f.field         = field;
    f.multi_id      = multi_id;
    f.auto_instance = auto_instance;
    f.label         = topic + "." + field;
    return f;
}

}   // namespace

TEST(Px4PresetsTest, JsonWithoutAnInstanceIsAutomaticAndWithOneIsExplicit)
{
    Px4Session  s;
    std::string err;
    ASSERT_TRUE(s.from_json_text(
        R"({"version":1,"groups":[{"title":"P","fields":[
            {"topic":"battery_status","field":"voltage_v"},
            {"topic":"battery_status","multi_id":0,"field":"current_a"},
            {"any_of":[{"topic":"a"},{"topic":"b","multi_id":2}],"field":"x"}]}]})",
        err))
        << err;
    const auto& f = s.groups[0].fields;
    ASSERT_EQ(f.size(), 3u);
    EXPECT_TRUE(f[0].auto_instance);
    EXPECT_FALSE(f[1].auto_instance);   // multi_id 0 given: honoured
    EXPECT_TRUE(f[2].auto_instance);
    ASSERT_EQ(f[2].alternatives.size(), 1u);
    EXPECT_FALSE(f[2].alternatives[0].auto_instance);

    // Saved sessions always name the instance.
    Px4Session again;
    ASSERT_TRUE(again.from_json_text(s.to_json_text(), err)) << err;
    EXPECT_FALSE(again.groups[0].fields[0].auto_instance);
}

TEST(Px4PresetsTest, AutomaticFieldReadsTheBestInstanceAndExplicitOneKeepsItsOwn)
{
    std::vector<SubplotGroup> groups(1);
    groups[0].fields.push_back(make_field("battery_status", "voltage_v", 0, true));
    groups[0].fields.push_back(make_field("battery_status", "current_a", 0, false));

    const HasFieldFn has = [](const std::string& topic, uint8_t, const std::string&)
    { return topic == "battery_status"; };
    const BestInstanceFn best = [](const std::string&) { return uint8_t{1}; };

    EXPECT_EQ(resolve_preset_fields(groups, has, true, {}, best), 2u);
    ASSERT_EQ(groups[0].fields.size(), 2u);
    EXPECT_EQ(groups[0].fields[0].multi_id, 1);
    EXPECT_EQ(groups[0].fields[0].label, "battery_status[1].voltage_v");
    EXPECT_FALSE(groups[0].fields[0].auto_instance);
    EXPECT_EQ(groups[0].fields[1].multi_id, 0);   // explicit instance 0 is honoured
    EXPECT_EQ(groups[0].fields[1].label, "battery_status.current_a");
}

TEST(Px4PresetsTest, AutomaticFieldFallsBackToInstanceZeroWhenTheBestLacksTheField)
{
    std::vector<SubplotGroup> groups(1);
    groups[0].fields.push_back(make_field("battery_status", "voltage_v", 0, true));

    const HasFieldFn has = [](const std::string&, uint8_t multi_id, const std::string&)
    { return multi_id == 0; };
    const BestInstanceFn best = [](const std::string&) { return uint8_t{3}; };

    EXPECT_EQ(resolve_preset_fields(groups, has, true, {}, best), 1u);
    EXPECT_EQ(groups[0].fields[0].multi_id, 0);
    EXPECT_EQ(groups[0].fields[0].label, "battery_status.voltage_v");
}

TEST(Px4PresetsTest, AutomaticAlternativeReadsTheBestInstanceToo)
{
    AutoPlotField f = make_field("sensor_gps", "eph", 0, true);
    f.alternatives.push_back({"vehicle_gps_position", "eph", 0, true});
    std::vector<SubplotGroup> groups(1);
    groups[0].fields.push_back(f);

    const HasFieldFn has = [](const std::string& topic, uint8_t, const std::string&)
    { return topic == "vehicle_gps_position"; };
    const BestInstanceFn best = [](const std::string&) { return uint8_t{1}; };

    EXPECT_EQ(resolve_preset_fields(groups, has, true, {}, best), 1u);
    EXPECT_EQ(groups[0].fields[0].topic, "vehicle_gps_position");
    EXPECT_EQ(groups[0].fields[0].multi_id, 1);
    EXPECT_EQ(groups[0].fields[0].label, "vehicle_gps_position[1].eph");
}

TEST(Px4PresetsTest, VibrationHasSpectrumGroupsAndTimeGroupsAreUnchanged)
{
    const Px4Session s = parse_preset(*find_builtin_preset("Vibration"));
    ASSERT_EQ(s.groups.size(), 5u);
    EXPECT_EQ(s.groups[0].title, "Acceleration (m/s\xC2\xB2)");
    EXPECT_EQ(s.groups[0].kind, SubplotKind::Time);
    EXPECT_EQ(s.groups[1].kind, SubplotKind::Time);
    EXPECT_EQ(s.groups[2].kind, SubplotKind::Time);
    EXPECT_EQ(s.groups[3].title, "Gyro spectrum");
    EXPECT_EQ(s.groups[3].kind, SubplotKind::Spectrum);
    ASSERT_EQ(s.groups[3].fields.size(), 3u);
    EXPECT_EQ(s.groups[3].fields[0].key().path(), "gyro_rad[0]");
    EXPECT_EQ(s.groups[4].title, "Accel spectrum");
    EXPECT_EQ(s.groups[4].kind, SubplotKind::Spectrum);
    ASSERT_EQ(s.groups[4].fields.size(), 3u);
}

TEST(Px4PresetsTest, PositionTrackingHasATrajectoryGroupOfTwoPairs)
{
    const Px4Session s = parse_preset(*find_builtin_preset("Position Tracking"));
    ASSERT_EQ(s.groups.size(), 6u);
    const SubplotGroup& t = s.groups.back();
    EXPECT_EQ(t.title, "Trajectory (North / East)");
    EXPECT_EQ(t.kind, SubplotKind::Trajectory);
    EXPECT_EQ(t.xlabel, "East [m]");
    ASSERT_EQ(t.fields.size(), 4u);
    EXPECT_EQ(t.fields[0].key().path(), "y");   // East on X
    EXPECT_EQ(t.fields[1].key().path(), "x");   // North on Y
    EXPECT_EQ(t.fields[1].label, "position");
    EXPECT_EQ(t.fields[3].label, "setpoint");
    EXPECT_EQ(t.fields[2].topic, "vehicle_local_position_setpoint");
}

TEST(Px4PresetsTest, KindAndXlabelRoundTripAndAbsentKindIsTime)
{
    const std::string text = R"({"version":1,"groups":[
        {"title":"spec","kind":"spectrum","ylabel":"","fields":[{"topic":"t","field":"a"}]},
        {"title":"traj","kind":"trajectory","xlabel":"East [m]","ylabel":"North [m]",
         "fields":[{"topic":"t","field":"a"},{"topic":"t","field":"b"}]},
        {"title":"old","ylabel":"m","fields":[{"topic":"t","field":"a"}]},
        {"title":"odd","kind":"waterfall","fields":[{"topic":"t","field":"a"}]}]})";
    Px4Session        s;
    std::string       err;
    ASSERT_TRUE(s.from_json_text(text, err)) << err;
    ASSERT_EQ(s.groups.size(), 4u);
    EXPECT_EQ(s.groups[0].kind, SubplotKind::Spectrum);
    EXPECT_EQ(s.groups[1].kind, SubplotKind::Trajectory);
    EXPECT_EQ(s.groups[1].xlabel, "East [m]");
    EXPECT_EQ(s.groups[2].kind, SubplotKind::Time);
    EXPECT_TRUE(s.groups[2].xlabel.empty());
    EXPECT_EQ(s.groups[3].kind, SubplotKind::Time);

    const std::string out = s.to_json_text();
    EXPECT_NE(out.find("\"kind\": \"spectrum\""), std::string::npos);
    EXPECT_NE(out.find("\"xlabel\": \"East [m]\""), std::string::npos);

    Px4Session again;
    ASSERT_TRUE(again.from_json_text(out, err)) << err;
    ASSERT_EQ(again.groups.size(), 4u);
    EXPECT_EQ(again.groups[0].kind, SubplotKind::Spectrum);
    EXPECT_EQ(again.groups[1].kind, SubplotKind::Trajectory);
    EXPECT_EQ(again.groups[1].xlabel, "East [m]");
    EXPECT_EQ(again.groups[2].kind, SubplotKind::Time);
    // A time group writes no "kind" key at all.
    Px4Session plain;
    ASSERT_TRUE(plain.from_json_text(
        R"({"version":1,"groups":[{"title":"x","fields":[{"topic":"t","field":"a"}]}]})",
        err));
    EXPECT_EQ(plain.to_json_text().find("\"kind\""), std::string::npos);
}

TEST(Px4PresetsTest, ATrajectoryTrackLosesBothFieldsWhenOneIsMissing)
{
    std::vector<SubplotGroup> groups(1);
    groups[0].kind = SubplotKind::Trajectory;
    groups[0].fields.push_back(make_field("pos", "y", 0, false));
    groups[0].fields.push_back(make_field("pos", "x", 0, false));
    groups[0].fields.push_back(make_field("sp", "y", 0, false));
    groups[0].fields.push_back(make_field("sp", "x", 0, false));
    const HasFieldFn has = [](const std::string& topic, uint8_t, const std::string& path)
    { return topic == "pos" || (topic == "sp" && path == "y"); };

    resolve_preset_fields(groups, has, true, {}, {});
    ASSERT_EQ(groups.size(), 1u);
    ASSERT_EQ(groups[0].fields.size(), 2u);   // the setpoint pair is gone as a whole
    EXPECT_EQ(groups[0].fields[0].topic, "pos");
    EXPECT_EQ(groups[0].fields[1].topic, "pos");
}
