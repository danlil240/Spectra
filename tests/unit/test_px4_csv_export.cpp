// Unit tests for the headless CSV export of spectra-px4 (--export-csv), its
// command-line parsing and the one-call spectrum helpers.

#ifndef _USE_MATH_DEFINES
    #define _USE_MATH_DEFINES
#endif
#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/logs/px4_spectrum.hpp"
#include "adapters/px4/px4_launch.hpp"

#include "io/logs/ulog_log_reader.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

using namespace spectra::px4;

namespace
{

class ULogBuilder
{
   public:
    ULogBuilder()
    {
        static constexpr uint8_t magic[] = {0x55, 0x4C, 0x6F, 0x67, 0x01, 0x12, 0x35};
        buf_.insert(buf_.end(), std::begin(magic), std::end(magic));
        buf_.push_back(1);
        append(uint64_t{1000});
    }

    void add_format(const std::string& content)
    {
        add_message('F', reinterpret_cast<const uint8_t*>(content.data()), content.size());
    }

    void add_subscription(uint8_t multi_id, uint16_t msg_id, const std::string& name)
    {
        std::vector<uint8_t> payload;
        payload.push_back(multi_id);
        const auto* id = reinterpret_cast<const uint8_t*>(&msg_id);
        payload.insert(payload.end(), id, id + 2);
        payload.insert(payload.end(), name.begin(), name.end());
        add_message('A', payload.data(), payload.size());
    }

    // A row of any packed fields.
    template <class T>
    void add_row(uint16_t msg_id, uint64_t timestamp, const T& fields)
    {
        std::vector<uint8_t> payload(10 + sizeof(T));
        std::memcpy(payload.data(), &msg_id, 2);
        std::memcpy(payload.data() + 2, &timestamp, 8);
        std::memcpy(payload.data() + 10, &fields, sizeof(T));
        add_message('D', payload.data(), payload.size());
    }

    void add_data(uint16_t msg_id, uint64_t timestamp, std::vector<float> values)
    {
        std::vector<uint8_t> payload;
        const auto*          id = reinterpret_cast<const uint8_t*>(&msg_id);
        payload.insert(payload.end(), id, id + 2);
        const auto* ts = reinterpret_cast<const uint8_t*>(&timestamp);
        payload.insert(payload.end(), ts, ts + 8);
        for (float v : values)
        {
            const auto* b = reinterpret_cast<const uint8_t*>(&v);
            payload.insert(payload.end(), b, b + 4);
        }
        add_message('D', payload.data(), payload.size());
    }

    std::string write(const std::string& name) const
    {
        const std::string path =
            (std::filesystem::temp_directory_path() / ("spectra_px4_csv_" + name + ".ulg"))
                .string();
        std::ofstream ofs(path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(buf_.data()),
                  static_cast<std::streamsize>(buf_.size()));
        return path;
    }

   private:
    template <class T>
    void append(T value)
    {
        uint8_t bytes[sizeof(T)];
        std::memcpy(bytes, &value, sizeof(T));
        buf_.insert(buf_.end(), bytes, bytes + sizeof(T));
    }

    void add_message(uint8_t type, const uint8_t* payload, size_t len)
    {
        const uint16_t n = static_cast<uint16_t>(len);
        append(n);
        buf_.push_back(type);
        buf_.insert(buf_.end(), payload, payload + len);
    }

