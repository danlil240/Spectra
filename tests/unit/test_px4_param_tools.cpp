// Unit tests for the Parameters table model of the PX4 viewer: defaults,
// in-flight changes, the comparison log, the filters and the QGroundControl
// .params text.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/ui/ulog_file_panel.hpp"
#include "io/logs/ulog_log_reader.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace spectra::px4;

namespace
{

ULogParameter fparam(const std::string& key, float v, uint64_t t_us = 0)
{
    ULogParameter p;
    p.key          = key;
    p.is_float     = true;
    p.value_float  = v;
    p.timestamp_us = t_us;
    return p;
}

ULogParameter iparam(const std::string& key, int32_t v, uint64_t t_us = 0)
{
    ULogParameter p;
    p.key          = key;
    p.is_float     = false;
    p.value_int    = v;
    p.timestamp_us = t_us;
    return p;
}

ULogParameterDefault float_default(float system, bool airframe = false)
{
    ULogParameterDefault d;
    d.is_float       = true;
    d.has_system     = !airframe;
    d.system_float   = system;
    d.has_airframe   = airframe;
    d.airframe_float = system;
    return d;
}

ULogParameterDefault int_default(int32_t value, bool airframe = false)
{
    ULogParameterDefault d;
    d.is_float     = false;
    d.has_system   = !airframe;
    d.system_int   = value;
    d.has_airframe = airframe;
    d.airframe_int = value;
    return d;
}

// Parameters A (float, at its default), B (int, differs from an airframe
// default, changed twice), C (float, no default, changed once), D (int, only
// here).
struct Model
{
    std::vector<ULogParameter> initial{fparam("A", 1.0f),
                                       iparam("B", 5),
                                       fparam("C", 0.5f),
                                       iparam("D", 9)};
    std::vector<ULogParameter> changes{iparam("B", 7, 2'000'000),
                                       fparam("C", 0.25f, 3'000'000),
                                       iparam("B", 8, 4'000'000)};
    std::vector<ULogParameter> other{fparam("A", 1.0f), iparam("B", 6), fparam("C", 0.5f)};

    ULogParameterDefault da = float_default(1.0f);
    ULogParameterDefault db = int_default(3, true);

    ParamDefaultLookup lookup() const
    {
        return [this](const std::string& k) -> const ULogParameterDefault*
        {
            if (k == "A")
                return &da;
            if (k == "B")
                return &db;
            return nullptr;
        };
    }
};

}   // namespace

TEST(Px4ParamTools, RowsCarryDefaultsChangesAndComparison)
{
    Model      m;
    const auto rows = build_parameter_rows(m.initial, m.changes, m.lookup(), true, m.other);
    ASSERT_EQ(rows.size(), 4u);

    EXPECT_TRUE(rows[0].has_default);
    EXPECT_FALSE(rows[0].non_default);
    EXPECT_FALSE(rows[0].changed);

    EXPECT_TRUE(rows[1].has_default);
    EXPECT_DOUBLE_EQ(rows[1].default_value, 3.0);
    EXPECT_TRUE(rows[1].non_default);
    EXPECT_TRUE(rows[1].changed);
    EXPECT_EQ(rows[1].change_count, 2u);
    EXPECT_EQ(rows[1].first_change_us, 2'000'000u);
    EXPECT_DOUBLE_EQ(rows[1].final_value, 8.0);
    EXPECT_TRUE(rows[1].has_other);
    EXPECT_DOUBLE_EQ(rows[1].other_value, 6.0);
    EXPECT_TRUE(rows[1].differs_from_other);

    EXPECT_FALSE(rows[2].has_default);
    EXPECT_FALSE(rows[2].non_default);
    EXPECT_TRUE(rows[2].changed);
    EXPECT_DOUBLE_EQ(rows[2].final_value, 0.25);
    EXPECT_FALSE(rows[2].differs_from_other);

    // D is missing from the comparison log: a difference.
    EXPECT_FALSE(rows[3].has_other);
    EXPECT_TRUE(rows[3].differs_from_other);
    EXPECT_FALSE(rows[3].changed);
    EXPECT_DOUBLE_EQ(rows[3].final_value, 9.0);
}

