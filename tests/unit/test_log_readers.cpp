// Unit tests for the LogReader layer in src/io/logs/: the registry, the ULog
// and MCAP readers, the ros2msg schema parser and the CDR decoder.
//
// ULog data comes from the committed fixture (tests/data/ulog) and from
// ULogBuilder; MCAP files are written in the test with the vendored
// foxglove/mcap writer.

#include <gtest/gtest.h>

#include "io/logs/log_reader.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "io/logs/mcap_log_reader.hpp"
#include "io/logs/ros2msg_cdr.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "ulog_builder.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef SPECTRA_HAS_MCAP
    #include <mcap/writer.hpp>
#endif

using namespace spectra::logs;

namespace
{

std::string fixture_ulog()
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";
}

std::string temp_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_log_readers_" + name)).string();
}

void write_bytes(const std::string& path, const std::vector<uint8_t>& bytes)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

size_t field_index(const LogReader& r, const std::string& topic, const std::string& path)
{
    auto idx = r.find_field(topic, path);
    EXPECT_TRUE(idx.has_value()) << "missing field " << topic << "/" << path;
    return idx.value_or(0);
}

// Little/big endian XCDR1 writer for test payloads.
class CdrWriter
{
   public:
    explicit CdrWriter(bool little = true) : little_(little)
    {
        buf_ = {std::byte{0},
                std::byte{little ? uint8_t{1} : uint8_t{0}},
                std::byte{0},
                std::byte{0}};
    }

    template <typename T>
    CdrWriter& put(T v)
    {
        align(sizeof(T));
        unsigned char bytes[sizeof(T)];
        std::memcpy(bytes, &v, sizeof(T));
        if (!little_)
            std::reverse(bytes, bytes + sizeof(T));
        for (unsigned char b : bytes)
            buf_.push_back(std::byte{b});
        return *this;
    }

    CdrWriter& str(const std::string& s)
    {
        put<uint32_t>(static_cast<uint32_t>(s.size() + 1));
        for (char c : s)
            buf_.push_back(static_cast<std::byte>(c));
        buf_.push_back(std::byte{0});
        return *this;
    }

    const std::vector<std::byte>& bytes() const { return buf_; }

   private:
    void align(size_t n)
    {
        while ((buf_.size() - 4) % n != 0)
            buf_.push_back(std::byte{0});
    }

    bool                   little_;
    std::vector<std::byte> buf_;
};

// A small ROS 2 style schema exercising nesting, fixed arrays, sequences,
// strings, constants and bounded types.
constexpr const char* POSE_SCHEMA = R"(# A stamped pose
uint8 MODE_A=1
uint8 MODE_B = 2
std_msgs/Header header
geometry_msgs/Pose pose
float64[3] fixed
int32[] dyn
string<=8 label
uint8[] blob
bool flag
================================================================================
MSG: std_msgs/Header
builtin_interfaces/Time stamp
string frame_id
================================================================================
MSG: builtin_interfaces/Time
int32 sec
uint32 nanosec
================================================================================
MSG: geometry_msgs/Pose
Point position   # same-package reference
float32 w 1.0
================================================================================
MSG: geometry_msgs/Point
float64 x
float64 y
float64 z
)";

std::vector<std::byte> pose_message(int i, bool little = true, size_t blob_size = 2)
{
    CdrWriter w(little);
    w.put<int32_t>(100 + i).put<uint32_t>(500u);                     // header.stamp
    w.str("map");                                                    // header.frame_id
    w.put<double>(1.0 * i).put<double>(2.0 * i).put<double>(-1.0);   // pose.position
    w.put<float>(0.5f);                                              // pose.w
    w.put<double>(10.0).put<double>(11.0).put<double>(12.0);         // fixed[3]
    w.put<uint32_t>(2).put<int32_t>(-i).put<int32_t>(i * 3);         // dyn
    w.str("abc");                                                    // label
    w.put<uint32_t>(static_cast<uint32_t>(blob_size));               // blob
    for (size_t b = 0; b < blob_size; ++b)
        w.put<uint8_t>(static_cast<uint8_t>(b));
    w.put<uint8_t>(i % 2 ? 1 : 0);   // flag
    return w.bytes();
}

}   // namespace

// ─── Field tree / filter ─────────────────────────────────────────────────────

TEST(LogFieldTree, GroupsByTopicAndPathSegments)
{
    std::vector<LogField> fields = {
        {"/imu", "angular_velocity.x", "float64", "", 5},
        {"/imu", "angular_velocity.y", "float64", "", 5},
        {"/imu", "header.stamp.sec", "int32", "", 5},
        {"/odom", "q[0]", "float", "", 7},
    };
    LogFieldNode root = build_field_tree(fields);
    ASSERT_EQ(root.children.size(), 2u);
    const auto& imu = root.children[0];
    EXPECT_EQ(imu.name, "/imu");
    EXPECT_EQ(imu.field_index, -1);
    ASSERT_EQ(imu.children.size(), 2u);
    EXPECT_EQ(imu.children[0].name, "angular_velocity");
    ASSERT_EQ(imu.children[0].children.size(), 2u);
    EXPECT_EQ(imu.children[0].children[1].name, "y");
    EXPECT_EQ(imu.children[0].children[1].field_index, 1);
    EXPECT_EQ(imu.children[1].children[0].children[0].name, "sec");
    EXPECT_EQ(imu.children[1].children[0].children[0].field_index, 2);
    EXPECT_EQ(root.children[1].sample_count, 7u);
    EXPECT_EQ(root.children[1].children[0].name, "q[0]");
}

TEST(LogFieldTree, FilterIsCaseInsensitiveOverTopicAndPath)
{
    LogField f{"vehicle_attitude", "q[0]", "float", "", 1};
    EXPECT_TRUE(field_matches_filter(f, ""));
    EXPECT_TRUE(field_matches_filter(f, "ATTITUDE"));
    EXPECT_TRUE(field_matches_filter(f, "attitude/q"));
    EXPECT_FALSE(field_matches_filter(f, "gyro"));
    EXPECT_EQ(f.full_name(), "vehicle_attitude/q[0]");
}

// QA S1-22: words separated by spaces are each matched, in any order.
TEST(LogFieldTree, FilterMatchesEveryWordOfAMultiWordQuery)
{
    LogField f{"/odom", "pose.pose.position.x", "float64", "", 1};
    EXPECT_TRUE(field_matches_filter(f, "odom position.x"));
    EXPECT_TRUE(field_matches_filter(f, "  POSITION.X   odom "));
    EXPECT_FALSE(field_matches_filter(f, "odom velocity"));
    EXPECT_TRUE(field_matches_filter(f, "   "));
}

// ─── Registry ────────────────────────────────────────────────────────────────

TEST(LogReaderRegistry, BuiltinsCoverULogAndMcap)
{
    LogReaderRegistry reg;
    register_builtin_log_readers(reg);
    auto exts = reg.extensions();
    EXPECT_NE(std::find(exts.begin(), exts.end(), "ulg"), exts.end());
#ifdef SPECTRA_HAS_MCAP
    EXPECT_NE(std::find(exts.begin(), exts.end(), "mcap"), exts.end());
    EXPECT_EQ(reg.count(), 2u);
#else
    EXPECT_EQ(reg.count(), 1u);
#endif
}