    std::vector<uint8_t> buf_;
};

// vehicle_attitude at 1.0 .. 1.3 s, sensor_x at 1.05, 1.1, 1.25 s; the log
// starts at 1.0 s.
std::string write_two_topic_log(const std::string& name)
{
    ULogBuilder b;
    b.add_format("vehicle_attitude:uint64_t timestamp;float roll;float pitch");
    b.add_format("sensor_x:uint64_t timestamp;float v");
    b.add_subscription(0, 1, "vehicle_attitude");
    b.add_subscription(0, 2, "sensor_x");
    b.add_data(1, 1000000, {0.0f, 10.0f});
    b.add_data(2, 1050000, {100.0f});
    b.add_data(1, 1100000, {1.0f, 11.0f});
    b.add_data(2, 1100000, {101.0f});
    b.add_data(1, 1200000, {2.0f, 12.0f});
    b.add_data(2, 1250000, {102.0f});
    b.add_data(1, 1300000, {3.0f, 13.0f});
    return b.write(name);
}

struct Export
{
    bool        ok{false};
    std::string csv;
    std::string error;
    size_t      rows{0};
};

Export run_export(const std::string& path, const Px4CsvExportOptions& opts, bool boot_time = false)
{
    Export                       e;
    spectra::logs::ULogLogReader reader;
    if (!reader.open(path))
    {
        e.error = "open failed: " + reader.last_error();
        return e;
    }
    std::ostringstream out;
    Px4CsvExportStats  stats;
    const double       origin = boot_time ? 0.0 : reader.ulog().metadata().start_time_sec();
    e.ok                      = px4_export_csv(reader, opts, origin, out, stats, e.error);
    e.csv                     = out.str();
    e.rows                    = stats.rows;
    return e;
}

std::string slurp(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

Px4AppConfig parse(std::vector<std::string> args, std::string& err)
{
    args.insert(args.begin(), "spectra-px4");
    std::vector<char*> argv;
    for (auto& a : args)
        argv.push_back(a.data());
    return parse_px4_args(static_cast<int>(argv.size()), argv.data(), err);
}

}   // namespace

TEST(Px4CsvExport, UnionOfTimestampsLeavesGapsEmpty)
{
    const std::string   path = write_two_topic_log("union");
    Px4CsvExportOptions opts;
    opts.columns = {"vehicle_attitude.roll", "sensor_x.v"};

    const Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv,
              "time_s,vehicle_attitude.roll,sensor_x.v\n"
              "0.000000,0,\n"
              "0.050000,,100\n"
              "0.100000,1,101\n"
              "0.200000,2,\n"
              "0.250000,,102\n"
              "0.300000,3,\n");
    EXPECT_EQ(e.rows, 6u);
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, DerivedSignalsExportLikeLoggedFields)
{
    ULogBuilder b;
    b.add_format("vehicle_attitude:uint64_t timestamp;float[4] q");
    b.add_subscription(0, 1, "vehicle_attitude");
    const float h = 0.70710678f;   // 90 degrees of yaw
    b.add_data(1, 1000000, {1.0f, 0.0f, 0.0f, 0.0f});
    b.add_data(1, 1100000, {h, 0.0f, 0.0f, h});
    const std::string path = b.write("derived");

    Px4CsvExportOptions opts;
    opts.columns   = {"vehicle_attitude.yaw_deg"};
    const Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.rows, 2u);

    std::istringstream lines(e.csv);
    std::string        header, first, second;
    std::getline(lines, header);
    std::getline(lines, first);
    std::getline(lines, second);
    EXPECT_EQ(header, "time_s,vehicle_attitude.yaw_deg");
    EXPECT_NEAR(std::stod(first.substr(first.find(',') + 1)), 0.0, 1e-3);
    EXPECT_NEAR(std::stod(second.substr(second.find(',') + 1)), 90.0, 1e-3);

    // A derived signal whose inputs are not logged is still an unknown field.
    opts.columns         = {"vehicle_attitude.roll_error_deg"};
    const Export missing = run_export(path, opts);
    EXPECT_FALSE(missing.ok);
    EXPECT_NE(missing.error.find("roll_error_deg"), std::string::npos) << missing.error;
    std::filesystem::remove(path);
}