TEST(Px4ParamTools, WithoutAComparisonLogNothingDiffers)
{
    Model      m;
    const auto rows = build_parameter_rows(m.initial, m.changes, m.lookup());
    for (const auto& r : rows)
    {
        EXPECT_FALSE(r.has_other);
        EXPECT_FALSE(r.differs_from_other);
    }
    // And no default lookup at all.
    const auto bare = build_parameter_rows(m.initial, {}, ParamDefaultLookup{});
    for (const auto& r : bare)
        EXPECT_FALSE(r.has_default);
}

TEST(Px4ParamTools, AirframeDefaultWinsOverSystemDefault)
{
    ULogParameterDefault d = float_default(1.0f);
    d.has_airframe         = true;
    d.airframe_float       = 2.0f;
    EXPECT_DOUBLE_EQ(*parameter_default_value(d), 2.0);
    d.has_airframe = false;
    EXPECT_DOUBLE_EQ(*parameter_default_value(d), 1.0);
    d.has_system = false;
    EXPECT_FALSE(parameter_default_value(d).has_value());
}

TEST(Px4ParamTools, FiltersSelectRows)
{
    Model      m;
    const auto rows = build_parameter_rows(m.initial, m.changes, m.lookup(), true, m.other);
    const std::vector<size_t> all{0, 1, 2, 3};

    ParamFilter f;
    EXPECT_EQ(filter_parameter_order(rows, all, f), all);

    f.non_default_only = true;
    EXPECT_EQ(filter_parameter_order(rows, all, f), (std::vector<size_t>{1}));

    f              = {};
    f.changed_only = true;
    EXPECT_EQ(filter_parameter_order(rows, all, f), (std::vector<size_t>{1, 2}));

    f                  = {};
    f.differences_only = true;
    EXPECT_EQ(filter_parameter_order(rows, all, f), (std::vector<size_t>{1, 3}));

    f.changed_only = true;   // filters combine
    EXPECT_EQ(filter_parameter_order(rows, all, f), (std::vector<size_t>{1}));

    f      = {};
    f.text = "c";   // case-insensitive name match
    EXPECT_EQ(filter_parameter_order(rows, all, f), (std::vector<size_t>{2}));

    // The given order is kept.
    const std::vector<size_t> reversed{3, 2, 1, 0};
    f              = {};
    f.changed_only = true;
    EXPECT_EQ(filter_parameter_order(rows, reversed, f), (std::vector<size_t>{2, 1}));
}

TEST(Px4ParamTools, ValueAndChangeText)
{
    EXPECT_EQ(parameter_value_text(0.15, true), "0.15");
    EXPECT_EQ(parameter_value_text(0.00000012, true), "1.2e-07");
    EXPECT_EQ(parameter_value_text(3.0, false), "3");
    EXPECT_EQ(parameter_value_text(-12.0, false), "-12");

    Model      m;
    const auto rows = build_parameter_rows(m.initial, m.changes, m.lookup());
    EXPECT_EQ(parameter_change_text(rows[0], 0.0), "");
    EXPECT_EQ(parameter_change_text(rows[1], 0.0), "2.000 s -> 8 (2 changes)");
    EXPECT_EQ(parameter_change_text(rows[1], 1.0), "1.000 s -> 8 (2 changes)");
    EXPECT_EQ(parameter_change_text(rows[2], 0.0), "3.000 s -> 0.25");

    ParamRow early;
    early.changed      = true;
    early.change_count = 1;
    early.param        = iparam("X", 1);
    early.final_value  = 2.0;
    EXPECT_EQ(parameter_change_text(early, 0.0), "at log start -> 2");
}

