// Unit tests for the spectra-px4 built-in presets and the ulog:// binding
// resolver (WO-31): the preset JSON, "any_of" alternatives, applying a preset
// to a log, and binding series to log fields by URI.
//
// Every file lives in a per-test temp directory; no OS file dialog is opened.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"
#include "adapters/px4/ui/px4_ulog_binding.hpp"
#include "io/logs/ulog_log_reader.hpp"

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

using namespace spectra::px4;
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

Px4Session parse_preset(const BuiltinPreset& preset)
{
    Px4Session  s;
    std::string err;
    EXPECT_TRUE(s.from_json_text(preset.json, err)) << preset.name << ": " << err;
    return s;
}

Px4PresetPlot draw(spectra::Figure& fig, const char* name, const Px4LogFields& log)
{
    return plot_px4_preset(fig, parse_preset(*find_builtin_preset(name)).groups, log);
}

// failsafe_flags with the columns `names`: every one of `changing` rises to 1 at its own
// time, the others stay 0.
std::string write_flags_log(const std::string&              path,
                            const std::vector<std::string>& names,
                            const std::set<std::string>&    changing)
{
    LogBuilder  b;
    std::string format = "failsafe_flags:uint64_t timestamp";
    for (const std::string& n : names)
        format += ";float " + n;
    b.format(format);
    b.format("vehicle_status:uint64_t timestamp;float failsafe;float arming_state");
    b.subscribe(0, 1, "failsafe_flags");
    b.subscribe(0, 2, "vehicle_status");
    for (uint64_t t = 1; t <= 20; ++t)
    {
        std::vector<float> row;
        for (size_t i = 0; i < names.size(); ++i)
            row.push_back(changing.contains(names[i]) && t > i + 1 ? 1.0f : 0.0f);
        b.data(1, t * 1000000, row.data(), row.size());
        const float status[2] = {0.0f, 2.0f};
        b.data(2, t * 1000000, status, 2);
    }
    return b.write_to(path);
}

std::vector<std::string> series_labels(const spectra::Axes& ax)
{
    std::vector<std::string> out;
    for (const auto& s : ax.series())
        out.push_back(s->label());
    return out;
}

}   // namespace

// ---------------------------------------------------------------------------
// The preset data
// ---------------------------------------------------------------------------

TEST(Px4PresetsTest, EveryBuiltinPresetParsesAndHasSignals)
{
    const auto presets = builtin_presets();
    ASSERT_GE(presets.size(), 8u);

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
                               "GPS / EKF Health",
                               "Failsafe / Arming"})
        EXPECT_NE(find_builtin_preset(wanted), nullptr) << wanted;
    EXPECT_EQ(find_builtin_preset("No Such Preset"), nullptr);
    EXPECT_STREQ(default_preset_name(), "Flight Overview");
}

// Drawn first is drawn below and gets the first colour: the signal is the solid line that
// comes first in the legend, its setpoint is on top of it, in every preset.
TEST(Px4PresetsTest, ASignalComesBeforeItsSetpoint)
{
    for (const auto& p : builtin_presets())
        for (const auto& g : parse_preset(p).groups)
            for (size_t i = 0; i < g.fields.size(); ++i)
                for (size_t k = i + 1; k < g.fields.size(); ++k)
                    EXPECT_NE(g.fields[i].label, g.fields[k].label + " sp")
                        << p.name << ": " << g.title;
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
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(b.write_to(dir.path("flight.ulg"))));
    spectra::Figure fig({.width = 800, .height = 800});
    draw(fig, "Flight Overview", Px4LogFields(reader));

    ASSERT_FALSE(fig.axes().empty());
    EXPECT_EQ(fig.axes()[0]->title(), "Attitude (deg)");
    std::set<std::string> labels;
    for (const auto& line : fig.axes()[0]->series())
        labels.insert(line->label());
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