// A degree in a float has steps of a metre, a microsecond clock steps of minutes.
TEST(Px4CsvExport, DoublesAndLargeIntegersKeepEveryDigit)
{
    struct Row
    {
        double  lat;
        int64_t utc_us;
        int32_t raw;
        float   eph;
    };
    static_assert(sizeof(Row) == 24);
    ULogBuilder b;
    b.add_format("fix:uint64_t timestamp;double lat;int64_t utc_us;int32_t raw;float eph");
    b.add_subscription(0, 1, "fix");
    b.add_row(1, 1000000, Row{12.3456789012, 1700000000123456, 123456789, 0.1f});
    b.add_row(1, 1200000, Row{12.3456789013, 1700000000323456, -1234567936, 1.25f});
    const std::string path = b.write("digits");

    Px4CsvExportOptions opts;
    opts.columns   = {"fix.lat", "fix.utc_us", "fix.raw", "fix.eph"};
    const Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv,
              "time_s,fix.lat,fix.utc_us,fix.raw,fix.eph\n"
              "0.000000,12.3456789012,1700000000123456,123456789,0.1\n"
              "0.200000,12.3456789013,1700000000323456,-1234567936,1.25\n");
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, FieldsOfOneTopicShareRows)
{
    const std::string   path = write_two_topic_log("one_topic");
    Px4CsvExportOptions opts;
    opts.columns = {"vehicle_attitude.pitch", "vehicle_attitude.roll"};

    const Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv,
              "time_s,vehicle_attitude.pitch,vehicle_attitude.roll\n"
              "0.000000,10,0\n"
              "0.100000,11,1\n"
              "0.200000,12,2\n"
              "0.300000,13,3\n");
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, ResampleHoldsTheLastSample)
{
    const std::string   path = write_two_topic_log("resample");
    Px4CsvExportOptions opts;
    opts.columns     = {"vehicle_attitude.roll", "sensor_x.v"};
    opts.resample_hz = 10.0;

    const Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    // sensor_x has no sample before 0.05 s: its first cell stays empty.
    EXPECT_EQ(e.csv,
              "time_s,vehicle_attitude.roll,sensor_x.v\n"
              "0.000000,0,\n"
              "0.100000,1,101\n"
              "0.200000,2,101\n"
              "0.300000,3,102\n");
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, TimeRangeBoundsTheRows)
{
    const std::string   path = write_two_topic_log("range");
    Px4CsvExportOptions opts;
    opts.columns = {"vehicle_attitude.roll", "sensor_x.v"};
    opts.t0_s    = 0.1;
    opts.t1_s    = 0.25;

    Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv,
              "time_s,vehicle_attitude.roll,sensor_x.v\n"
              "0.100000,1,101\n"
              "0.200000,2,\n"
              "0.250000,,102\n");

    // Resampled: the grid starts at t0 and holds the sample logged before it.
    opts.resample_hz = 20.0;
    e                = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv,
              "time_s,vehicle_attitude.roll,sensor_x.v\n"
              "0.100000,1,101\n"
              "0.150000,1,101\n"
              "0.200000,2,101\n"
              "0.250000,2,102\n");

    // A range with no samples is an error, not an empty file.
    opts         = {};
    opts.columns = {"vehicle_attitude.roll"};
    opts.t0_s    = 5.0;
    opts.t1_s    = 6.0;
    e            = run_export(path, opts);
    EXPECT_FALSE(e.ok);
    EXPECT_NE(e.error.find("no samples"), std::string::npos) << e.error;
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, BootTimeKeepsTheLoggedClock)
{
    const std::string   path = write_two_topic_log("boot");
    Px4CsvExportOptions opts;
    opts.columns = {"sensor_x.v"};

    const Export e = run_export(path, opts, true);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv.substr(0, e.csv.find('\n', e.csv.find('\n') + 1)),
              "time_s,sensor_x.v\n1.050000,100");
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, UnknownFieldsAreReportedWithHints)
{
    const std::string   path = write_two_topic_log("unknown");
    Px4CsvExportOptions opts;

    opts.columns = {"vehicle_attitude.yaw"};
    Export e     = run_export(path, opts);
    EXPECT_FALSE(e.ok);
    EXPECT_NE(e.error.find("yaw"), std::string::npos) << e.error;
    EXPECT_NE(e.error.find("roll"), std::string::npos) << e.error;   // lists the real fields

    opts.columns = {"vehicle_att.roll"};
    e            = run_export(path, opts);
    EXPECT_FALSE(e.ok);
    EXPECT_NE(e.error.find("vehicle_attitude"), std::string::npos) << e.error;

    opts.columns = {"roll"};
    e            = run_export(path, opts);
    EXPECT_FALSE(e.ok);
    EXPECT_NE(e.error.find("topic.field"), std::string::npos) << e.error;

    opts.columns = {};
    EXPECT_FALSE(run_export(path, opts).ok);

    opts.columns     = {"sensor_x.v"};
    opts.resample_hz = -1.0;
    EXPECT_FALSE(run_export(path, opts).ok);
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, SecondInstanceIsAddressedByIndex)
{
    ULogBuilder b;
    b.add_format("sensor_x:uint64_t timestamp;float v");
    b.add_subscription(0, 1, "sensor_x");
    b.add_subscription(1, 2, "sensor_x");
    b.add_data(1, 1000000, {1.0f});
    b.add_data(2, 1000000, {2.0f});
    const std::string path = b.write("multi");

    Px4CsvExportOptions opts;
    opts.columns   = {"sensor_x.v", "sensor_x[1].v", "sensor_x/1.v"};
    const Export e = run_export(path, opts);
    ASSERT_TRUE(e.ok) << e.error;
    EXPECT_EQ(e.csv,
              "time_s,sensor_x.v,sensor_x[1].v,sensor_x/1.v\n"
              "0.000000,1,2,2\n");
    std::filesystem::remove(path);
}