TEST(LogReaderRegistry, MagicBytesWinOverExtension)
{
    LogReaderRegistry reg;
    register_builtin_log_readers(reg);

    const uint8_t ulog_head[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35, 0x01};
    const uint8_t mcap_head[] = {0x89, 'M', 'C', 'A', 'P', '0', '\r', '\n'};
    EXPECT_EQ(reg.detect("bin", ulog_head), "ULog");
    EXPECT_EQ(reg.detect("ulg", ulog_head), "ULog");
#ifdef SPECTRA_HAS_MCAP
    EXPECT_EQ(reg.detect("ulg", mcap_head), "MCAP");   // content beats a wrong name
    EXPECT_EQ(reg.detect("mcap", {}), "MCAP");         // extension fallback
#else
    EXPECT_EQ(reg.detect("ulg", mcap_head), "ULog");
#endif
    EXPECT_EQ(reg.detect("csv", {}), "");

    // Files on disk: the fixture copied under a misleading name is still ULog.
    const std::string renamed = temp_path("renamed.dat");
    std::filesystem::copy_file(fixture_ulog(),
                               renamed,
                               std::filesystem::copy_options::overwrite_existing);
    EXPECT_EQ(reg.detect(renamed), "ULog");
    EXPECT_TRUE(reg.can_open(renamed));
    std::filesystem::remove(renamed);
}

TEST(LogReaderRegistry, OpenReportsErrors)
{
    LogReaderRegistry reg;
    register_builtin_log_readers(reg);
    std::string error;

    EXPECT_EQ(reg.open(temp_path("does_not_exist.ulg"), &error), nullptr);
    EXPECT_NE(error.find("Not a file"), std::string::npos);

    const std::string txt = temp_path("plain.txt");
    write_bytes(txt, {'h', 'i'});
    EXPECT_EQ(reg.open(txt, &error), nullptr);
    EXPECT_NE(error.find("Unsupported"), std::string::npos);

    // Right extension, wrong content: picked by extension, then fails to open.
    const std::string bad = temp_path("bad.ulg");
    write_bytes(bad, {'n', 'o', 't', ' ', 'u', 'l', 'o', 'g'});
    EXPECT_EQ(reg.open(bad, &error), nullptr);
    EXPECT_EQ(error.rfind("ULog: ", 0), 0u) << error;

    std::filesystem::remove(txt);
    std::filesystem::remove(bad);
}

namespace
{
class FakeReader final : public LogReader
{
   public:
    std::string_view format_name() const override { return "Fake"; }
    bool             open(const std::string& p) override
    {
        path_   = p;
        fields_ = {{"topic", "x", "float", "m", 2}};
        return true;
    }
    const std::vector<LogField>& fields() const override { return fields_; }
    bool                         read(size_t i, LogSeries& out) const override
    {
        if (i != 0)
            return fail("bad index");
        out.time   = {1.0, 2.0, 3.0};
        out.values = {10.0, 20.0, 30.0};
        return true;
    }

   private:
    std::vector<LogField> fields_;
};
}   // namespace

TEST(LogReaderRegistry, CustomFormatsCanBeRegisteredAndRemoved)
{
    LogReaderRegistry reg;
    register_builtin_log_readers(reg);
    const size_t builtin = reg.count();

    reg.register_format({"Fake", {".FAKE"}}, []() { return std::make_unique<FakeReader>(); });
    EXPECT_EQ(reg.count(), builtin + 1);
    EXPECT_EQ(reg.detect("fake", {}), "Fake");   // extension normalized

    const std::string path = temp_path("data.fake");
    write_bytes(path, {1, 2, 3});
    std::string error;
    auto        reader = reg.open(path, &error);
    ASSERT_NE(reader, nullptr) << error;
    EXPECT_EQ(reader->format_name(), "Fake");

    // Default read_range() slices read().
    LogSeries s;
    ASSERT_TRUE(reader->read_range(0, 1.5, 3.0, s));
    EXPECT_EQ(s.time, (std::vector<double>{2.0, 3.0}));
    EXPECT_EQ(s.values, (std::vector<double>{20.0, 30.0}));
    EXPECT_FALSE(reader->read(5, s));
    EXPECT_EQ(reader->last_error(), "bad index");

    EXPECT_TRUE(reg.unregister_format("Fake"));
    EXPECT_FALSE(reg.unregister_format("Fake"));
    EXPECT_EQ(reg.detect(path), "");
    std::filesystem::remove(path);
}

TEST(LogReaderRegistry, AReaderThatThrowsFailsToOpen)
{
    class ThrowingReader final : public LogReader
    {
       public:
        explicit ThrowingReader(bool memory) : memory_(memory) {}
        std::string_view format_name() const override { return "Throwing"; }
        bool             open(const std::string&) override
        {
            if (memory_)
                throw std::bad_alloc();
            throw std::runtime_error("a decoder gave up");
        }
        const std::vector<LogField>& fields() const override { return fields_; }
        bool                         read(size_t, LogSeries&) const override { return false; }

       private:
        bool                  memory_;
        std::vector<LogField> fields_;
    };
    const std::string path = temp_path("data.throws");
    write_bytes(path, {1, 2, 3});
    for (const bool memory : {false, true})
    {
        LogReaderRegistry reg;
        reg.register_format({"Throwing", {"throws"}},
                            [memory] { return std::make_unique<ThrowingReader>(memory); });
        std::string error;
        EXPECT_EQ(reg.open(path, &error), nullptr);
        EXPECT_EQ(error,
                  memory ? "Throwing: Not enough memory to read this file"
                         : "Throwing: a decoder gave up");
    }
    std::filesystem::remove(path);
}

// ─── ULog ────────────────────────────────────────────────────────────────────

TEST(ULogLogReader, FixtureFieldsValuesAndTimestamps)
{
    LogReaderRegistry reg;
    register_builtin_log_readers(reg);
    std::string error;
    auto        reader = reg.open(fixture_ulog(), &error);
    ASSERT_NE(reader, nullptr) << error;
    EXPECT_EQ(reader->format_name(), "ULog");

    // battery_status/voltage_v, sensor_combined/gyro_rad[0..2], vehicle_attitude/q[0..3];
    // the per-message timestamp is the time axis, not a field.
    const auto& fields = reader->fields();
    ASSERT_EQ(fields.size(), 8u);
    EXPECT_EQ(fields[0].topic, "battery_status");
    EXPECT_EQ(fields[0].path, "voltage_v");
    EXPECT_EQ(fields[0].type, "float");
    EXPECT_EQ(fields[0].sample_count, 10u);
    EXPECT_FALSE(reader->find_field("battery_status", "timestamp").has_value());

    LogSeries s;
    ASSERT_TRUE(reader->read(field_index(*reader, "sensor_combined", "gyro_rad[1]"), s));
    ASSERT_EQ(s.time.size(), 10u);
    for (size_t i = 0; i < 10; ++i)
    {
        EXPECT_DOUBLE_EQ(s.time[i], 1.0 + 0.1 * static_cast<double>(i));
        EXPECT_FLOAT_EQ(s.values[i], -static_cast<float>(i));
    }

    ASSERT_TRUE(reader->read(field_index(*reader, "vehicle_attitude", "q[1]"), s));
    EXPECT_FLOAT_EQ(s.values[5], 0.05f);

    ASSERT_TRUE(
        reader->read_range(field_index(*reader, "battery_status", "voltage_v"), 1.2, 1.4, s));
    ASSERT_EQ(s.values.size(), 3u);
    EXPECT_FLOAT_EQ(s.values[0], 15.8f);
}