TEST(Px4ParamTools, QgcParamsText)
{
    const std::vector<ULogParameter> shown{fparam("MC_ROLL_P", 6.5f),
                                           iparam("SYS_AUTOSTART", 4001),
                                           fparam("BAT_LOW_THR", 0.15f)};
    const std::string                text = format_qgc_params(shown, "flight.ulg");

    EXPECT_EQ(text.substr(0, 34), "# Onboard parameters for Vehicle 1");
    EXPECT_NE(text.find("# Source: flight.ulg\n"), std::string::npos);
    EXPECT_NE(text.find("# Vehicle-Id Component-Id Name Value Type\n"), std::string::npos);
    EXPECT_NE(text.find("\n1\t1\tMC_ROLL_P\t6.5\t9\n"), std::string::npos) << text;
    EXPECT_NE(text.find("\n1\t1\tSYS_AUTOSTART\t4001\t6\n"), std::string::npos) << text;
    EXPECT_NE(text.find("\n1\t1\tBAT_LOW_THR\t0.15\t9\n"), std::string::npos) << text;
    // Order of `shown` is kept.
    EXPECT_LT(text.find("MC_ROLL_P"), text.find("SYS_AUTOSTART"));
    EXPECT_LT(text.find("SYS_AUTOSTART"), text.find("BAT_LOW_THR"));

    // No parameters: header only.
    const std::string empty = format_qgc_params({}, {});
    EXPECT_EQ(empty.find("Source"), std::string::npos);
    EXPECT_EQ(empty.find("\n1\t1\t"), std::string::npos);
}

// ---------------------------------------------------------------------------
// From a real ULog: the reader's default ('Q') and change ('P' in the data
// section) records feed the model, and the panel writes the .params file.
// ---------------------------------------------------------------------------

namespace
{

class ParamLogBuilder
{
   public:
    ParamLogBuilder()
    {
        static constexpr uint8_t magic[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35};
        buf_.insert(buf_.end(), std::begin(magic), std::end(magic));
        buf_.push_back(1);
        append(uint64_t{1000});
    }

    void add_format(const std::string& content) { add('F', content.data(), content.size()); }

    void add_param(const std::string& type_and_name, const void* value4)
    {
        std::string payload(1, static_cast<char>(type_and_name.size()));
        payload += type_and_name;
        payload.append(static_cast<const char*>(value4), 4);
        add('P', payload.data(), payload.size());
    }

    void add_default(uint8_t default_types, const std::string& type_and_name, const void* value4)
    {
        std::string payload(1, static_cast<char>(default_types));
        payload += static_cast<char>(type_and_name.size());
        payload += type_and_name;
        payload.append(static_cast<const char*>(value4), 4);
        add('Q', payload.data(), payload.size());
    }

    void add_subscription(uint16_t msg_id, const std::string& name)
    {
        std::string payload(1, '\0');
        payload.append(reinterpret_cast<const char*>(&msg_id), 2);
        payload += name;
        add('A', payload.data(), payload.size());
    }

    void add_data(uint16_t msg_id, uint64_t timestamp, float value)
    {
        std::string payload;
        payload.append(reinterpret_cast<const char*>(&msg_id), 2);
        payload.append(reinterpret_cast<const char*>(&timestamp), 8);
        payload.append(reinterpret_cast<const char*>(&value), 4);
        add('D', payload.data(), payload.size());
    }

    std::string write(const std::string& name) const
    {
        const std::string path =
            (std::filesystem::temp_directory_path() / ("spectra_px4_params_" + name)).string();
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(buf_.data()),
                static_cast<std::streamsize>(buf_.size()));
        return path;
    }

   private:
    template <class T>
    void append(T v)
    {
        uint8_t b[sizeof(T)];
        std::memcpy(b, &v, sizeof(T));
        buf_.insert(buf_.end(), b, b + sizeof(T));
    }

    void add(uint8_t type, const char* payload, size_t len)
    {
        append(static_cast<uint16_t>(len));
        buf_.push_back(type);
        buf_.insert(buf_.end(),
                    reinterpret_cast<const uint8_t*>(payload),
                    reinterpret_cast<const uint8_t*>(payload) + len);
    }