TEST(Px4CsvExport, FileExportWritesAndFailureLeavesNoFile)
{
    const std::string ulog = write_two_topic_log("file");
    const std::string csv =
        (std::filesystem::temp_directory_path() / "spectra_px4_csv_file_out.csv").string();
    std::filesystem::remove(csv);

    Px4CsvExportOptions opts;
    opts.columns = {"vehicle_attitude.roll"};
    std::ostringstream err;
    EXPECT_EQ(px4_export_csv_file(ulog, csv, opts, err), 0) << err.str();
    EXPECT_EQ(slurp(csv).substr(0, 29), "time_s,vehicle_attitude.roll\n");

    std::filesystem::remove(csv);
    opts.columns = {"vehicle_attitude.nope"};
    std::ostringstream err2;
    EXPECT_NE(px4_export_csv_file(ulog, csv, opts, err2), 0);
    EXPECT_FALSE(err2.str().empty());
    EXPECT_FALSE(std::filesystem::exists(csv));

    std::ostringstream err3;
    EXPECT_NE(px4_export_csv_file("/no/such/log.ulg", csv, opts, err3), 0);
    EXPECT_NE(err3.str().find("cannot open"), std::string::npos) << err3.str();
    std::filesystem::remove(ulog);
}

TEST(Px4CsvExportArgs, ParsesTheExportOptions)
{
    std::string err;
    const auto  cfg = parse({"--export-csv",
                             "out.csv",
                             "--topics",
                             "vehicle_attitude.roll",
                             "sensor_gps[1].lat",
                             "--t0",
                             "1.5",
                             "--t1",
                             "20",
                             "--resample",
                             "50",
                             "flight.ulg"},
                           err);
    EXPECT_TRUE(err.empty()) << err;
    EXPECT_EQ(cfg.export_csv_path, "out.csv");
    EXPECT_EQ(cfg.ulog_file, "flight.ulg");
    ASSERT_EQ(cfg.export_csv.columns.size(), 2u);
    EXPECT_EQ(cfg.export_csv.columns[0], "vehicle_attitude.roll");
    EXPECT_EQ(cfg.export_csv.columns[1], "sensor_gps[1].lat");
    ASSERT_TRUE(cfg.export_csv.t0_s.has_value());
    EXPECT_DOUBLE_EQ(*cfg.export_csv.t0_s, 1.5);
    EXPECT_DOUBLE_EQ(*cfg.export_csv.t1_s, 20.0);
    EXPECT_DOUBLE_EQ(cfg.export_csv.resample_hz, 50.0);
    EXPECT_FALSE(cfg.export_csv.boot_time);

    // The log may come first, --ulog works too, and --topics stops at the next option.
    const auto cfg2 =
        parse({"--topics", "a.b", "--ulog", "x.ulg", "--export-csv", "o.csv", "--boot-time"}, err);
    EXPECT_TRUE(err.empty()) << err;
    EXPECT_EQ(cfg2.ulog_file, "x.ulg");
    EXPECT_EQ(cfg2.export_csv.columns, std::vector<std::string>{"a.b"});
    EXPECT_TRUE(cfg2.export_csv.boot_time);

    // Without --export-csv the app starts as before.
    const auto plain = parse({"flight.ulg"}, err);
    EXPECT_TRUE(err.empty());
    EXPECT_TRUE(plain.export_csv_path.empty());
}