TEST(ULogLogReader, NestedTypesPaddingAndMultiInstance)
{
    ULogBuilder b;
    b.add_format("inner:float a;int16_t b;uint8_t[2] _padding0;");
    b.add_format("outer:uint64_t timestamp;inner[2] arr;bool ok;char[4] name;");
    b.add_subscription(0, 1, "outer");
    b.add_subscription(1, 2, "outer");

    auto row = [](float a0, int16_t b0, float a1, int16_t b1, bool ok)
    {
        std::vector<uint8_t> p;
        auto                 put = [&p](const void* v, size_t n)
        {
            const auto* c = static_cast<const uint8_t*>(v);
            p.insert(p.end(), c, c + n);
        };
        const uint8_t pad[2]  = {0, 0};
        const char    name[4] = {'a', 'b', 'c', 'd'};
        put(&a0, 4);
        put(&b0, 2);
        put(pad, 2);
        put(&a1, 4);
        put(&b1, 2);
        put(pad, 2);
        const uint8_t okb = ok ? 1 : 0;
        put(&okb, 1);
        put(name, 4);
        return p;
    };
    auto r0 = row(1.5f, 7, 2.5f, -3, true);
    auto r1 = row(9.0f, 1, 8.0f, 2, false);
    b.add_data(1, 2'000'000, r0.data(), r0.size());
    b.add_data(2, 3'000'000, r1.data(), r1.size());
    const std::string path = b.write_to_file(temp_path("nested.ulg"));

    ULogLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();

    // Two instances ("outer", "outer[1]"), each with arr[0..1].{a,b} + ok + name;
    // padding is hidden, and a char array is one text.
    ASSERT_EQ(reader.fields().size(), 12u);
    EXPECT_FALSE(reader.find_field("outer", "arr[0]._padding0").has_value());
    EXPECT_FALSE(reader.find_field("outer", "name[0]").has_value());
    EXPECT_FALSE(reader.find_number_field("outer", "name").has_value());
    LogSeries name;
    ASSERT_TRUE(reader.read(field_index(reader, "outer", "name"), name));
    EXPECT_EQ(name.names, std::vector<std::string>{"abcd"});
    EXPECT_EQ(name.values, std::vector<double>{0.0});

    LogSeries s;
    ASSERT_TRUE(reader.read(field_index(reader, "outer", "arr[1].a"), s));
    ASSERT_EQ(s.values.size(), 1u);
    EXPECT_FLOAT_EQ(s.values[0], 2.5f);
    EXPECT_DOUBLE_EQ(s.time[0], 2.0);

    ASSERT_TRUE(reader.read(field_index(reader, "outer", "arr[1].b"), s));
    EXPECT_FLOAT_EQ(s.values[0], -3.0f);
    ASSERT_TRUE(reader.read(field_index(reader, "outer", "ok"), s));
    EXPECT_FLOAT_EQ(s.values[0], 1.0f);

    ASSERT_TRUE(reader.read(field_index(reader, "outer[1]", "arr[0].a"), s));
    EXPECT_FLOAT_EQ(s.values[0], 9.0f);
    EXPECT_DOUBLE_EQ(s.time[0], 3.0);

    EXPECT_FALSE(reader.read(99, s));
    std::filesystem::remove(path);
}

// The texts of a char array: up to the first zero, each different one once.
TEST(ULogLogReader, CharArraysAreTextsWithFewValues)
{
    ULogBuilder b;
    b.add_format("st:uint64_t timestamp;char[8] mode;char[8] id;char[4] none;uint8_t n;");
    b.add_subscription(0, 1, "st");
    const char* const modes[] = {"IDLE", "RUN", "", "RUN", "IDLE"};
    for (int i = 0; i < 100; ++i)
    {
        std::vector<uint8_t> row(21, 0);
        const std::string    mode = modes[i % 5];
        const std::string    id   = "id" + std::to_string(i);
        std::copy(mode.begin(), mode.end(), row.begin());
        // What the text before left behind the zero does not count.
        if (mode == "RUN")
            row[4] = 'E';
        std::copy(id.begin(), id.end(), row.begin() + 8);
        row[20] = static_cast<uint8_t>(i);
        b.add_data(1, 1'000'000 + static_cast<uint64_t>(i) * 1000, row.data(), row.size());
    }
    const std::string path = b.write_to_file(temp_path("texts.ulg"));
    {
        ULogLogReader reader;
        ASSERT_TRUE(reader.open(path)) << reader.last_error();
        const size_t    mode  = field_index(reader, "st", "mode");
        const LogField& field = reader.fields()[mode];
        EXPECT_TRUE(field.text);
        EXPECT_EQ(field.type, "char[8]");
        EXPECT_EQ(field.sample_count, 100u);
        LogSeries s;
        ASSERT_TRUE(reader.read(mode, s));
        EXPECT_EQ(s.names, (std::vector<std::string>{"IDLE", "RUN"}));
        ASSERT_EQ(s.values.size(), 100u);
        EXPECT_EQ(s.values[1], 1.0);
        EXPECT_TRUE(std::isnan(s.values[2]));
        EXPECT_EQ(s.values[4], 0.0);
        ASSERT_TRUE(reader.read_range(mode, 1.0005, 1.0035, s));
        EXPECT_EQ(s.names.size(), 2u);
        EXPECT_EQ(s.values.size(), 3u);

        // Not in the list: too many different ones (said), and one that is always empty.
        EXPECT_FALSE(reader.find_field("st", "id"));
        EXPECT_FALSE(reader.find_field("st", "none"));
        ASSERT_EQ(reader.left_out().size(), 1u);
        EXPECT_EQ(reader.left_out()[0].path, "id");
        EXPECT_EQ(reader.left_out()[0].reason, "a text with more than 64 different values");
        EXPECT_FALSE(reader.fields()[field_index(reader, "st", "n")].text);
    }
    std::filesystem::remove(path);
}

TEST(ULogLogReader, WholeNumberTypes)
{
    for (const char* type : {"bool", "int8_t", "uint8_t", "int32_t", "uint64_t"})
        EXPECT_TRUE(is_whole_number_type(type)) << type;
    for (const char* type : {"float", "double", "char", "", "int", "point_t", "print_t"})
        EXPECT_FALSE(is_whole_number_type(type)) << type;
}

