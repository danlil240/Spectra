// Unit tests for ULogReader — PX4 ULog binary file parser.
//
// These tests exercise the ULog reader with synthetic binary data,
// verifying header parsing, format definitions, data extraction, and
// field offset resolution.  No actual .ulg files are required.

#include <gtest/gtest.h>

#include "io/logs/ulog_reader.hpp"
#include "ulog_builder.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace spectra::logs;

// ---------------------------------------------------------------------------
// Helper: generate a temp file path.
// ---------------------------------------------------------------------------

static std::string temp_ulog_path(const std::string& test_name)
{
    return "/tmp/spectra_ulog_test_" + test_name + ".ulg";
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

TEST(ULogReaderTest, DefaultState)
{
    ULogReader reader;
    EXPECT_FALSE(reader.is_open());
    EXPECT_EQ(reader.topic_count(), 0u);
    EXPECT_TRUE(reader.last_error().empty());
}

TEST(ULogReaderTest, OpenNonExistentFile)
{
    ULogReader reader;
    EXPECT_FALSE(reader.open("/tmp/nonexistent_ulog_file_xyz.ulg"));
    EXPECT_FALSE(reader.last_error().empty());
}

TEST(ULogReaderTest, OpenEmptyFile)
{
    std::string path = temp_ulog_path("empty");
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs.close();
    }
    ULogReader reader;
    EXPECT_FALSE(reader.open(path));
    std::remove(path.c_str());
}