// Any function can sit on any output, so an output is not "motor N"; and a vehicle
// has the motors that have a command, not always four.
TEST(Px4PresetsTest, FlightOverviewNamesMotorsAndOutputsForWhatTheyAre)
{
    TempDir    dir("motors");
    LogBuilder b;
    b.format("actuator_motors:uint64_t timestamp;float[12] control");
    b.format("actuator_outputs:uint64_t timestamp;float[16] output");
    b.subscribe(0, 1, "actuator_motors");
    b.subscribe(0, 2, "actuator_outputs");
    LogBuilder old;
    old.format("actuator_outputs:uint64_t timestamp;float[16] output");
    old.subscribe(0, 2, "actuator_outputs");
    float motors[12];
    float outputs[16];
    for (int i = 0; i < 12; ++i)
        motors[i] = i < 6 ? 0.1f * static_cast<float>(i) : std::nanf("");   // a hexacopter
    for (int i = 0; i < 16; ++i)
        outputs[i] = 1000.0f + static_cast<float>(i);
    for (uint64_t t = 1; t <= 3; ++t)
    {
        b.data(1, t * 1000000, motors, 12);
        b.data(2, t * 1000000, outputs, 16);
        old.data(2, t * 1000000, outputs, 16);
    }
    const auto labels = [&](const LogBuilder& log, const char* file)
    {
        spectra::logs::ULogLogReader reader;
        EXPECT_TRUE(reader.open(log.write_to(dir.path(file)))) << reader.last_error();
        spectra::Figure fig({.width = 800, .height = 800});
        draw(fig, "Flight Overview", Px4LogFields(reader));
        std::vector<std::string> out;
        for (const auto& ax : fig.axes())
            for (const auto& s : ax->series())
                out.push_back(s->label());
        return out;
    };
    EXPECT_EQ(labels(b, "new.ulg"),
              (std::vector<
                  std::string>{"motor 1", "motor 2", "motor 3", "motor 4", "motor 5", "motor 6"}));
    EXPECT_EQ(labels(old, "old.ulg"),
              (std::vector<std::string>{"output 1", "output 2", "output 3", "output 4"}));

    // The label of the alternative survives a save.
    const Px4Session s = parse_preset(*find_builtin_preset("Flight Overview"));
    Px4Session       again;
    std::string      err;
    ASSERT_TRUE(again.from_json_text(s.to_json_text(), err)) << err;
    bool found = false;
    for (const auto& g : again.groups)
        for (const auto& f : g.fields)
            for (const auto& a : f.alternatives)
                found = found || a.label == "output 1";
    EXPECT_TRUE(found);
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

// Older logs: roll_body in rad, NED z, and one battery topic with volts and amperes.
TEST(Px4PresetsTest, FlightOverviewConvertsUnitsAndSplitsVoltageFromCurrent)
{
    TempDir    dir("units");
    LogBuilder b;
    b.format("vehicle_attitude_setpoint:uint64_t timestamp;float roll_body;float pitch_body;"
             "float yaw_body");
    b.format("vehicle_local_position:uint64_t timestamp;float z");
    b.format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    b.subscribe(0, 1, "vehicle_attitude_setpoint");
    b.subscribe(0, 2, "vehicle_local_position");
    b.subscribe(0, 3, "battery_status");
    for (uint64_t t = 1; t <= 3; ++t)
    {
        const float att[3] = {0.5f, 0.0f, 0.0f};
        const float z      = -9.0f - static_cast<float>(t);
        const float bat[2] = {12.0f, 5.0f};
        b.data(1, t * 1000000, att, 3);
        b.data(2, t * 1000000, &z, 1);
        b.data(3, t * 1000000, bat, 2);
    }
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(b.write_to(dir.path("flight.ulg"))));
    spectra::Figure fig({.width = 800, .height = 1200});
    draw(fig, "Flight Overview", Px4LogFields(reader));

    const auto find = [&fig](const std::string& label)
    {
        std::pair<const spectra::Axes*, const spectra::LineSeries*> found{nullptr, nullptr};
        for (const auto& ax : fig.axes())
            for (const auto& s : ax->series())
                if (s->label() == label)
                    found = {ax.get(), dynamic_cast<const spectra::LineSeries*>(s.get())};
        return found;
    };
    const auto y = [](const spectra::LineSeries& s, size_t i)
    { return s.y_offset() + static_cast<double>(s.y_data()[i]); };
    const auto [att_axes, roll] = find("roll sp");
    ASSERT_NE(roll, nullptr);
    EXPECT_NEAR(y(*roll, 0), 28.65, 0.01);
    const auto [alt_axes, alt] = find("altitude (\xE2\x88\x92z)");
    ASSERT_NE(alt, nullptr);
    EXPECT_NEAR(y(*alt, 0), 10.0, 1e-4);
    EXPECT_NEAR(y(*alt, 2), 12.0, 1e-4);
    const auto [volt_axes, volts] = find("voltage (V)");
    const auto [amp_axes, amps]   = find("current (A)");
    ASSERT_NE(volts, nullptr);
    ASSERT_NE(amps, nullptr);
    EXPECT_NE(volt_axes, amp_axes);
}