// Positions and counters have more digits than a float: 47.3977419 degrees
// would move in steps of 0.4 m, and microseconds since 1970 in steps of minutes.
// Formats that no record can have: damage, not a reason to fill the memory.
TEST(ULogLogReader, ImpossibleFormatsAreReportedAndTheRestIsRead)
{
    ULogBuilder builder;
    builder.add_format("big:uint64_t timestamp;uint8_t[2147483647] a;float v;");
    builder.add_format("wide:uint64_t timestamp;float[99999999999] a;");
    builder.add_format("self:uint64_t timestamp;self again;float v;");
    builder.add_format("nothing:");
    builder.add_format("empty:uint64_t timestamp;nothing[2147483647] a;float v;");
    builder.add_format("good:uint64_t timestamp;float[2] v;");
    const std::vector<std::string> names = {"big", "wide", "self", "empty", "good"};
    for (size_t i = 0; i < names.size(); ++i)
        builder.add_subscription(0, static_cast<uint16_t>(i), names[i]);
    const float v[2] = {1.5f, 2.5f};
    for (uint64_t t = 1; t <= 40; ++t)
        for (size_t i = 0; i < names.size(); ++i)
            builder.add_data(static_cast<uint16_t>(i),
                             t * 1000,
                             reinterpret_cast<const uint8_t*>(v),
                             sizeof(v));
    const std::string path = builder.write_to_file(temp_path("impossible.ulg"));

    ULogLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    ASSERT_EQ(reader.fields().size(), 3u);
    EXPECT_EQ(reader.fields()[0].full_name(), "empty/v");
    EXPECT_EQ(reader.fields()[2].full_name(), "good/v[1]");
    LogSeries s;
    ASSERT_TRUE(reader.read(2, s));
    ASSERT_EQ(s.values.size(), 40u);
    EXPECT_EQ(s.values[39], 2.5);
    ASSERT_EQ(reader.warnings().size(), 1u);
    EXPECT_EQ(reader.warnings()[0],
              "This log is damaged: the fields of big, self, wide are larger than a record can "
              "be");
    std::filesystem::remove(path);
}

// Each of these types holds six of the next: sized again for every field, the
// last one was sized 6^14 times.
TEST(ULogLogReader, NestedFormatsAreSizedOnce)
{
    ULogBuilder builder;
    for (int i = 0; i < 14; ++i)
    {
        std::string format = "n" + std::to_string(i) + ":uint64_t timestamp;";
        for (int f = 0; f < 6; ++f)
            format += "n" + std::to_string(i + 1) + " f" + std::to_string(f) + ";";
        builder.add_format(format);
    }
    builder.add_format("n14:float v;");
    builder.add_subscription(0, 1, "n11");
    const std::vector<uint8_t> record(1000, 0);
    builder.add_data(1, 1000, record.data(), record.size());
    const std::string path = builder.write_to_file(temp_path("nested.ulg"));

    ULogLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    EXPECT_GE(reader.fields().size(), 6u * 6u * 6u);
    std::filesystem::remove(path);
}

TEST(ULogLogReader, WideNumbersKeepEveryDigit)
{
    ULogBuilder b;
    b.add_format("gps:uint64_t timestamp;double lat;int32_t lon_e7;uint64_t time_utc_usec;");
    b.add_subscription(0, 1, "gps");
    const double   lat = 47.3977419;
    const int32_t  lon = 85455939;
    const uint64_t utc = 1'783'350'621'752'999ull;

    std::vector<uint8_t> row(8 + 4 + 8);
    std::memcpy(row.data(), &lat, 8);
    std::memcpy(row.data() + 8, &lon, 4);
    std::memcpy(row.data() + 12, &utc, 8);
    b.add_data(1, 1'000'000, row.data(), row.size());
    const std::string path = b.write_to_file(temp_path("wide_numbers.ulg"));

    ULogLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    LogSeries s;
    ASSERT_TRUE(reader.read(field_index(reader, "gps", "lat"), s));
    EXPECT_EQ(s.values.at(0), lat);
    ASSERT_TRUE(reader.read(field_index(reader, "gps", "lon_e7"), s));
    EXPECT_EQ(s.values.at(0), 85455939.0);
    ASSERT_TRUE(reader.read(field_index(reader, "gps", "time_utc_usec"), s));
    EXPECT_EQ(s.values.at(0), 1783350621752999.0);
    std::filesystem::remove(path);
}

// ─── ros2msg schema + CDR ────────────────────────────────────────────────────

TEST(Ros2Msg, ParsesSchemaWithDependencies)
{
    ros2msg::Schema schema;
    std::string     error;
    ASSERT_TRUE(schema.parse("geometry_msgs/msg/PoseStamped", POSE_SCHEMA, &error)) << error;

    const auto* root = schema.root();
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(root->name, "geometry_msgs/PoseStamped");
    ASSERT_EQ(root->fields.size(), 7u);   // constants skipped
    EXPECT_EQ(root->fields[0].msg_type, "std_msgs/Header");
    EXPECT_EQ(root->fields[2].array, ros2msg::ArrayKind::Fixed);
    EXPECT_EQ(root->fields[2].array_size, 3u);
    EXPECT_EQ(root->fields[3].array, ros2msg::ArrayKind::Sequence);
    EXPECT_EQ(root->fields[4].type, ros2msg::Primitive::String);

    const auto* pose = schema.find("geometry_msgs/msg/Pose");
    ASSERT_NE(pose, nullptr);
    EXPECT_EQ(pose->fields[0].msg_type, "geometry_msgs/Point");   // same package
    EXPECT_EQ(pose->fields[1].name, "w");                         // default value ignored
    EXPECT_NE(schema.find("Point"), nullptr);                     // short-name fallback

    EXPECT_FALSE(schema.parse("x/Y", "int32 a\n===\nNOT A HEADER\n", &error));
    EXPECT_FALSE(schema.parse("x/Y", "int32[abc] a\n", &error));
}

TEST(Ros2Msg, ConstantsNameTheValuesOfTheirField)
{
    const auto names_of = [](const char* text, const char* field)
    {
        ros2msg::Schema schema;
        std::string     error;
        EXPECT_TRUE(schema.parse("a/B", text, &error)) << error;
        std::string all;
        if (const auto* root = schema.root())
            for (const auto& f : root->fields)
                if (f.name == field)
                    for (const auto& [value, name] : f.value_names)
                        all += name + "=" + std::to_string(static_cast<int>(value)) + " ";
        return all;
    };
    // As in sensor_msgs/BatteryState: the name of the field stands in front.
    const char* battery = "uint8 POWER_SUPPLY_STATUS_UNKNOWN = 0\n"
                          "uint8 POWER_SUPPLY_STATUS_CHARGING = 1\n"
                          "uint8 POWER_SUPPLY_HEALTH_GOOD=0x1  # fine\n"
                          "uint8 power_supply_status\n"
                          "uint8 power_supply_health\n"
                          "uint8 power_supply_technology\n"
                          "float32 voltage\n";
    EXPECT_EQ(names_of(battery, "power_supply_status"), "UNKNOWN=0 CHARGING=1 ");
    EXPECT_EQ(names_of(battery, "power_supply_health"), "GOOD=1 ");
    EXPECT_EQ(names_of(battery, "power_supply_technology"), "");
    // As in diagnostic_msgs/DiagnosticStatus: the only number of their type.
    const char* diagnostic = "byte OK=0\nbyte WARN=1\nbyte ERROR=2\nbyte STALE=3\n"
                             "byte level\nstring name\n";
    EXPECT_EQ(names_of(diagnostic, "level"), "OK=0 WARN=1 ERROR=2 STALE=3 ");
    // Two of them: nobody knows whose they are.  And one alone is a limit.
    EXPECT_EQ(names_of("int8 A=-1\nint8 B=1\nint8 x\nint8 y\n", "x"), "");
    EXPECT_EQ(names_of("int8 A=-1\nint8 B=1\nint8 x\nint16 y\n", "x"), "A=-1 B=1 ");
    EXPECT_EQ(names_of("uint8 MAX=10\nuint8 x\n", "x"), "");
    EXPECT_EQ(names_of("string A=x\nfloat32 B=1.5\nfloat32 x\n", "x"), "");
    // The constants of a message are not those of the message after it.
    const std::string two =
        "int8 A=1\nint8 B=2\nint8 x\na/C c\n" + std::string(80, '=') + "\nMSG: a/C\nint8 z\n";
    EXPECT_EQ(names_of(two.c_str(), "x"), "A=1 B=2 ");
    ros2msg::Schema schema;
    ASSERT_TRUE(schema.parse("a/B", two.c_str(), nullptr));
    ASSERT_NE(schema.find("a/C"), nullptr);
    EXPECT_TRUE(schema.find("a/C")->fields[0].value_names.empty());
}