TEST(ULogReaderTest, OpenInvalidMagic)
{
    std::string path = temp_ulog_path("bad_magic");
    {
        std::ofstream        ofs(path, std::ios::binary);
        std::vector<uint8_t> data(16, 0);
        ofs.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
    ULogReader reader;
    EXPECT_FALSE(reader.open(path));
    EXPECT_NE(reader.last_error().find("not a ULog file"), std::string::npos);
    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParseHeaderOnly)
{
    ULogBuilder builder;
    std::string path = builder.write_to_file(temp_ulog_path("header_only"));

    ULogReader reader;
    EXPECT_TRUE(reader.open(path));
    EXPECT_TRUE(reader.is_open());
    EXPECT_EQ(reader.metadata().version, 1);
    EXPECT_EQ(reader.metadata().timestamp_us, 1000u);

    reader.close();
    EXPECT_FALSE(reader.is_open());
    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParseFormatDefinition)
{
    ULogBuilder builder;
    builder.add_format("test_msg:uint64_t timestamp;float roll;float pitch;float yaw");
    std::string path = builder.write_to_file(temp_ulog_path("format"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto* fmt = reader.format("test_msg");
    ASSERT_NE(fmt, nullptr);
    EXPECT_EQ(fmt->name, "test_msg");
    EXPECT_EQ(fmt->fields.size(), 4u);

    EXPECT_EQ(fmt->fields[0].name, "timestamp");
    EXPECT_EQ(fmt->fields[0].base_type, ULogFieldType::UInt64);

    EXPECT_EQ(fmt->fields[1].name, "roll");
    EXPECT_EQ(fmt->fields[1].base_type, ULogFieldType::Float);
    EXPECT_EQ(fmt->fields[1].offset, 8u);   // after uint64_t

    EXPECT_EQ(fmt->fields[2].name, "pitch");
    EXPECT_EQ(fmt->fields[2].offset, 12u);

    EXPECT_EQ(fmt->fields[3].name, "yaw");
    EXPECT_EQ(fmt->fields[3].offset, 16u);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParseArrayField)
{
    ULogBuilder builder;
    builder.add_format("quat_msg:uint64_t timestamp;float[4] q");
    std::string path = builder.write_to_file(temp_ulog_path("array_field"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto* fmt = reader.format("quat_msg");
    ASSERT_NE(fmt, nullptr);
    ASSERT_EQ(fmt->fields.size(), 2u);

    EXPECT_EQ(fmt->fields[1].name, "q");
    EXPECT_EQ(fmt->fields[1].array_size, 4);
    EXPECT_EQ(fmt->fields[1].base_type, ULogFieldType::Float);
    EXPECT_EQ(fmt->fields[1].offset, 8u);   // after timestamp

    EXPECT_EQ(fmt->byte_size, 8u + 16u);   // uint64_t + float[4]

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParseInfoMessage)
{
    ULogBuilder builder;
    builder.add_info_string("sys_name", "PX4_Autopilot");
    std::string path = builder.write_to_file(temp_ulog_path("info"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto info = reader.info("sys_name");
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->as_string(), "PX4_Autopilot");

    EXPECT_EQ(reader.info_string("sys_name"), "PX4_Autopilot");
    EXPECT_EQ(reader.info_string("nonexistent"), "");

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParseParameters)
{
    ULogBuilder builder;
    builder.add_param_float("MC_ROLL_P", 6.5f);
    builder.add_param_float("MC_PITCH_P", 6.5f);
    std::string path = builder.write_to_file(temp_ulog_path("params"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto& params = reader.parameters();
    ASSERT_GE(params.size(), 2u);

    EXPECT_EQ(params[0].key, "MC_ROLL_P");
    EXPECT_TRUE(params[0].is_float);
    EXPECT_FLOAT_EQ(params[0].value_float, 6.5f);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParseDataMessages)
{
    ULogBuilder builder;
    builder.add_format("simple:uint64_t timestamp;float value");
    builder.add_subscription(0, 1, "simple");

    // Add three data points.
    float val1 = 1.5f, val2 = 2.5f, val3 = 3.5f;
    builder.add_data(1, 100000, reinterpret_cast<const uint8_t*>(&val1), sizeof(float));
    builder.add_data(1, 200000, reinterpret_cast<const uint8_t*>(&val2), sizeof(float));
    builder.add_data(1, 300000, reinterpret_cast<const uint8_t*>(&val3), sizeof(float));

    std::string path = builder.write_to_file(temp_ulog_path("data"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    EXPECT_TRUE(reader.has_topic("simple"));
    EXPECT_EQ(reader.topic_count(), 1u);

    auto* ts = reader.data_for("simple");
    ASSERT_NE(ts, nullptr);
    ASSERT_EQ(ts->rows.size(), 3u);

    EXPECT_EQ(ts->rows[0].timestamp_us, 100000u);
    EXPECT_EQ(ts->rows[1].timestamp_us, 200000u);
    EXPECT_EQ(ts->rows[2].timestamp_us, 300000u);

    // Extract field values.
    auto [times, values] = ts->extract_field("value");
    ASSERT_EQ(times.size(), 3u);
    ASSERT_EQ(values.size(), 3u);

    EXPECT_NEAR(times[0], 0.1f, 0.001f);
    EXPECT_NEAR(times[1], 0.2f, 0.001f);
    EXPECT_NEAR(times[2], 0.3f, 0.001f);

    EXPECT_FLOAT_EQ(values[0], 1.5f);
    EXPECT_FLOAT_EQ(values[1], 2.5f);
    EXPECT_FLOAT_EQ(values[2], 3.5f);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ExtractArrayElement)
{
    ULogBuilder builder;
    builder.add_format("vec_msg:uint64_t timestamp;float[3] xyz");
    builder.add_subscription(0, 1, "vec_msg");

    // One data point with xyz = [10.0, 20.0, 30.0].
    float xyz[] = {10.0f, 20.0f, 30.0f};
    builder.add_data(1, 500000, reinterpret_cast<const uint8_t*>(xyz), sizeof(xyz));

    std::string path = builder.write_to_file(temp_ulog_path("array_elem"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto* ts = reader.data_for("vec_msg");
    ASSERT_NE(ts, nullptr);

    auto [t0, v0] = ts->extract_array_element("xyz", 0);
    auto [t1, v1] = ts->extract_array_element("xyz", 1);
    auto [t2, v2] = ts->extract_array_element("xyz", 2);

    ASSERT_EQ(v0.size(), 1u);
    ASSERT_EQ(v1.size(), 1u);
    ASSERT_EQ(v2.size(), 1u);

    EXPECT_FLOAT_EQ(v0[0], 10.0f);
    EXPECT_FLOAT_EQ(v1[0], 20.0f);
    EXPECT_FLOAT_EQ(v2[0], 30.0f);

    // Out of bounds.
    auto [t3, v3] = ts->extract_array_element("xyz", 5);
    EXPECT_TRUE(v3.empty());

    std::remove(path.c_str());
}

TEST(ULogReaderTest, MultiInstanceSubscription)
{
    ULogBuilder builder;
    builder.add_format("sensor:uint64_t timestamp;float temp");
    builder.add_subscription(0, 1, "sensor");
    builder.add_subscription(1, 2, "sensor");

    float temp1 = 25.0f, temp2 = 30.0f;
    builder.add_data(1, 100000, reinterpret_cast<const uint8_t*>(&temp1), sizeof(float));
    builder.add_data(2, 100000, reinterpret_cast<const uint8_t*>(&temp2), sizeof(float));

    std::string path = builder.write_to_file(temp_ulog_path("multi_inst"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto* ts0 = reader.data_for("sensor", 0);
    auto* ts1 = reader.data_for("sensor", 1);

    ASSERT_NE(ts0, nullptr);
    ASSERT_NE(ts1, nullptr);

    ASSERT_EQ(ts0->rows.size(), 1u);
    ASSERT_EQ(ts1->rows.size(), 1u);

    auto [times0, v0] = ts0->extract_field("temp");
    auto [times1, v1] = ts1->extract_field("temp");

    ASSERT_EQ(v0.size(), 1u);
    ASSERT_EQ(v1.size(), 1u);
    EXPECT_FLOAT_EQ(v0[0], 25.0f);
    EXPECT_FLOAT_EQ(v1[0], 30.0f);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, LogMessages)
{
    ULogBuilder builder;
    builder.add_log_message('6', 50000, "System booted");
    builder.add_log_message('4', 60000, "Low battery");

    std::string path = builder.write_to_file(temp_ulog_path("log_msgs"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto& logs = reader.log_messages();
    ASSERT_EQ(logs.size(), 2u);

    EXPECT_EQ(logs[0].log_level, '6');
    EXPECT_EQ(std::string(logs[0].level_name()), "INFO");
    EXPECT_EQ(logs[0].message, "System booted");

    EXPECT_EQ(logs[1].log_level, '4');
    EXPECT_EQ(std::string(logs[1].level_name()), "WARN");
    EXPECT_EQ(logs[1].message, "Low battery");

    std::remove(path.c_str());
}

TEST(ULogReaderTest, Dropouts)
{
    ULogBuilder builder;
    builder.add_format("dummy:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "dummy");

    float x = 1.0f;
    builder.add_data(1, 100000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_dropout(150);
    builder.add_data(1, 250000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_dropout(50);

    std::string path = builder.write_to_file(temp_ulog_path("dropouts"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    auto& dropouts = reader.dropouts();
    ASSERT_EQ(dropouts.size(), 2u);
    EXPECT_EQ(dropouts[0].duration_ms, 150u);
    EXPECT_EQ(dropouts[1].duration_ms, 50u);

    EXPECT_EQ(reader.metadata().dropout_count, 2u);
    EXPECT_EQ(reader.metadata().total_dropout_ms, 200u);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParameterDefaultRecord)
{
    ULogBuilder builder;
    builder.add_param_float("MC_ROLL_P", 6.5f);
    builder.add_param_default_float("MC_ROLL_P", 7.0f, 0x01);
    std::string path = builder.write_to_file(temp_ulog_path("param_default"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    ASSERT_EQ(reader.parameters().size(), 1u);
    EXPECT_EQ(reader.parameters()[0].key, "MC_ROLL_P");

    const auto* def = reader.parameter_default("MC_ROLL_P");
    ASSERT_NE(def, nullptr);
    EXPECT_TRUE(def->has_system);
    EXPECT_FALSE(def->has_airframe);
    EXPECT_FLOAT_EQ(def->system_float, 7.0f);
    EXPECT_EQ(reader.parameter_default("NOPE"), nullptr);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, TaggedLogMessage)
{
    ULogBuilder builder;
    builder.add_log_message_tagged('4', 7, 123456, "tagged text");
    std::string path = builder.write_to_file(temp_ulog_path("tagged_log"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    ASSERT_EQ(reader.log_messages().size(), 1u);
    const auto& m = reader.log_messages()[0];
    EXPECT_EQ(m.log_level, '4');
    EXPECT_EQ(m.tag, 7u);
    EXPECT_EQ(m.timestamp_us, 123456u);
    EXPECT_EQ(m.message, "tagged text");

    std::remove(path.c_str());
}

TEST(ULogReaderTest, ParameterChangeAndDropoutTimestamps)
{
    ULogBuilder builder;
    builder.add_format("dummy:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "dummy");

    float x = 1.0f;
    builder.add_data(1, 100000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_param_float("MC_ROLL_P", 8.0f);
    builder.add_data(1, 250000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_dropout(40);
    std::string path = builder.write_to_file(temp_ulog_path("param_dropout_ts"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    ASSERT_EQ(reader.changed_parameters().size(), 1u);
    EXPECT_EQ(reader.changed_parameters()[0].timestamp_us, 100000u);

    ASSERT_EQ(reader.dropouts().size(), 1u);
    EXPECT_EQ(reader.dropouts()[0].timestamp_us, 250000u);
    EXPECT_EQ(reader.dropouts()[0].duration_ms, 40u);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, InfoMultipleContinued)
{
    ULogBuilder builder;
    builder.add_info_multi("char[5] perf_counter", "hello", false);
    builder.add_info_multi("char[6] perf_counter", " world", true);
    std::string path = builder.write_to_file(temp_ulog_path("info_multi"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    ASSERT_EQ(reader.info_messages().size(), 1u);
    EXPECT_EQ(reader.info_messages()[0].key, "perf_counter");
    EXPECT_EQ(reader.info_messages()[0].as_string(), "hello world");

    std::remove(path.c_str());
}

TEST(ULogReaderTest, StartTimeIgnoresSamplesStampedBeforeLoggingStarted)
{
    // The builder's header says logging started at 1000 us.  A latched topic
    // logged with its old publication time (200 us) must not move the start.
    ULogBuilder builder;
    builder.add_format("latched:uint64_t timestamp;float x");
    builder.add_format("dummy:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "latched");
    builder.add_subscription(0, 2, "dummy");

    float x = 1.0f;
    builder.add_data(1, 200, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_data(2, 2000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_data(2, 5000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));

    std::string path = builder.write_to_file(temp_ulog_path("stale_start"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    EXPECT_EQ(reader.metadata().start_time_us, 1000u);
    EXPECT_EQ(reader.metadata().end_time_us, 5000u);
    EXPECT_EQ(reader.metadata().duration_us, 4000u);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, MetadataDuration)
{
    ULogBuilder builder;
    builder.add_format("dummy:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "dummy");

    float x = 1.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));
    builder.add_data(1, 5000000, reinterpret_cast<const uint8_t*>(&x), sizeof(float));

    std::string path = builder.write_to_file(temp_ulog_path("duration"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    EXPECT_EQ(reader.metadata().start_time_us, 1000000u);
    EXPECT_EQ(reader.metadata().end_time_us, 5000000u);
    EXPECT_EQ(reader.metadata().duration_us, 4000000u);
    EXPECT_NEAR(reader.metadata().duration_sec(), 4.0, 0.001);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, CloseAndReopen)
{
    ULogBuilder builder;
    builder.add_format("msg:uint64_t timestamp;float val");
    std::string path = builder.write_to_file(temp_ulog_path("reopen"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    EXPECT_TRUE(reader.is_open());
    EXPECT_NE(reader.format("msg"), nullptr);

    reader.close();
    EXPECT_FALSE(reader.is_open());
    EXPECT_EQ(reader.format("msg"), nullptr);

    // Reopen.
    ASSERT_TRUE(reader.open(path));
    EXPECT_TRUE(reader.is_open());
    EXPECT_NE(reader.format("msg"), nullptr);

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// ULog field type parsing
// ---------------------------------------------------------------------------

TEST(ULogFieldTypeTest, ParsePrimitiveTypes)
{
    int arr;

    EXPECT_EQ(parse_ulog_type("float", arr), ULogFieldType::Float);
    EXPECT_EQ(arr, 1);

    EXPECT_EQ(parse_ulog_type("uint32_t", arr), ULogFieldType::UInt32);
    EXPECT_EQ(arr, 1);

    EXPECT_EQ(parse_ulog_type("int64_t", arr), ULogFieldType::Int64);
    EXPECT_EQ(arr, 1);

    EXPECT_EQ(parse_ulog_type("bool", arr), ULogFieldType::Bool);
    EXPECT_EQ(arr, 1);

    EXPECT_EQ(parse_ulog_type("char", arr), ULogFieldType::Char);
    EXPECT_EQ(arr, 1);
}

TEST(ULogFieldTypeTest, ParseArrayTypes)
{
    int arr;

    EXPECT_EQ(parse_ulog_type("float[4]", arr), ULogFieldType::Float);
    EXPECT_EQ(arr, 4);

    EXPECT_EQ(parse_ulog_type("uint8_t[16]", arr), ULogFieldType::UInt8);
    EXPECT_EQ(arr, 16);

    EXPECT_EQ(parse_ulog_type("char[40]", arr), ULogFieldType::Char);
    EXPECT_EQ(arr, 40);
}

TEST(ULogFieldTypeTest, ParseNestedType)
{
    int arr;
    EXPECT_EQ(parse_ulog_type("vehicle_status", arr), ULogFieldType::Nested);
    EXPECT_EQ(arr, 1);
}

TEST(ULogFieldTypeTest, FieldSizes)
{
    EXPECT_EQ(ulog_field_size(ULogFieldType::Int8), 1u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::UInt8), 1u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Int16), 2u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::UInt16), 2u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Int32), 4u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::UInt32), 4u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Int64), 8u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::UInt64), 8u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Float), 4u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Double), 8u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Bool), 1u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Char), 1u);
    EXPECT_EQ(ulog_field_size(ULogFieldType::Nested), 0u);
}

TEST(ULogReaderTest, LoadHooksReportProgressUpToFileSize)
{
    ULogBuilder builder;
    builder.add_format("test_msg:uint64_t timestamp;float v");
    builder.add_subscription(0, 1, "test_msg");
    for (uint64_t t = 1; t <= 20; ++t)
    {
        const float v = static_cast<float>(t);
        builder.add_data(1, t * 1000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    }
    const std::string path = builder.write_to_file(temp_ulog_path("progress"));

    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    ASSERT_TRUE(ifs.is_open());
    const auto file_size = static_cast<uint64_t>(ifs.tellg());
    ifs.close();

    std::atomic<uint64_t> parsed{0};
    std::atomic<bool>     cancel{false};
    ULogReader            reader;
    reader.set_load_hooks(&parsed, &cancel);
    ASSERT_TRUE(reader.open(path));
    EXPECT_EQ(parsed.load(), file_size);
    EXPECT_EQ(reader.metadata().message_count, 20u);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, LoadHooksCancelStopsOpen)
{
    ULogBuilder builder;
    builder.add_format("test_msg:uint64_t timestamp;float v");
    builder.add_subscription(0, 1, "test_msg");
    const float v = 1.0f;
    builder.add_data(1, 1000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    const std::string path = builder.write_to_file(temp_ulog_path("cancel"));

    std::atomic<uint64_t> parsed{0};
    std::atomic<bool>     cancel{true};
    ULogReader            reader;
    reader.set_load_hooks(&parsed, &cancel);
    EXPECT_FALSE(reader.open(path));
    EXPECT_FALSE(reader.is_open());
    EXPECT_NE(reader.last_error().find("cancelled"), std::string::npos);

    // The hooks are one-shot: a later open on the same reader is not cancelled.
    EXPECT_TRUE(reader.open(path));

    std::remove(path.c_str());
}

TEST(ULogReaderTest, EnsureGenerationAboveOrdersAfterReplacedReader)
{
    ULogReader     reader;
    const uint64_t g = reader.generation();
    reader.ensure_generation_above(g + 5);
    EXPECT_GT(reader.generation(), g + 5);
    const uint64_t cur = reader.generation();
    reader.ensure_generation_above(0);
    EXPECT_EQ(reader.generation(), cur);
}

TEST(ULogReaderTest, ColumnarStorageTwoInterleavedSubscriptions)
{
    // "sa" records are 16 bytes (ts, float, int32); "sb" are 19 (ts, double, uint16, uint8).
    ULogBuilder builder;
    builder.add_format("sa:uint64_t timestamp;float x;int32_t n");
    builder.add_format("sb:uint64_t timestamp;double d;uint16_t k;uint8_t flag");
    builder.add_subscription(0, 1, "sa");
    builder.add_subscription(0, 2, "sb");

    constexpr int N = 1000;
    for (int i = 0; i < N; ++i)
    {
        uint8_t       a[8];
        const float   x = static_cast<float>(i) * 0.5f;
        const int32_t n = i - 500;
        std::memcpy(a, &x, 4);
        std::memcpy(a + 4, &n, 4);
        builder.add_data(1, 1000 + static_cast<uint64_t>(i) * 10, a, sizeof(a));

        uint8_t        b[11];
        const double   d    = static_cast<double>(i) * 0.25;
        const uint16_t k    = static_cast<uint16_t>(i);
        const uint8_t  flag = static_cast<uint8_t>(i & 1);
        std::memcpy(b, &d, 8);
        std::memcpy(b + 8, &k, 2);
        b[10] = flag;
        builder.add_data(2, 1005 + static_cast<uint64_t>(i) * 10, b, sizeof(b));
    }
    const std::string path = builder.write_to_file(temp_ulog_path("columnar"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    EXPECT_EQ(reader.metadata().message_count, 2u * N);
    EXPECT_EQ(reader.unknown_msg_id_count(), 0u);

    const auto* sa = reader.data_for("sa");
    const auto* sb = reader.data_for("sb");
    ASSERT_NE(sa, nullptr);
    ASSERT_NE(sb, nullptr);
    ASSERT_EQ(sa->rows.size(), static_cast<size_t>(N));
    ASSERT_EQ(sb->rows.size(), static_cast<size_t>(N));
    EXPECT_EQ(sa->rows.stride(), 16u);
    EXPECT_EQ(sb->rows.stride(), 19u);
    EXPECT_EQ(sa->rows.timestamps().size(), static_cast<size_t>(N));

    for (int i = 0; i < N; ++i)
    {
        const auto ra = sa->rows[static_cast<size_t>(i)];
        EXPECT_EQ(ra.timestamp_us, 1000u + static_cast<uint64_t>(i) * 10);
        EXPECT_EQ(ra.payload.size(), 16u);
        EXPECT_EQ(ra.field_at<uint64_t>(0), ra.timestamp_us);
        EXPECT_FLOAT_EQ(ra.field_at<float>(8), static_cast<float>(i) * 0.5f);
        EXPECT_EQ(ra.field_at<int32_t>(12), i - 500);

        const auto rb = sb->rows[static_cast<size_t>(i)];
        EXPECT_EQ(rb.timestamp_us, 1005u + static_cast<uint64_t>(i) * 10);
        EXPECT_EQ(rb.payload.size(), 19u);
        EXPECT_DOUBLE_EQ(rb.field_at<double>(8), static_cast<double>(i) * 0.25);
        EXPECT_EQ(rb.field_at<uint16_t>(16), static_cast<uint16_t>(i));
        EXPECT_EQ(rb.field_at<uint8_t>(18), static_cast<uint8_t>(i & 1));
    }

    // Range-for visits the same rows as indexing.
    size_t visited = 0;
    for (const auto row : sa->rows)
    {
        EXPECT_EQ(row.timestamp_us, sa->rows[visited].timestamp_us);
        ++visited;
    }
    EXPECT_EQ(visited, static_cast<size_t>(N));

    auto [t, n] = sa->extract_field("n");
    ASSERT_EQ(n.size(), static_cast<size_t>(N));
    EXPECT_FLOAT_EQ(n.front(), -500.0f);
    EXPECT_FLOAT_EQ(n.back(), 499.0f);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, TrimmedRecordIsZeroPaddedToTheFormatSize)
{
    ULogBuilder builder;
    builder.add_format("sh:uint64_t timestamp;float a;float b");
    builder.add_subscription(0, 1, "sh");

    const float full[2] = {1.5f, 2.5f};
    builder.add_data(1, 100, reinterpret_cast<const uint8_t*>(full), sizeof(full));
    const float a_only = 7.0f;   // the log trimmed the trailing float
    builder.add_data(1, 200, reinterpret_cast<const uint8_t*>(&a_only), sizeof(a_only));
    builder.add_data(1, 300, nullptr, 0);   // only the timestamp survived
    const std::string path = builder.write_to_file(temp_ulog_path("trimmed"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    const auto* ts = reader.data_for("sh");
    ASSERT_NE(ts, nullptr);
    ASSERT_EQ(ts->rows.size(), 3u);
    EXPECT_EQ(ts->rows.stride(), 16u);

    EXPECT_FLOAT_EQ(ts->rows[0].field_at<float>(8), 1.5f);
    EXPECT_FLOAT_EQ(ts->rows[0].field_at<float>(12), 2.5f);

    EXPECT_EQ(ts->rows[1].payload.size(), 16u);
    EXPECT_FLOAT_EQ(ts->rows[1].field_at<float>(8), 7.0f);
    EXPECT_FLOAT_EQ(ts->rows[1].field_at<float>(12), 0.0f);

    EXPECT_EQ(ts->rows[2].timestamp_us, 300u);
    EXPECT_FLOAT_EQ(ts->rows[2].field_at<float>(8), 0.0f);
    EXPECT_FLOAT_EQ(ts->rows[2].field_at<float>(12), 0.0f);

    std::remove(path.c_str());
}

TEST(ULogReaderTest, DataRecordWithUnknownMsgIdIsSkippedAndCounted)
{
    ULogBuilder builder;
    builder.add_format("known:uint64_t timestamp;float v");
    builder.add_subscription(0, 3, "known");
    const float v = 4.0f;
    builder.add_data(3, 100, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    builder.add_data(9, 150, reinterpret_cast<const uint8_t*>(&v), sizeof(v));       // never added
    builder.add_data(60000, 160, reinterpret_cast<const uint8_t*>(&v), sizeof(v));   // far id
    builder.add_data(3, 200, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    const std::string path = builder.write_to_file(temp_ulog_path("unknown_id"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    EXPECT_EQ(reader.unknown_msg_id_count(), 2u);
    const auto* ts = reader.data_for("known");
    ASSERT_NE(ts, nullptr);
    EXPECT_EQ(ts->rows.size(), 2u);
    EXPECT_EQ(reader.metadata().message_count, 2u);

    // The count describes the last open() only.
    reader.close();
    EXPECT_EQ(reader.unknown_msg_id_count(), 0u);

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// Damaged logs: flag bits, appended data, corrupt blocks
// ---------------------------------------------------------------------------

namespace
{

std::string damaged_log_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_ulog_damage_" + name + ".ulg"))
        .string();
}

// A log of topic "att" (one float) at msg_id 0 and "pos" (three floats) at 1.
ULogBuilder definitions(bool flag_bits = false, uint8_t incompat0 = 0, uint8_t incompat1 = 0)
{
    ULogBuilder b;
    if (flag_bits)
        b.add_flag_bits(incompat0, incompat1);
    b.add_format("att:uint64_t timestamp;float roll;");
    b.add_format("pos:uint64_t timestamp;float x;float y;float z;");
    b.add_info_string("sys_name", "PX4");
    return b;
}

void subscribe(ULogBuilder& b)
{
    b.add_subscription(0, 0, "att");
    b.add_subscription(0, 1, "pos");
}

// Record i: att.roll = i; every fourth also pos = (i, -i, 2i); a sync every 50.
void add_samples(ULogBuilder& b, int first, int count)
{
    for (int i = first; i < first + count; ++i)
    {
        const float    v  = static_cast<float>(i);
        const uint64_t ts = 10000u + 1000u * static_cast<uint64_t>(i);
        b.add_data(0, ts, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
        if (i % 4 == 0)
        {
            const float p[3] = {v, -v, 2.0f * v};
            b.add_data(1, ts, reinterpret_cast<const uint8_t*>(p), sizeof(p));
        }
        if (i % 50 == 49)
            b.add_sync();
    }
}

std::vector<uint8_t> random_bytes(size_t n, uint32_t seed)
{
    std::mt19937         rng(seed);
    std::vector<uint8_t> out(n);
    for (auto& b : out)
        b = static_cast<uint8_t>(rng() & 0xFF);
    return out;
}

// Every stored record is one add_samples() wrote: nothing invented, in order.
void expect_only_real_samples(const ULogReader& r)
{
    uint64_t last = 0;
    for (const auto row : r.data_for("att")->rows)
    {
        const float v = row.field_at<float>(8);
        EXPECT_EQ(row.timestamp_us, 10000u + 1000u * static_cast<uint64_t>(v));
        EXPECT_GT(row.timestamp_us, last);
        last = row.timestamp_us;
    }
    for (const auto row : r.data_for("pos")->rows)
    {
        const float x = row.field_at<float>(8);
        EXPECT_FLOAT_EQ(row.field_at<float>(12), -x);
        EXPECT_FLOAT_EQ(row.field_at<float>(16), 2.0f * x);
    }
}

}   // namespace

TEST(ULogDamage, IntactLogReportsNoDamage)
{
    ULogBuilder b = definitions(true);
    subscribe(b);
    add_samples(b, 0, 200);
    const std::string path = b.write_to_file(damaged_log_path("intact"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_EQ(r.data_for("att")->rows.size(), 200u);
    EXPECT_EQ(r.data_for("pos")->rows.size(), 50u);
    EXPECT_FALSE(r.metadata().damaged());
    EXPECT_EQ(r.metadata().corrupt_bytes, 0u);
    EXPECT_EQ(r.metadata().truncated_bytes, 0u);
    EXPECT_TRUE(r.metadata().damage_summary().empty());
    std::filesystem::remove(path);
}

TEST(ULogDamage, UnknownIncompatibleFlagIsRefused)
{
    for (const auto& [b0, b1] : {std::pair<uint8_t, uint8_t>{0x02, 0}, {0x01, 0x80}})
    {
        ULogBuilder b = definitions(true, b0, b1);
        subscribe(b);
        add_samples(b, 0, 10);
        const std::string path = b.write_to_file(damaged_log_path("incompat"));

        ULogReader r;
        EXPECT_FALSE(r.open(path));
        EXPECT_FALSE(r.is_open());
        EXPECT_NE(r.last_error().find("does not support"), std::string::npos) << r.last_error();
        std::filesystem::remove(path);
    }
}

TEST(ULogDamage, UnknownCompatibleFlagIsIgnored)
{
    ULogBuilder b = definitions(true);
    subscribe(b);
    add_samples(b, 0, 10);
    b.buffer()[16 + 3]     = 0xFF;   // compat_flags[0]
    const std::string path = b.write_to_file(damaged_log_path("compat"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_EQ(r.metadata().compat_flags[0], 0xFF);
    EXPECT_EQ(r.data_for("att")->rows.size(), 10u);
    std::filesystem::remove(path);
}

TEST(ULogDamage, TruncatedLastRecordIsDroppedAndIsNotDamage)
{
    ULogBuilder b = definitions();
    subscribe(b);
    add_samples(b, 0, 100);
    b.add_log_message('6', 1, "a long text message that is cut in the middle");
    b.cut(30);
    const std::string path = b.write_to_file(damaged_log_path("truncated"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_EQ(r.data_for("att")->rows.size(), 100u);
    EXPECT_TRUE(r.log_messages().empty());
    EXPECT_FALSE(r.metadata().damaged());
    EXPECT_GT(r.metadata().truncated_bytes, 0u);
    std::filesystem::remove(path);
}

TEST(ULogDamage, AppendedDataAfterACutRecordIsRead)
{
    ULogBuilder b = definitions(true, 0x01);
    subscribe(b);
    add_samples(b, 0, 101);   // the last record is a "pos"
    b.cut(7);                 // the logger died in the middle of it
    const size_t first = b.buffer().size();
    b.set_appended_offset(0, first);
    b.add_log_message('2', 555, "hardfault at 0x08001234");
    b.add_info_multi("char[5] hardfault_plain", "stack", false);
    const size_t second = b.buffer().size();
    b.set_appended_offset(1, second);
    b.add_log_message('3', 556, "second crash dump");
    const std::string path = b.write_to_file(damaged_log_path("appended"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_EQ(r.data_for("att")->rows.size(), 101u);
    EXPECT_EQ(r.data_for("pos")->rows.size(), 25u);   // 26 written, the last one cut
    ASSERT_EQ(r.log_messages().size(), 2u);
    EXPECT_EQ(r.log_messages()[0].message, "hardfault at 0x08001234");
    EXPECT_EQ(r.log_messages()[1].message, "second crash dump");
    EXPECT_EQ(r.info_string("hardfault_plain"), "stack");
    EXPECT_EQ(r.metadata().appended_offsets, (std::vector<uint64_t>{first, second}));
    EXPECT_FALSE(r.metadata().damaged());
    EXPECT_GT(r.metadata().truncated_bytes, 0u);
    std::filesystem::remove(path);
}

TEST(ULogDamage, AppendedOffsetBehindTheFileIsDamage)
{
    ULogBuilder b = definitions(true, 0x01);
    subscribe(b);
    add_samples(b, 0, 20);
    b.set_appended_offset(0, b.buffer().size() + 1000);
    const std::string path = b.write_to_file(damaged_log_path("appended_bad"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_EQ(r.data_for("att")->rows.size(), 20u);
    EXPECT_TRUE(r.metadata().appended_offsets.empty());
    EXPECT_TRUE(r.metadata().damaged());
    EXPECT_NE(r.metadata().damage_summary().find("appended"), std::string::npos);
    std::filesystem::remove(path);
}

TEST(ULogDamage, GarbageBlockBetweenRecordsIsSkipped)
{
    for (uint32_t seed = 1; seed <= 20; ++seed)
    {
        ULogBuilder b = definitions();
        subscribe(b);
        add_samples(b, 0, 120);   // ends with a "att" record
        b.add_bytes(random_bytes(4096, seed));
        add_samples(b, 120, 120);
        const std::string path = b.write_to_file(damaged_log_path("garbage"));

        ULogReader r;
        ASSERT_TRUE(r.open(path)) << r.last_error();
        EXPECT_TRUE(r.metadata().damaged());
        EXPECT_EQ(r.metadata().corrupt_blocks, 1u);
        // The garbage, plus at most the record before it.
        EXPECT_GE(r.metadata().corrupt_bytes, 4096u);
        EXPECT_LE(r.metadata().corrupt_bytes, 4096u + 17u);
        EXPECT_GE(r.data_for("att")->rows.size(), 239u);
        EXPECT_EQ(r.data_for("pos")->rows.size(), 60u);
        expect_only_real_samples(r);
        EXPECT_NE(r.metadata().damage_summary().find(std::to_string(r.metadata().corrupt_bytes)),
                  std::string::npos);
        std::filesystem::remove(path);
    }
}

TEST(ULogDamage, OverwrittenBlockResumesWithinAFewRecords)
{
    const std::vector<std::vector<uint8_t>> blocks = {std::vector<uint8_t>(512, 0x00),
                                                      std::vector<uint8_t>(512, 0xFF),
                                                      std::vector<uint8_t>(512, 'D'),
                                                      random_bytes(512, 7),
                                                      random_bytes(512, 8)};
    for (const auto& block : blocks)
    {
        ULogBuilder b = definitions();
        subscribe(b);
        add_samples(b, 0, 400);
        // Sector-sized damage at a place that is not a record boundary.
        std::copy(block.begin(), block.end(), b.buffer().begin() + 4096);
        const std::string path = b.write_to_file(damaged_log_path("overwritten"));

        ULogReader r;
        ASSERT_TRUE(r.open(path)) << r.last_error();
        EXPECT_TRUE(r.metadata().damaged());
        EXPECT_GE(r.metadata().corrupt_bytes, 512u);
        EXPECT_LE(r.metadata().corrupt_bytes, 512u + 64u);
        EXPECT_GE(r.data_for("att")->rows.size(), 370u);
        EXPECT_LT(r.data_for("att")->rows.size(), 400u);
        EXPECT_FLOAT_EQ(r.data_for("att")->rows.back().field_at<float>(8), 399.0f);
        expect_only_real_samples(r);
        std::filesystem::remove(path);
    }
}

// Random bytes contain headers that look right by themselves (a 'B' or 'L' with
// any size).  Following one would skip good data behind the block.
TEST(ULogDamage, BigRandomBlockCostsNoGoodData)
{
    for (uint32_t seed = 1; seed <= 20; ++seed)
    {
        ULogBuilder b = definitions();
        subscribe(b);
        add_samples(b, 0, 120);
        // The block itself does not start like a record of a type added later,
        // which a reader has to accept.
        auto block = random_bytes(65536, seed);
        block[2]   = 0;
        b.add_bytes(block);
        add_samples(b, 120, 8000);
        const std::string path = b.write_to_file(damaged_log_path("big_random"));

        ULogReader r;
        ASSERT_TRUE(r.open(path)) << r.last_error();
        EXPECT_GE(r.metadata().corrupt_bytes, 65536u);
        EXPECT_LE(r.metadata().corrupt_bytes, 65536u + 17u);
        EXPECT_GE(r.data_for("att")->rows.size(), 8119u);
        EXPECT_TRUE(r.log_messages().empty());
        std::filesystem::remove(path);
    }
}

TEST(ULogDamage, MissingBlockIsDetected)
{
    ULogBuilder b = definitions();
    subscribe(b);
    add_samples(b, 0, 400);
    auto& buf = b.buffer();
    buf.erase(buf.begin() + 3001, buf.begin() + 3001 + 777);
    const std::string path = b.write_to_file(damaged_log_path("missing"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_TRUE(r.metadata().damaged());
    EXPECT_LE(r.metadata().corrupt_bytes, 64u);   // only the torn records are in the file
    EXPECT_GE(r.data_for("att")->rows.size(), 350u);
    expect_only_real_samples(r);
    std::filesystem::remove(path);
}

TEST(ULogDamage, GarbageUpToTheEndKeepsWhatCameBefore)
{
    ULogBuilder b = definitions();
    subscribe(b);
    add_samples(b, 0, 100);
    b.add_bytes(std::vector<uint8_t>(100000, 0xFF));
    const std::string path = b.write_to_file(damaged_log_path("garbage_tail"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_GE(r.data_for("att")->rows.size(), 99u);
    EXPECT_GE(r.metadata().corrupt_bytes, 100000u);
    expect_only_real_samples(r);
    std::filesystem::remove(path);
}

TEST(ULogDamage, SyncMagicRecoversWhenSubscriptionsAreLost)
{
    // "pos" data only, and its subscription is overwritten: no data record can
    // be recognised, so only the sync records bring the reader back.
    ULogBuilder b = definitions();
    b.add_subscription(0, 0, "att");
    const size_t damaged = b.buffer().size();
    b.add_subscription(0, 1, "pos");
    for (int i = 0; i < 10; ++i)
    {
        const float p[3] = {1.0f, 2.0f, 3.0f};
        b.add_data(1, 10000u, reinterpret_cast<const uint8_t*>(p), sizeof(p));
    }
    b.add_sync();
    add_samples(b, 0, 40);
    for (size_t i = 0; i < 12; ++i)
        b.buffer()[damaged + i] = 0xFF;
    const std::string path = b.write_to_file(damaged_log_path("sync"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_TRUE(r.metadata().damaged());
    EXPECT_EQ(r.data_for("att")->rows.size(), 40u);
    EXPECT_EQ(r.data_for("pos"), nullptr);
    std::filesystem::remove(path);
}

TEST(ULogDamage, DamageInTheDefinitionsKeepsTheOtherTopics)
{
    ULogBuilder  b     = definitions();
    const size_t start = b.buffer().size();
    b.add_format("gone:uint64_t timestamp;float a;");
    const size_t end = b.buffer().size();
    b.add_param_float("P_A", 1.0f);
    b.add_param_float("P_B", 2.0f);
    b.add_param_float("P_C", 3.0f);
    subscribe(b);
    add_samples(b, 0, 50);
    for (size_t i = start; i < end; ++i)
        b.buffer()[i] = 0x00;
    const std::string path = b.write_to_file(damaged_log_path("definitions"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_TRUE(r.metadata().damaged());
    EXPECT_EQ(r.format("gone"), nullptr);
    EXPECT_EQ(r.parameters().size(), 3u);
    EXPECT_EQ(r.data_for("att")->rows.size(), 50u);
    expect_only_real_samples(r);
    std::filesystem::remove(path);
}

TEST(ULogDamage, UnknownRecordTypesAreNotDamage)
{
    ULogBuilder b = definitions();
    b.add_raw_message('Z', {1, 2, 3});   // in the definitions too
    b.add_format("late:uint64_t timestamp;float a;");
    subscribe(b);
    for (int i = 0; i < 100; ++i)
    {
        add_samples(b, i, 1);
        b.add_raw_message('Y', std::vector<uint8_t>(static_cast<size_t>(i), 0xFF));
        b.add_raw_message('y', {});
    }
    const std::string path = b.write_to_file(damaged_log_path("unknown_types"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_FALSE(r.metadata().damaged()) << r.metadata().damage_summary();
    EXPECT_NE(r.format("late"), nullptr);
    EXPECT_EQ(r.data_for("att")->rows.size(), 100u);
    std::filesystem::remove(path);
}

TEST(ULogDamage, TrailingPaddingLeftOutByTheWriterIsNotDamage)
{
    ULogBuilder b;
    b.add_format("pad:uint64_t timestamp;float v;uint8_t[4] _padding0;");
    b.add_subscription(0, 0, "pad");
    for (int i = 0; i < 20; ++i)
    {
        const float v = static_cast<float>(i);
        b.add_data(0, 1000u + static_cast<uint64_t>(i), reinterpret_cast<const uint8_t*>(&v), 4);
    }
    b.add_bytes(random_bytes(300, 3));
    for (int i = 20; i < 40; ++i)
    {
        const float v = static_cast<float>(i);
        b.add_data(0, 1000u + static_cast<uint64_t>(i), reinterpret_cast<const uint8_t*>(&v), 4);
    }
    const std::string path = b.write_to_file(damaged_log_path("padding"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_LE(r.metadata().corrupt_bytes, 300u + 17u);
    EXPECT_GE(r.data_for("pad")->rows.size(), 39u);
    std::filesystem::remove(path);
}

// A big block that looks like record headers everywhere must not make the
// search quadratic: 16 MiB finish quickly.
TEST(ULogDamage, SearchIsLinearInTheSizeOfTheDamage)
{
    ULogBuilder b = definitions();
    subscribe(b);
    add_samples(b, 0, 10);
    std::vector<uint8_t> evil(size_t{16} << 20);
    for (size_t i = 0; i + 3 <= evil.size(); i += 3)
    {
        evil[i]     = 2;
        evil[i + 1] = 0;
        evil[i + 2] = 'D';   // size 2, unknown content
    }
    b.add_bytes(evil);
    add_samples(b, 10, 100);
    const std::string path = b.write_to_file(damaged_log_path("linear"));

    ULogReader r;
    ASSERT_TRUE(r.open(path)) << r.last_error();
    EXPECT_TRUE(r.metadata().damaged());
    EXPECT_FLOAT_EQ(r.data_for("att")->rows.back().field_at<float>(8), 109.0f);
    std::filesystem::remove(path);
}