TEST(Px4PresetsTest, PowerPresetPutsCurrentOnATwinAxisAndDropsWhatTheLogLacks)
{
    TempDir                      dir("power");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_basic_log(dir.path("flight.ulg"))));
    spectra::Figure fig({.width = 800, .height = 800});
    // Only the voltage / current group resolves (no discharged_mah in this log).
    EXPECT_EQ(draw(fig, "Power", Px4LogFields(reader)).groups, 1u);

    ASSERT_EQ(fig.axes().size(), 1u);
    const spectra::Axes* ax = fig.axes()[0].get();
    EXPECT_EQ(ax->title(), "Battery voltage and current");
    ASSERT_EQ(ax->series().size(), 1u);   // voltage on the left
    ASSERT_NE(ax->twin(), nullptr);       // current on the right
    EXPECT_EQ(ax->twin()->series().size(), 1u);
    EXPECT_EQ(ax->twin()->get_ylabel(), "A");
}

TEST(Px4PresetsTest, AVibrationPresetFallsBackToTheTopicTheLogHas)
{
    TempDir                      dir("vibration");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_acceleration_log(dir.path("flight.ulg"), 512)));
    spectra::Figure fig({.width = 800, .height = 800});
    // The gyro and IMU groups (and the gyro spectrum) have no source here; the acceleration
    // group and its spectrum do.
    draw(fig, "Vibration", Px4LogFields(reader));
    ASSERT_EQ(fig.axes().size(), 2u);
    EXPECT_EQ(fig.axes()[0]->title(), "Acceleration (m/s\xC2\xB2)");
    ASSERT_EQ(fig.axes()[0]->series().size(), 3u);
    EXPECT_EQ(fig.axes()[0]->series()[1]->label(), "ay");
    EXPECT_EQ(fig.axes()[1]->title(), "Accel spectrum");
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
    TempDir                      dir("bind");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(
        reader.open(write_basic_log(dir.path("flight.ulg"), /*with_second_instance=*/true)));
    const Px4LogFields       log(reader);
    spectra::Figure          fig({.width = 800, .height = 800});
    Px4UlogBindingProvider   provider([&log] { return log; });
    spectra::BindingResolver resolver(nullptr, nullptr, &provider);
    auto&                    ax = fig.subplot(1, 1, 1);

    // Instance 0.
    auto& line = ax.line();
    auto  res  = resolver.resolve("ulog://vehicle_local_position.vz", line, 0, 0);
    ASSERT_EQ(res.status, spectra::BindingStatus::Bound) << res.message;
    std::vector<double> times;
    std::vector<double> values;
    ASSERT_TRUE(log.read("vehicle_local_position", "vz", -1, 0, times, values));
    ASSERT_EQ(line.point_count(), values.size());
    ASSERT_EQ(values.size(), 4u);
    for (size_t i = 0; i < values.size(); ++i)
    {
        EXPECT_DOUBLE_EQ(line.y_offset() + line.y_at(i), values[i]);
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
    EXPECT_NEAR(bat0.y_offset() + bat0.y_at(0), 11.9f, 1e-4);
    EXPECT_NEAR(bat1.y_offset() + bat1.y_at(0), 111.9f, 1e-3);
}