TEST(Ros2Msg, DecodesCdrLittleAndBigEndian)
{
    ros2msg::Schema schema;
    ASSERT_TRUE(schema.parse("geometry_msgs/msg/PoseStamped", POSE_SCHEMA));

    for (bool little : {true, false})
    {
        std::map<std::string, double> got;
        std::string                   error;
        auto                          msg = pose_message(3, little);
        ASSERT_TRUE(ros2msg::decode_cdr(
            schema,
            msg,
            [&](std::string_view p, double v, const ros2msg::FieldDef&)
            { got[std::string(p)] = v; },
            {},
            &error))
            << error;

        EXPECT_EQ(got.at("header.stamp.sec"), 103.0);
        EXPECT_EQ(got.at("header.stamp.nanosec"), 500.0);
        EXPECT_EQ(got.at("pose.position.x"), 3.0);
        EXPECT_EQ(got.at("pose.position.y"), 6.0);
        EXPECT_EQ(got.at("pose.position.z"), -1.0);
        EXPECT_EQ(got.at("pose.w"), 0.5);
        EXPECT_EQ(got.at("fixed[2]"), 12.0);
        EXPECT_EQ(got.at("dyn[0]"), -3.0);
        EXPECT_EQ(got.at("dyn[1]"), 9.0);
        EXPECT_EQ(got.at("blob[1]"), 1.0);
        EXPECT_EQ(got.at("flag"), 1.0);
        EXPECT_EQ(got.count("label"), 0u);   // strings are skipped
        EXPECT_EQ(got.count("header.frame_id"), 0u);
    }
}

TEST(Ros2Msg, LongArraysAreConsumedButNotReported)
{
    ros2msg::Schema schema;
    ASSERT_TRUE(schema.parse("geometry_msgs/msg/PoseStamped", POSE_SCHEMA));

    std::map<std::string, double> got;
    ros2msg::DecodeOptions        opt;
    opt.max_array_elements = 4;
    auto msg               = pose_message(1, true, 100);
    ASSERT_TRUE(ros2msg::decode_cdr(
        schema,
        msg,
        [&](std::string_view p, double v, const ros2msg::FieldDef&) { got[std::string(p)] = v; },
        opt));
    EXPECT_EQ(got.count("blob[0]"), 0u);
    EXPECT_EQ(got.at("flag"), 1.0);   // decoding continued after the skipped blob
}

TEST(Ros2Msg, RejectsTruncatedAndUnsupportedData)
{
    ros2msg::Schema schema;
    ASSERT_TRUE(schema.parse("geometry_msgs/msg/PoseStamped", POSE_SCHEMA));
    auto        msg = pose_message(1);
    std::string error;
    size_t      leaves = 0;
    auto        count  = [&](std::string_view, double, const ros2msg::FieldDef&) { ++leaves; };

    std::vector<std::byte> truncated(msg.begin(), msg.begin() + 20);
    EXPECT_FALSE(ros2msg::decode_cdr(schema, truncated, count, {}, &error));
    EXPECT_GT(leaves, 0u);   // fields before the cut were still reported

    std::vector<std::byte> xcdr2 = msg;
    xcdr2[1]                     = std::byte{0x07};
    EXPECT_FALSE(ros2msg::decode_cdr(schema, xcdr2, count, {}, &error));
    EXPECT_NE(error.find("0x0007"), std::string::npos) << error;

    ros2msg::Schema wide;
    ASSERT_TRUE(wide.parse("a/W", "int32 a\nwstring w\nint32 b\n"));
    CdrWriter w;
    w.put<int32_t>(1).put<uint32_t>(0).put<int32_t>(2);
    leaves = 0;
    EXPECT_FALSE(ros2msg::decode_cdr(wide, w.bytes(), count, {}, &error));
    EXPECT_EQ(leaves, 1u);
    EXPECT_NE(error.find("wstring"), std::string::npos);
}

// Nothing in a message bounds how many elements without a byte it can have.
TEST(Ros2Msg, TypesWithoutAByteTakeNoTime)
{
    ros2msg::Schema schema;
    std::string     text = "Empty[] e\nn0[4000000000] deep\nint32 after\n";
    const auto      type = [&](const std::string& name, const std::string& fields)
    { text += std::string(80, '=') + "\nMSG: a/" + name + "\n" + fields; };
    type("Empty", "");
    for (int i = 0; i < 25; ++i)
    {
        const std::string next = i < 24 ? "n" + std::to_string(i + 1) : "Empty";
        type("n" + std::to_string(i), next + " a\n" + next + " b\n" + next + " c\n");
    }
    ASSERT_TRUE(schema.parse("a/M", text));
    CdrWriter w;
    w.put<uint32_t>(4294967280u).put<int32_t>(7);
    std::vector<std::string> paths;
    std::string              error;
    EXPECT_TRUE(ros2msg::decode_cdr(
        schema,
        w.bytes(),
        [&](std::string_view path, double, const ros2msg::FieldDef&) { paths.emplace_back(path); },
        {},
        &error))
        << error;
    EXPECT_EQ(paths, std::vector<std::string>{"after"});
}

// ─── MCAP ────────────────────────────────────────────────────────────────────

#ifdef SPECTRA_HAS_MCAP

