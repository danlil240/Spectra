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
#include <fstream>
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
    EXPECT_NE(reader.last_error().find("magic"), std::string::npos);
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