TEST(Px4UlogBindingTest, BadUrisFailCleanlyAndLeaveTheSeriesEmpty)
{
    TempDir                      dir("badbind");
    spectra::logs::ULogLogReader reader;
    Px4LogFields                 log;   // none open yet
    spectra::Figure              fig({.width = 800, .height = 800});
    Px4UlogBindingProvider       provider([&log] { return log; });

    auto&                    ax   = fig.subplot(1, 1, 1);
    auto&                    line = ax.line();
    spectra::BindingResolver resolver(nullptr, nullptr, &provider);

    // No log open yet.
    auto res = resolver.resolve("ulog://vehicle_local_position.vz", line, 0, 0);
    EXPECT_EQ(res.status, spectra::BindingStatus::Unresolved);
    EXPECT_NE(res.message.find("no ULog"), std::string::npos);

    ASSERT_TRUE(reader.open(write_basic_log(dir.path("flight.ulg"))));
    log                                                        = Px4LogFields(reader);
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
    TempDir                      dir("cmp");
    spectra::logs::ULogLogReader primary, comparison;
    ASSERT_TRUE(primary.open(write_acceleration_log(dir.path("a.ulg"))));   // no battery_status
    ASSERT_TRUE(comparison.open(write_basic_log(dir.path("b.ulg"))));
    const Px4LogFields a(primary), b(comparison);

    Px4Session  s;
    std::string err;
    ASSERT_TRUE(s.from_json_text(R"({"version":1,"groups":[{"title":"B battery","fields":[
            {"topic":"battery_status","field":"voltage_v","log":1,"label":"B: v"}]}]})",
                                 err))
        << err;
    // Without the comparison log the preset has nothing to plot.
    spectra::Figure alone({.width = 800, .height = 800});
    EXPECT_EQ(plot_px4_layout(alone, s.groups, {&a, nullptr, {}}).groups, 0u);

    spectra::Figure     fig({.width = 800, .height = 800});
    const Px4PresetPlot drawn = plot_px4_layout(fig, s.groups, {&a, &b, {}});
    EXPECT_TRUE(drawn.missing.empty());
    EXPECT_EQ(px4_name_list({}), "");
    EXPECT_EQ(px4_name_list({"a.x", "b"}), " (a.x, b)");
    EXPECT_EQ(px4_name_list({"a", "b", "c", "d", "e"}), " (a, b, c and 2 more)");
    ASSERT_EQ(drawn.fields.size(), 1u);
    EXPECT_EQ(drawn.fields[0].log_id, 1);
    EXPECT_EQ(drawn.fields[0].series->label(), "B: v");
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

// 40 Hebrew letters are 80 bytes; the name ends after a whole one.
TEST(Px4PresetsTest, ALongNameIsCutBetweenCharacters)
{
    std::string name = "x";
    for (int i = 0; i < 40; ++i)
        name += "\xd7\x90";
    const std::string cut = sanitize_preset_name(name);
    EXPECT_EQ(cut.size(), 63u);
    EXPECT_EQ(cut, name.substr(0, 63));
}

// ---------------------------------------------------------------------------
// Fields that change in the log
// ---------------------------------------------------------------------------