namespace
{

// Writes an MCAP with a json channel, a ros2msg/cdr channel and a protobuf
// channel (unsupported, must be skipped).  Log times start at a Unix epoch
// time so double-precision timestamps matter.
constexpr uint64_t T0_NS = 1'700'000'000'000'000'000ull;

std::string write_mcap_fixture(const std::string& name,
                               bool               chunked,
                               mcap::Compression  compression = mcap::Compression::None,
                               bool               summary     = true,
                               int                messages    = 5)
{
    const std::string       path = temp_path(name);
    mcap::McapWriter        writer;
    mcap::McapWriterOptions opts("spectra-test");
    opts.compression = compression;
    opts.noChunking  = !chunked;
    opts.noSummary   = !summary;
    EXPECT_TRUE(writer.open(path, opts).ok());

    mcap::Schema json_schema("Telemetry", "jsonschema", "{}");
    writer.addSchema(json_schema);
    mcap::Channel json_ch("/telemetry", "json", json_schema.id);
    writer.addChannel(json_ch);

    mcap::Schema pose_schema("geometry_msgs/msg/PoseStamped", "ros2msg", POSE_SCHEMA);
    writer.addSchema(pose_schema);
    mcap::Channel pose_ch("/pose", "cdr", pose_schema.id);
    writer.addChannel(pose_ch);

    mcap::Schema pb_schema("pkg.Msg", "protobuf", "\x01\x02");
    writer.addSchema(pb_schema);
    mcap::Channel pb_ch("/proto", "protobuf", pb_schema.id);
    writer.addChannel(pb_ch);

    for (int i = 0; i < messages; ++i)
    {
        const uint64_t t = T0_NS + static_cast<uint64_t>(i) * 100'000'000ull;   // 10 Hz

        const std::string json =
            "{\"speed\": " + std::to_string(i * 1.5) + ", \"armed\": " + (i > 2 ? "true" : "false")
            + ", \"pos\": {\"x\": " + std::to_string(i)
            + "}, \"cells\": [3.7, 3.8], \"lat\": 47.3977419, \"mode\": \"auto\"}";
        mcap::Message m;
        m.channelId   = json_ch.id;
        m.sequence    = static_cast<uint32_t>(i);
        m.logTime     = t;
        m.publishTime = t;
        m.data        = reinterpret_cast<const std::byte*>(json.data());
        m.dataSize    = json.size();
        EXPECT_TRUE(writer.write(m).ok());

        auto cdr      = pose_message(i);
        m.channelId   = pose_ch.id;
        m.logTime     = t + 50'000'000ull;
        m.publishTime = m.logTime;
        m.data        = cdr.data();
        m.dataSize    = cdr.size();
        EXPECT_TRUE(writer.write(m).ok());

        const char pb[] = {0x08, 0x01};
        m.channelId     = pb_ch.id;
        m.data          = reinterpret_cast<const std::byte*>(pb);
        m.dataSize      = sizeof(pb);
        EXPECT_TRUE(writer.write(m).ok());
    }
    writer.close();
    return path;
}

}   // namespace

class McapLogReaderTest : public ::testing::TestWithParam<bool>
{
};

TEST_P(McapLogReaderTest, JsonAndRos2CdrChannels)
{
    const std::string path =
        write_mcap_fixture(GetParam() ? "chunked.mcap" : "unchunked.mcap", GetParam());

    LogReaderRegistry reg;
    register_builtin_log_readers(reg);
    EXPECT_EQ(reg.detect(path), "MCAP");
    std::string error;
    auto        reader = reg.open(path, &error);
    ASSERT_NE(reader, nullptr) << error;

    // Topics sorted: /pose, /telemetry; /proto skipped with a warning.
    const auto& fields = reader->fields();
    ASSERT_FALSE(fields.empty());
    EXPECT_EQ(fields.front().topic, "/pose");
    EXPECT_FALSE(reader->find_field("/proto", "").has_value());
    ASSERT_EQ(reader->warnings().size(), 1u);
    EXPECT_NE(reader->warnings()[0].find("/proto"), std::string::npos);

    // JSON: numbers, bools, nested objects, arrays and texts.
    LogSeries s;
    ASSERT_TRUE(reader->read(field_index(*reader, "/telemetry", "speed"), s));
    ASSERT_EQ(s.values.size(), 5u);
    EXPECT_FLOAT_EQ(s.values[4], 6.0f);
    EXPECT_DOUBLE_EQ(s.time[0], 1.7e9);
    EXPECT_NEAR(s.time[4] - s.time[0], 0.4, 1e-6);   // double keeps sub-ms precision

    ASSERT_TRUE(reader->read(field_index(*reader, "/telemetry", "armed"), s));
    EXPECT_EQ(s.values, (std::vector<double>{0, 0, 0, 1, 1}));
    ASSERT_TRUE(reader->read(field_index(*reader, "/telemetry", "pos.x"), s));
    EXPECT_FLOAT_EQ(s.values[3], 3.0f);
    ASSERT_TRUE(reader->read(field_index(*reader, "/telemetry", "cells[1]"), s));
    EXPECT_FLOAT_EQ(s.values[0], 3.8f);
    ASSERT_TRUE(reader->read(field_index(*reader, "/telemetry", "lat"), s));
    EXPECT_EQ(s.values[0], 47.3977419);
    const size_t mode = field_index(*reader, "/telemetry", "mode");
    EXPECT_TRUE(fields[mode].text);
    ASSERT_TRUE(reader->read(mode, s));
    EXPECT_EQ(s.names, std::vector<std::string>{"auto"});
    EXPECT_EQ(s.values, std::vector<double>(5, 0.0));

    // ros2msg/CDR.
    const size_t px = field_index(*reader, "/pose", "pose.position.x");
    EXPECT_EQ(fields[px].type, "float64");
    EXPECT_EQ(fields[px].sample_count, 5u);
    ASSERT_TRUE(reader->read(px, s));
    EXPECT_FLOAT_EQ(s.values[2], 2.0f);
    EXPECT_NEAR(s.time[0] - 1.7e9, 0.05, 1e-6);
    ASSERT_TRUE(reader->read(field_index(*reader, "/pose", "dyn[1]"), s));
    EXPECT_FLOAT_EQ(s.values[4], 12.0f);
    EXPECT_EQ(fields[field_index(*reader, "/pose", "header.stamp.sec")].type, "int32");
    ASSERT_TRUE(reader->read(field_index(*reader, "/pose", "header.frame_id"), s));
    EXPECT_EQ(s.names, std::vector<std::string>{"map"});

    std::filesystem::remove(path);
}

INSTANTIATE_TEST_SUITE_P(Chunking, McapLogReaderTest, ::testing::Values(false, true));

// Compressed chunks (what `ros2 bag record` and the Foxglove tools write by
// default) read like uncompressed ones when the build has the codec.
void expect_compressed_fixture_reads(mcap::Compression compression, const char* name)
{
    const std::string path = write_mcap_fixture(name, true, compression);
    McapLogReader     reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    LogSeries s;
    ASSERT_TRUE(reader.read(field_index(reader, "/telemetry", "speed"), s));
    ASSERT_EQ(s.values.size(), 5u);
    EXPECT_FLOAT_EQ(s.values[4], 6.0f);
    for (const auto& w : reader.warnings())
        EXPECT_EQ(w.find("compression"), std::string::npos) << w;
    std::filesystem::remove(path);
}

    #ifdef SPECTRA_MCAP_HAS_ZSTD
TEST(McapLogReader, ReadsZstdChunks)
{
    expect_compressed_fixture_reads(mcap::Compression::Zstd, "zstd.mcap");
}
    #endif

    #ifdef SPECTRA_MCAP_HAS_LZ4
TEST(McapLogReader, ReadsLz4Chunks)
{
    expect_compressed_fixture_reads(mcap::Compression::Lz4, "lz4.mcap");
}
    #endif