TEST(Px4CsvExportArgs, RejectsIncompleteOrInvalidRequests)
{
    auto fails = [](std::vector<std::string> args, const std::string& needle)
    {
        std::string err;
        parse(std::move(args), err);
        EXPECT_FALSE(err.empty()) << "expected an error mentioning: " << needle;
        EXPECT_NE(err.find(needle), std::string::npos) << err;
    };
    fails({"--export-csv", "o.csv", "--topics", "a.b"}, "ULog file");
    fails({"--export-csv", "o.csv", "log.ulg"}, "--topics");
    fails({"--export-csv"}, "output file");
    fails({"--export-csv", "o.csv", "--topics", "a.b", "--t0", "abc", "log.ulg"}, "--t0");
    fails({"--export-csv", "o.csv", "--topics", "a.b", "--t0", "5", "--t1", "1", "log.ulg"},
          "--t0");
    fails({"--export-csv", "o.csv", "--topics", "a.b", "--resample", "0", "log.ulg"}, "--resample");
    fails({"--export-csv", "o.csv", "--topics", "a.b", "--resample", "-5", "log.ulg"},
          "--resample");
    fails({"--export-csv", "o.csv", "--topics", "a.b", "--t1"}, "--t1");
    fails({"--topics", "a.b", "log.ulg"}, "--export-csv");
    fails({"--resample", "10", "log.ulg"}, "--export-csv");
}

// ---------------------------------------------------------------------------
// Spectrum helpers
// ---------------------------------------------------------------------------

TEST(Px4Spectrum, DefaultSegmentLengthFollowsTheSeriesLength)
{
    EXPECT_EQ(px4_default_nperseg(10), 0u);
    EXPECT_EQ(px4_default_nperseg(63), 0u);
    EXPECT_EQ(px4_default_nperseg(64), 16u);
    EXPECT_EQ(px4_default_nperseg(1000), 128u);
    EXPECT_EQ(px4_default_nperseg(10000), 2048u);
    EXPECT_EQ(px4_default_nperseg(10'000'000), 8192u);
}

TEST(Px4Spectrum, PsdFromMicrosecondTimestamps)
{
    const size_t          n = 4000;
    std::vector<uint64_t> t_us(n);
    std::vector<float>    y(n);
    for (size_t i = 0; i < n; ++i)
    {
        t_us[i] = 5'000'000 + i * 4000;   // 250 Hz
        y[i]    = static_cast<float>(std::sin(2.0 * M_PI * 25.0 * static_cast<double>(i) / 250.0));
    }
    const auto r = px4_psd_us(t_us, y);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_NEAR(r.sample_rate_hz, 250.0, 1e-6);
    EXPECT_EQ(r.nperseg, px4_default_nperseg(n));
    size_t peak = 0;
    for (size_t k = 1; k < r.psd.size(); ++k)
        if (r.psd[k] > r.psd[peak])
            peak = k;
    EXPECT_NEAR(r.frequency_hz[peak], 25.0, 250.0 / static_cast<double>(r.nfft) * 1.01);

    // Too short: refused with a message, nothing computed.
    const auto bad =
        px4_psd_us(std::span<const uint64_t>(t_us).first(20), std::span<const float>(y).first(20));
    EXPECT_FALSE(bad.ok());
    EXPECT_FALSE(bad.error.empty());

    const auto g = px4_spectrogram_us(t_us, y);
    ASSERT_TRUE(g.ok()) << g.error;
    EXPECT_EQ(g.db.size(), g.rows * g.cols);

    // An explicit segment length wins.
    Px4SpectrumOptions opts;
    opts.nperseg = 64;
    EXPECT_EQ(px4_psd_us(t_us, y, opts).nperseg, 64u);
}

// The last block of a file is written when it is closed: a disk that is full by then
// must not be reported as a finished export.
TEST(Px4CsvExport, AFullDiskIsReported)
{
    if (!std::filesystem::exists("/dev/full"))
        GTEST_SKIP() << "no /dev/full on this system";
    const std::string   ulog = write_two_topic_log("full");
    Px4CsvExportOptions opts;
    opts.columns = {"vehicle_attitude.roll"};
    std::ostringstream err;
    EXPECT_NE(px4_export_csv_file(ulog, "/dev/full", opts, err), 0);
    EXPECT_NE(err.str().find("/dev/full"), std::string::npos) << err.str();
    std::filesystem::remove(ulog);
}