TEST(Px4PresetsTest, FailsafePresetPlotsTheFlagsThatChange)
{
    TempDir                        dir("failsafe");
    const std::vector<std::string> names{"mode_req_mission",
                                         "battery_warning",
                                         "gcs_connection_lost",
                                         "wind_limit_exceeded",
                                         "home_position_invalid",
                                         "fd_motor_failure",
                                         "geofence_breached",
                                         "mission_failure"};
    spectra::logs::ULogLogReader   reader;
    ASSERT_TRUE(reader.open(write_flags_log(dir.path("flight.ulg"),
                                            names,
                                            {"mode_req_mission",
                                             "battery_warning",
                                             "gcs_connection_lost",
                                             "home_position_invalid",
                                             "fd_motor_failure",
                                             "geofence_breached",
                                             "mission_failure"})));
    spectra::Figure     fig({.width = 800, .height = 800});
    const Px4PresetPlot out = draw(fig, "Failsafe / Arming", Px4LogFields(reader));
    EXPECT_TRUE(out.warnings.empty());

    ASSERT_EQ(fig.axes().size(), 4u);
    // Alone: an armed vehicle, at 2 of a right axis, would cover a failsafe, at 1.
    EXPECT_EQ(series_labels(*fig.axes()[0]), (std::vector<std::string>{"failsafe"}));
    EXPECT_EQ(fig.axes()[0]->twin(), nullptr);
    ASSERT_NE(fig.axes()[1]->twin(), nullptr);
    EXPECT_EQ(series_labels(*fig.axes()[1]->twin()), (std::vector<std::string>{"arming state"}));
    // Four to a plot, in the order of the log; neither the constant one nor a mask of modes.
    const spectra::Axes& flags = *fig.axes()[2];
    EXPECT_EQ(flags.title(), "Failsafe flags (1 = problem)");
    EXPECT_EQ(series_labels(flags),
              (std::vector<std::string>{"GCS connection lost",
                                        "home position invalid",
                                        "motor failure",
                                        "geofence breached"}));
    EXPECT_EQ(fig.axes()[3]->title(), "Failsafe flags (1 = problem) (2)");
    EXPECT_EQ(series_labels(*fig.axes()[3]), (std::vector<std::string>{"mission failure"}));
    // The battery warning has more values than two: an axis of its own.
    ASSERT_NE(flags.twin(), nullptr);
    EXPECT_EQ(series_labels(*flags.twin()), (std::vector<std::string>{"battery warning"}));
    EXPECT_EQ(fig.axes()[3]->twin(), nullptr);

    // A flag holds until the next sample; a slope between two would be a value never logged.
    for (const spectra::Axes* ax :
         std::vector<const spectra::Axes*>{&flags, flags.twin(), fig.axes()[0].get()})
        for (const auto& s : ax->series())
        {
            const auto* line = dynamic_cast<const spectra::LineSeries*>(s.get());
            ASSERT_NE(line, nullptr);
            EXPECT_EQ(line->draw_style(), spectra::DrawStyle::StepsPost) << s->label();
        }
}

TEST(Px4PresetsTest, FailsafePresetSaysWhenNoFlagChanges)
{
    TempDir                      dir("failsafe_quiet");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(write_flags_log(dir.path("quiet.ulg"), {"gcs_connection_lost"}, {})));
    spectra::Figure     fig({.width = 800, .height = 800});
    const Px4PresetPlot out = draw(fig, "Failsafe / Arming", Px4LogFields(reader));
    EXPECT_EQ(fig.axes().size(), 2u);   // failsafe and arming
    EXPECT_EQ(out.warnings,
              std::vector<std::string>{"No field of failsafe_flags changes in this log"});

    spectra::logs::ULogLogReader other;   // a log without the topic
    LogBuilder                   b;
    b.format("vehicle_status:uint64_t timestamp;float failsafe");
    b.subscribe(0, 2, "vehicle_status");
    const float failsafe = 0.0f;
    b.data(2, 1000000, &failsafe, 1);
    ASSERT_TRUE(other.open(b.write_to(dir.path("older.ulg"))));
    spectra::Figure     fig2({.width = 800, .height = 800});
    const Px4PresetPlot out2 = draw(fig2, "Failsafe / Arming", Px4LogFields(other));
    EXPECT_EQ(fig2.axes().size(), 1u);
    EXPECT_EQ(out2.warnings, std::vector<std::string>{"This log has no topic failsafe_flags"});
    for (const std::string& m : out2.missing)
        EXPECT_EQ(m.find('*'), std::string::npos) << m;
}

// With a second log, what changes in either is of interest.
TEST(Px4PresetsTest, ChangingFieldsLookAtBothLogs)
{
    TempDir                        dir("failsafe_two");
    const std::vector<std::string> names{"gcs_connection_lost", "wind_limit_exceeded", "other"};
    spectra::logs::ULogLogReader   a, b;
    ASSERT_TRUE(a.open(write_flags_log(dir.path("a.ulg"), names, {"gcs_connection_lost"})));
    ASSERT_TRUE(b.open(write_flags_log(dir.path("b.ulg"), names, {"wind_limit_exceeded"})));
    const Px4LogFields fa(a), fb(b);

    std::vector<SubplotGroup> groups =
        parse_preset(*find_builtin_preset("Failsafe / Arming")).groups;
    groups.erase(groups.begin(), groups.end() - 1);   // the flags are left
    std::vector<SubplotGroup> one = groups;
    expand_changing_fields(one, fa);
    ASSERT_EQ(one.size(), 1u);
    ASSERT_EQ(one[0].fields.size(), 1u);
    EXPECT_EQ(one[0].fields[0].field, "gcs_connection_lost");
    EXPECT_FALSE(one[0].fields[0].auto_instance);

    expand_changing_fields(groups, fa, &fb);
    ASSERT_EQ(groups.size(), 1u);
    ASSERT_EQ(groups[0].fields.size(), 2u);
    EXPECT_EQ(groups[0].fields[1].label, "wind limit exceeded");
}