// What a recorder leaves that was stopped hard: no summary at the end.
TEST(McapLogReader, AFileWithoutASummaryReadsTheSame)
{
    for (bool chunked : {false, true})
    {
        const auto path =
            write_mcap_fixture("no_summary.mcap", chunked, mcap::Compression::None, false);
        const auto full = write_mcap_fixture("summary.mcap", chunked);

        McapLogReader reader;
        McapLogReader expected;
        ASSERT_TRUE(reader.open(path)) << reader.last_error();
        ASSERT_TRUE(expected.open(full)) << expected.last_error();

        EXPECT_EQ(reader.warnings(), expected.warnings()) << "chunked " << chunked;
        ASSERT_EQ(reader.fields().size(), expected.fields().size());
        for (size_t i = 0; i < reader.fields().size(); ++i)
        {
            LogSeries got;
            LogSeries want;
            ASSERT_TRUE(reader.read(i, got));
            ASSERT_TRUE(expected.read(i, want));
            EXPECT_EQ(reader.fields()[i].path, expected.fields()[i].path);
            EXPECT_EQ(got.time, want.time);
            EXPECT_EQ(got.values, want.values);
        }
        std::filesystem::remove(path);
        std::filesystem::remove(full);
    }
}

TEST(McapLogReader, ReportsHowFarItIsWithoutASummary)
{
    for (bool summary : {false, true})
    {
        const auto path =
            write_mcap_fixture("progress.mcap", false, mcap::Compression::None, summary, 2000);
        std::atomic<uint64_t> read{0};
        McapLogReader         reader;
        reader.set_load_hooks({.bytes_read = &read, .cancel = nullptr});
        ASSERT_TRUE(reader.open(path)) << reader.last_error();
        const auto size = std::filesystem::file_size(path);
        EXPECT_GT(read.load(), size / 2) << "summary " << summary;
        EXPECT_LE(read.load(), size) << "summary " << summary;
        std::filesystem::remove(path);
    }
}

// The times are kept once per topic: a field that some messages lack, or that
// occurs twice in one, must still get the times of its own messages.
TEST(McapLogReader, ColumnsRememberTheirMessages)
{
    McapLogReader::Column every;
    for (uint32_t m = 3; m < 6; ++m)
        every.append(m, m * 0.5);
    ASSERT_EQ(every.size(), 3u);
    EXPECT_EQ(every.message(0), 3u);
    EXPECT_EQ(every.message(2), 5u);
    EXPECT_EQ(every.value(2), 2.5);

    McapLogReader::Column some;
    some.append(0, 1.5);
    some.append(1, 0.1);   // no float: all values become doubles
    some.append(4, 1783350621752999.0);
    some.append(4, std::numeric_limits<double>::quiet_NaN());
    some.append(5, 2.0);
    ASSERT_EQ(some.size(), 5u);
    const uint32_t messages[] = {0, 1, 4, 4, 5};
    for (size_t i = 0; i < 5; ++i)
        EXPECT_EQ(some.message(i), messages[i]) << i;
    EXPECT_EQ(some.value(0), 1.5);
    EXPECT_EQ(some.value(1), 0.1);
    EXPECT_EQ(some.value(2), 1783350621752999.0);
    EXPECT_TRUE(std::isnan(some.value(3)));
    EXPECT_EQ(some.value(4), 2.0);
}

// Arrays too long to list were left out without a word.
TEST(McapLogReader, NamesTheArraysItLeavesOut)
{
    const std::string      path = write_mcap_fixture("long_arrays.mcap", true);
    McapLogReader::Options options;
    options.max_array_elements = 1;
    McapLogReader reader(options);
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    std::vector<std::string> names;
    for (const auto& f : reader.left_out())
        names.push_back(f.topic + " " + f.path + ": " + f.reason);
    EXPECT_EQ(std::count(names.begin(),
                         names.end(),
                         "/telemetry cells: an array of 2 values; those with more than 1 are not "
                         "listed"),
              1);
    EXPECT_EQ(std::count_if(names.begin(),
                            names.end(),
                            [](const std::string& n) { return n.rfind("/pose fixed: ", 0) == 0; }),
              1);
    EXPECT_EQ(reader.warnings().size(), 1u) << "only the topic that cannot be read";
    std::filesystem::remove(path);
}

// What a power loss leaves: the file ends inside a record.
TEST(McapLogReader, ACutRecordingSaysHowFarItWasRead)
{
    const std::string path =
        write_mcap_fixture("cut.mcap", false, mcap::Compression::None, true, 2000);
    const auto size = std::filesystem::file_size(path);
    std::filesystem::resize_file(path, size * 4 / 5);
    McapLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    LogSeries s;
    ASSERT_TRUE(reader.read(field_index(reader, "/telemetry", "speed"), s));
    ASSERT_LT(s.time.size(), 2000u);
    const double read = s.time.back() - s.time.front();
    ASSERT_GT(read, 100.0);
    ASSERT_EQ(reader.warnings().size(), 2u);   // and the topic that cannot be read
    const std::string& cut   = reader.warnings()[0];
    const std::string  until = "The recording is incomplete: it was read up to ";
    ASSERT_EQ(cut.rfind(until, 0), 0u) << cut;
    EXPECT_NEAR(std::stod(cut.substr(until.size())), read, 0.2) << cut;

    std::filesystem::resize_file(path, 200);
    EXPECT_FALSE(reader.open(path));
    EXPECT_EQ(reader.last_error(), "The file was cut off before its first message");
    std::filesystem::remove(path);
}

namespace
{
struct JsonMessage
{
    int         channel = 0;
    double      time    = 0.0;
    std::string text;
};

// One JSON channel per topic; `schemas` gives each the text of its schema.
std::string write_json_mcap(const std::string&              name,
                            const std::vector<std::string>& topics,
                            const std::vector<std::string>& schemas,
                            const std::vector<JsonMessage>& messages)
{
    const std::string       path = temp_path(name);
    mcap::McapWriter        writer;
    mcap::McapWriterOptions opts("spectra-test");
    opts.compression = mcap::Compression::None;
    EXPECT_TRUE(writer.open(path, opts).ok());
    std::vector<mcap::ChannelId> ids;
    for (size_t i = 0; i < topics.size(); ++i)
    {
        mcap::Schema schema("Value", "jsonschema", schemas[i]);
        writer.addSchema(schema);
        mcap::Channel channel(topics[i], "json", schema.id);
        writer.addChannel(channel);
        ids.push_back(channel.id);
    }
    for (const JsonMessage& message : messages)
    {
        mcap::Message m;
        m.channelId   = ids[static_cast<size_t>(message.channel)];
        m.logTime     = static_cast<uint64_t>(message.time * 1e9);
        m.publishTime = m.logTime;
        m.data        = reinterpret_cast<const std::byte*>(message.text.data());
        m.dataSize    = message.text.size();
        EXPECT_TRUE(writer.write(m).ok());
    }
    writer.close();
    return path;
}
}   // namespace

TEST(McapLogReader, ADeeplyNestedMessageIsSkipped)
{
    constexpr size_t  DEPTH = 200'000;
    const std::string deep =
        R"({"v": 1, "z": )" + std::string(DEPTH, '[') + "2" + std::string(DEPTH, ']') + "}";
    const std::string path =
        write_json_mcap("deep.mcap", {"/a"}, {"{}"}, {{0, 1.0, deep}, {0, 2.0, R"({"v": 3})"}});
    McapLogReader reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    ASSERT_EQ(reader.fields().size(), 1u);
    EXPECT_EQ(reader.fields()[0].sample_count, 2u);
    ASSERT_EQ(reader.warnings().size(), 1u);
    EXPECT_EQ(reader.warnings()[0],
              "/a: 1 message(s) could not be fully decoded (nested too deeply)");
    std::filesystem::remove(path);
}