    std::vector<uint8_t> buf_;
};

std::string write_param_log(const std::string& name)
{
    ParamLogBuilder b;
    const float     roll_p   = 6.5f;
    const float     roll_def = 6.0f;
    const int32_t   mode     = 4001;
    const int32_t   mode_def = 4001;
    b.add_format("topic_a:uint64_t timestamp;float v");
    b.add_param("float MC_ROLL_P", &roll_p);
    b.add_param("int32_t SYS_AUTOSTART", &mode);
    b.add_default(1, "float MC_ROLL_P", &roll_def);
    b.add_default(1, "int32_t SYS_AUTOSTART", &mode_def);
    b.add_subscription(1, "topic_a");
    b.add_data(1, 5'000'000, 1.0f);
    const float changed = 7.0f;
    b.add_param("float MC_ROLL_P", &changed);   // a change during the flight
    b.add_data(1, 6'000'000, 2.0f);
    return b.write(name);
}

}   // namespace

TEST(Px4ParamTools, ReaderRecordsDefaultsAndChanges)
{
    const std::string path = write_param_log("reader.ulg");
    ULogReader        reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();

    ASSERT_EQ(reader.parameters().size(), 2u);
    ASSERT_EQ(reader.changed_parameters().size(), 1u);
    const auto rows =
        build_parameter_rows(reader.parameters(),
                             reader.changed_parameters(),
                             [&](const std::string& k) { return reader.parameter_default(k); });
    ASSERT_EQ(rows.size(), 2u);

    EXPECT_EQ(rows[0].param.key, "MC_ROLL_P");
    EXPECT_TRUE(rows[0].has_default);
    EXPECT_DOUBLE_EQ(rows[0].default_value, 6.0);
    EXPECT_TRUE(rows[0].non_default);
    EXPECT_TRUE(rows[0].changed);
    EXPECT_EQ(rows[0].first_change_us, 5'000'000u);   // last data time before the change
    EXPECT_DOUBLE_EQ(rows[0].final_value, 7.0);

    EXPECT_EQ(rows[1].param.key, "SYS_AUTOSTART");
    EXPECT_TRUE(rows[1].has_default);
    EXPECT_FALSE(rows[1].non_default);
    EXPECT_FALSE(rows[1].changed);
    std::filesystem::remove(path);
}

TEST(Px4ParamTools, PanelWritesTheShownParametersAsParamsFile)
{
    const std::string            path = write_param_log("panel.ulg");
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    const Px4LogFields log(reader);
    ULogFilePanel      panel(reader.ulog(), log);

    const std::string out =
        (std::filesystem::temp_directory_path() / "spectra_px4_params_out.params").string();
    std::filesystem::remove(out);

    auto read_file = [&]
    {
        std::ifstream f(out, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };

    std::string error;
    ASSERT_TRUE(panel.export_shown_parameters(out, error)) << error;
    std::string text = read_file();
    EXPECT_NE(text.find("1\t1\tMC_ROLL_P\t6.5\t9\n"), std::string::npos) << text;
    EXPECT_NE(text.find("1\t1\tSYS_AUTOSTART\t4001\t6\n"), std::string::npos) << text;

    // "Non-default only" leaves just the parameter that differs from its default.
    ParamFilter f;
    f.non_default_only = true;
    panel.set_parameter_filter(f);
    ASSERT_TRUE(panel.export_shown_parameters(out, error)) << error;
    text = read_file();
    EXPECT_NE(text.find("MC_ROLL_P"), std::string::npos);
    EXPECT_EQ(text.find("SYS_AUTOSTART"), std::string::npos) << text;

    // An unwritable path is an error, not a crash.
    EXPECT_FALSE(panel.export_shown_parameters("/no/such/dir/x.params", error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(panel.export_shown_parameters("", error));

    std::filesystem::remove(out);
    std::filesystem::remove(path);
}