TEST(Px4PresetsTest, GpsPresetShowsNoiseJammingResetsAndFailedChecks)
{
    TempDir dir("gps");
    // Both topics are logged by current PX4: the one the EKF uses comes first.
    const auto write = [&](bool both, const char* file)
    {
        LogBuilder b;
        for (const char* topic : {"sensor_gps", "vehicle_gps_position"})
            b.format(std::string(topic)
                     + ":uint64_t timestamp;float noise_per_ms;float jamming_indicator;"
                       "float jamming_state;float spoofing_state");
        b.format("vehicle_local_position:uint64_t timestamp;float xy_reset_counter;"
                 "float z_reset_counter;float heading_reset_counter");
        b.format("estimator_gps_status:uint64_t timestamp;float checks_passed;"
                 "float check_fail_max_pdop;float check_fail_max_drift");
        b.format("estimator_status:uint64_t timestamp;float gps_check_fail_flags");
        b.subscribe(0, 1, "sensor_gps");
        if (both)
            b.subscribe(0, 2, "vehicle_gps_position");
        b.subscribe(0, 3, "vehicle_local_position");
        b.subscribe(0, 4, "estimator_gps_status");
        b.subscribe(0, 5, "estimator_status");
        for (uint64_t t = 1; t <= 4; ++t)
        {
            const float late       = t > 2 ? 1.0f : 0.0f;
            const float sensor[4]  = {10.0f, 20.0f, 1.0f, 1.0f};
            const float vehicle[4] = {110.0f, 120.0f, 1.0f + late, 1.0f};
            const float resets[3]  = {late, 2.0f, 3.0f};
            const float checks[3]  = {1.0f - late, late, 0.0f};
            const float bits       = 32.0f * late;
            b.data(1, t * 1000000, sensor, 4);
            if (both)
                b.data(2, t * 1000000, vehicle, 4);
            b.data(3, t * 1000000, resets, 3);
            b.data(4, t * 1000000, checks, 3);
            b.data(5, t * 1000000, &bits, 1);
        }
        return b.write_to(dir.path(file));
    };
    for (const bool both : {true, false})
    {
        spectra::logs::ULogLogReader reader;
        ASSERT_TRUE(reader.open(write(both, both ? "both.ulg" : "sensor.ulg")));
        spectra::Figure fig({.width = 800, .height = 800});
        draw(fig, "GPS / EKF Health", Px4LogFields(reader));
        ASSERT_EQ(fig.axes().size(), 3u);

        const spectra::Axes& noise = *fig.axes()[0];
        EXPECT_EQ(noise.title(), "GPS noise and jamming");
        ASSERT_EQ(series_labels(noise),
                  (std::vector<std::string>{"noise per ms", "jamming indicator"}));
        const auto* line = dynamic_cast<const spectra::LineSeries*>(noise.series()[0].get());
        ASSERT_NE(line, nullptr);
        EXPECT_EQ(line->y_offset() + line->y_data()[0], both ? 110.0 : 10.0);
        ASSERT_NE(noise.twin(), nullptr);
        EXPECT_EQ(series_labels(*noise.twin()),
                  (std::vector<std::string>{"jamming state", "spoofing state"}));

        EXPECT_EQ(fig.axes()[1]->title(), "EKF resets");
        EXPECT_EQ(series_labels(*fig.axes()[1]),
                  (std::vector<std::string>{"horizontal position", "height", "heading"}));
        // Of the checks, the one that failed; the bits of all have their own axis.
        const spectra::Axes& checks = *fig.axes()[2];
        EXPECT_EQ(series_labels(checks),
                  (std::vector<std::string>{"all passed", "fails: max PDOP"}));
        ASSERT_NE(checks.twin(), nullptr);
        EXPECT_EQ(series_labels(*checks.twin()),
                  (std::vector<std::string>{"failed checks (bits)"}));
    }
}