// Every publisher of a topic can have a channel of its own.
TEST(McapLogReader, ChannelsOfOneTopicAreOneListOfFieldsOrNamedApart)
{
    const auto        value = [](double v) { return "{\"v\": " + std::to_string(v) + "}"; };
    const std::string path  = write_json_mcap("same_topic.mcap",
                                              {"/a", "/a", "/a", "/b"},
                                              {"{}", "{}", R"({"other": 1})", "{}"},
                                              {{0, 1.0, value(0)},
                                               {2, 1.0, value(100)},
                                               {1, 3.0, value(2)},
                                               {0, 2.0, value(1)},
                                               {3, 2.0, value(7)},
                                               {2, 2.0, value(101)}});
    McapLogReader     reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    ASSERT_EQ(reader.fields().size(), 3u);
    EXPECT_EQ(reader.fields()[0].full_name(), "/a/v");
    EXPECT_EQ(reader.fields()[1].full_name(), "/a (2)/v");
    EXPECT_EQ(reader.fields()[2].full_name(), "/b/v");
    LogSeries s;
    ASSERT_TRUE(reader.read(0, s));
    EXPECT_EQ(s.time, (std::vector<double>{1, 2, 3}));
    EXPECT_EQ(s.values, (std::vector<double>{0, 1, 2}));
    ASSERT_TRUE(reader.read(1, s));
    EXPECT_EQ(s.values, (std::vector<double>{100, 101}));
    std::filesystem::remove(path);
}

// Fields that come and go, in any order.
TEST(McapLogReader, FieldsInAnotherOrderKeepTheirValues)
{
    const std::string path = write_json_mcap("orders.mcap",
                                             {"/a"},
                                             {"{}"},
                                             {{0, 1.0, R"({"b": 1, "c": 10})"},
                                              {0, 2.0, R"({"a": 5, "c": 11})"},
                                              {0, 3.0, R"({"a": 6, "b": 2, "c": 12})"},
                                              {0, 4.0, R"({"c": 13})"}});
    McapLogReader     reader;
    ASSERT_TRUE(reader.open(path)) << reader.last_error();
    const auto values = [&](const char* name)
    {
        LogSeries s;
        EXPECT_TRUE(reader.read(field_index(reader, "/a", name), s));
        return s;
    };
    EXPECT_EQ(values("a").values, (std::vector<double>{5, 6}));
    EXPECT_EQ(values("a").time, (std::vector<double>{2, 3}));
    EXPECT_EQ(values("b").values, (std::vector<double>{1, 2}));
    EXPECT_EQ(values("b").time, (std::vector<double>{1, 3}));
    EXPECT_EQ(values("c").values, (std::vector<double>{10, 11, 12, 13}));
    std::filesystem::remove(path);
}

TEST(McapLogReader, StringsWithFewValuesAreStates)
{
    std::vector<JsonMessage> messages;
    for (int i = 0; i < 100; ++i)
    {
        const std::string state = i % 10 == 9 ? "" : i % 10 < 5 ? "OK" : "FAULT";
        messages.push_back({0,
                            1.0 + i,
                            R"({"state": ")" + state + R"(", "id": "n)" + std::to_string(i)
                                + R"(", "names": ["a", "b"], "mixed": )"
                                + (i % 2 == 0 ? std::to_string(i) : R"("n/a")") + "}"});
    }
    const std::string path = write_json_mcap("states.mcap", {"/a"}, {"{}"}, messages);
    {
        McapLogReader reader;
        ASSERT_TRUE(reader.open(path)) << reader.last_error();
        LogSeries    s;
        const size_t state = field_index(reader, "/a", "state");
        EXPECT_TRUE(reader.fields()[state].text);
        ASSERT_TRUE(reader.read(state, s));
        EXPECT_EQ(s.names, (std::vector<std::string>{"OK", "FAULT"}));
        ASSERT_EQ(s.values.size(), 100u);
        EXPECT_EQ(s.values[4], 0.0);
        EXPECT_EQ(s.values[5], 1.0);
        EXPECT_TRUE(std::isnan(s.values[9]));
        ASSERT_TRUE(reader.read_range(state, 3.0, 8.0, s));
        EXPECT_EQ(s.names.size(), 2u);

        // Numbers win over a text now and then.
        const size_t mixed = field_index(reader, "/a", "mixed");
        EXPECT_FALSE(reader.fields()[mixed].text);
        ASSERT_TRUE(reader.read(mixed, s));
        EXPECT_EQ(s.values.size(), 50u);
        EXPECT_TRUE(s.names.empty());

        // A name for every message is no state, a list of names neither.
        EXPECT_EQ(reader.fields().size(), 2u);
        ASSERT_EQ(reader.left_out().size(), 1u);
        EXPECT_EQ(reader.left_out()[0].path, "id");
        EXPECT_EQ(reader.left_out()[0].reason, "a text with more than 64 different values");
    }
    std::filesystem::remove(path);
}

// The library allocates the size a chunk says it unpacks to.
TEST(McapLogReader, AChunkOfAnImpossibleSizeIsRefused)
{
    std::vector<mcap::Compression> kinds = {mcap::Compression::None};
    #ifndef MCAP_COMPRESSION_NO_LZ4
    kinds.push_back(mcap::Compression::Lz4);
    #endif
    #ifndef MCAP_COMPRESSION_NO_ZSTD
    kinds.push_back(mcap::Compression::Zstd);
    #endif
    for (const auto kind : kinds)
    {
        for (const bool summary : {true, false})
        {
            const std::string path = write_mcap_fixture("bad_chunk.mcap", true, kind, summary);
            std::string       bytes;
            {
                std::ifstream in(path, std::ios::binary);
                bytes.assign(std::istreambuf_iterator<char>(in), {});
            }
            // Records: a byte for the type, eight for the length, the content.
            size_t at = 8;
            while (at < bytes.size() && bytes[at] != 6)
            {
                uint64_t length = 0;
                std::memcpy(&length, bytes.data() + at + 1, sizeof(length));
                at += 1 + 8 + static_cast<size_t>(length);
            }
            ASSERT_LT(at, bytes.size());
            for (const uint64_t size : {uint64_t{2} << 30, uint64_t{1} << 40, ~uint64_t{0}})
            {
                std::memcpy(bytes.data() + at + 9 + 16, &size, sizeof(size));
                write_bytes(path, {bytes.begin(), bytes.end()});
                LogReaderRegistry reg;
                register_builtin_log_readers(reg);
                std::string error;
                EXPECT_EQ(reg.open(path, &error), nullptr);
                EXPECT_EQ(error, "MCAP: A chunk of this file is damaged");
            }
            std::filesystem::remove(path);
        }
    }
}

TEST(McapLogReader, RejectsNonMcapFiles)
{
    const std::string path = temp_path("fake.mcap");
    write_bytes(path, {'n', 'o', 'p', 'e'});
    McapLogReader reader;
    EXPECT_FALSE(reader.open(path));
    EXPECT_FALSE(reader.last_error().empty());
    std::filesystem::remove(path);
}

#endif   // SPECTRA_HAS_MCAP
