// Unit tests for RosCsvExport (E1).
//
// No ROS 2 executor or ImGui context: the samples come from LineSeries the
// tests fill.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "plugin/ros_figure_csv.hpp"
#include "ros_csv_export.hpp"

// Pull in non-ROS headers only (no rclcpp needed for these tests).
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

using namespace spectra::adapters::ros2;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// The lines of a test, by id.
class TestLines
{
   public:
    int add(const std::string&        topic,
            const std::string&        field_path,
            const std::vector<float>& x,
            const std::vector<float>& y)
    {
        spectra::LineSeries line;
        line.set_x(x);
        line.set_y(y);
        RosCsvExport::SeriesData& column = columns_.emplace_back();
        column.column_name               = RosCsvExport::make_column_name(topic, field_path);
        RosCsvExport::copy_samples(line, column);
        return static_cast<int>(columns_.size()) - 1;
    }

    const RosCsvExport::SeriesData& at(int id) const { return columns_.at(id); }

   private:
    std::vector<RosCsvExport::SeriesData> columns_;
};

class CsvExportTestHarness
{
   public:
    CsvExportConfig config;

    CsvExportResult export_plot(const TestLines&        lines,
                                int                     id,
                                RosCsvExport::RangeMode mode  = RosCsvExport::RangeMode::Full,
                                double                  x_min = 0.0,
                                double                  x_max = 0.0) const
    {
        return export_plots(lines, {id}, mode, x_min, x_max);
    }

    CsvExportResult export_plots(const TestLines&        lines,
                                 const std::vector<int>& ids,
                                 RosCsvExport::RangeMode mode  = RosCsvExport::RangeMode::Full,
                                 double                  x_min = 0.0,
                                 double                  x_max = 0.0) const
    {
        std::vector<RosCsvExport::SeriesData> columns;
        for (const int id : ids)
            columns.push_back(lines.at(id));
        RosCsvExport exporter;
        exporter.config() = config;
        return exporter.export_series(columns, mode, x_min, x_max);
    }
};

// ---------------------------------------------------------------------------
// SplitTimestamp
// ---------------------------------------------------------------------------

TEST(SplitTimestamp, ZeroNsUsesFloatDecomposition)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(1.5, 0, sec, nsec);
    EXPECT_EQ(sec, 1);
    EXPECT_NEAR(static_cast<double>(nsec), 500000000.0, 1.0);
}

TEST(SplitTimestamp, ExactSecondZeroNsec)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(10.0, 0, sec, nsec);
    EXPECT_EQ(sec, 10);
    EXPECT_EQ(nsec, 0);
}

TEST(SplitTimestamp, FromNanoseconds)
{
    int64_t sec = 0, nsec = 0;
    // 1'500'000'000 ns = 1 sec + 500 ms
    RosCsvExport::split_timestamp(0.0, 1500000000LL, sec, nsec);
    EXPECT_EQ(sec, 1);
    EXPECT_EQ(nsec, 500000000LL);
}

TEST(SplitTimestamp, LargeNanoseconds)
{
    int64_t sec = 0, nsec = 0;
    // 1720000000 * 1e9 + 123456789 ns
    int64_t ns_in = 1720000000LL * 1000000000LL + 123456789LL;
    RosCsvExport::split_timestamp(0.0, ns_in, sec, nsec);
    EXPECT_EQ(sec, 1720000000LL);
    EXPECT_EQ(nsec, 123456789LL);
}

TEST(SplitTimestamp, NsecRemainder999999999)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(0.0, 1000000000LL - 1LL, sec, nsec);
    EXPECT_EQ(sec, 0);
    EXPECT_EQ(nsec, 999999999LL);
}

TEST(SplitTimestamp, FloatDecompQuarterSecond)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(5.25, 0, sec, nsec);
    EXPECT_EQ(sec, 5);
    EXPECT_NEAR(static_cast<double>(nsec), 250000000.0, 1.0);
}

TEST(SplitTimestamp, ZeroTimestamp)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(0.0, 0, sec, nsec);
    EXPECT_EQ(sec, 0);
    EXPECT_EQ(nsec, 0);
}

TEST(SplitTimestamp, NonZeroNsTakesPrecedence)
{
    int64_t sec = 0, nsec = 0;
    // ns=2e9 → 2 sec, 0 nsec; despite timestamp_s=99.0
    RosCsvExport::split_timestamp(99.0, 2000000000LL, sec, nsec);
    EXPECT_EQ(sec, 2);
    EXPECT_EQ(nsec, 0);
}

// ---------------------------------------------------------------------------
// FormatValue
// ---------------------------------------------------------------------------

TEST(FormatValue, DefaultPrecision9)
{
    std::string s = RosCsvExport::format_value(1.123456789, 9);
    EXPECT_EQ(s, "1.123456789");
}

TEST(FormatValue, Precision0)
{
    std::string s = RosCsvExport::format_value(3.7, 0);
    EXPECT_EQ(s, "4");
}

TEST(FormatValue, NegativeValue)
{
    std::string s = RosCsvExport::format_value(-9.81, 2);
    EXPECT_EQ(s, "-9.81");
}

TEST(FormatValue, Zero)
{
    std::string s = RosCsvExport::format_value(0.0, 4);
    EXPECT_EQ(s, "0.0000");
}

TEST(FormatValue, Precision3)
{
    std::string s = RosCsvExport::format_value(3.14159, 3);
    EXPECT_EQ(s, "3.142");
}

// ---------------------------------------------------------------------------
// FormatInt64
// ---------------------------------------------------------------------------

TEST(FormatInt64, Zero)
{
    EXPECT_EQ(RosCsvExport::format_int64(0), "0");
}

TEST(FormatInt64, Positive)
{
    EXPECT_EQ(RosCsvExport::format_int64(1720000000LL), "1720000000");
}

TEST(FormatInt64, Negative)
{
    EXPECT_EQ(RosCsvExport::format_int64(-1), "-1");
}

// ---------------------------------------------------------------------------
// MakeColumnName
// ---------------------------------------------------------------------------

TEST(MakeColumnName, BasicSlash)
{
    EXPECT_EQ(RosCsvExport::make_column_name("/imu", "angular_velocity.z"),
              "/imu/angular_velocity.z");
}

TEST(MakeColumnName, TopicAlreadyHasTrailingSlash)
{
    EXPECT_EQ(RosCsvExport::make_column_name("/sensor/", "data"), "/sensor/data");
}

TEST(MakeColumnName, FieldAlreadyHasLeadingSlash)
{
    EXPECT_EQ(RosCsvExport::make_column_name("/sensor", "/data"), "/sensor/data");
}

TEST(MakeColumnName, EmptyTopic)
{
    EXPECT_EQ(RosCsvExport::make_column_name("", "data"), "data");
}

TEST(MakeColumnName, EmptyField)
{
    EXPECT_EQ(RosCsvExport::make_column_name("/topic", ""), "/topic");
}

TEST(MakeColumnName, BothEmpty)
{
    EXPECT_EQ(RosCsvExport::make_column_name("", ""), "");
}

// ---------------------------------------------------------------------------
// TimestampHeaders
// ---------------------------------------------------------------------------

TEST(TimestampHeaders, ExactlyThreeColumns)
{
    auto h = RosCsvExport::timestamp_headers();
    EXPECT_EQ(h.size(), 3u);
}

TEST(TimestampHeaders, CorrectNames)
{
    auto h = RosCsvExport::timestamp_headers();
    EXPECT_EQ(h[0], "timestamp_sec");
    EXPECT_EQ(h[1], "timestamp_nsec");
    EXPECT_EQ(h[2], "wall_clock");
}

// ---------------------------------------------------------------------------
// FormatTimestampCells
// ---------------------------------------------------------------------------

TEST(FormatTimestampCells, ExactSecond)
{
    CsvExportConfig cfg;
    cfg.wall_clock_precision = 3;

    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(10.0, 0, sec, nsec);
    EXPECT_EQ(sec, 10);
    EXPECT_EQ(nsec, 0);
}

TEST(FormatTimestampCells, NanosFromNsField)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(0.0, 1000000123LL, sec, nsec);
    EXPECT_EQ(sec, 1);
    EXPECT_EQ(nsec, 123LL);
}

TEST(FormatTimestampCells, NsecRounding)
{
    int64_t sec = 0, nsec = 0;
    // 1.999999999 s → sec=1, nsec≈999999999
    RosCsvExport::split_timestamp(1.999999999, 0, sec, nsec);
    EXPECT_EQ(sec, 1);
    EXPECT_GE(nsec, 999999000LL);
    EXPECT_LE(nsec, 999999999LL);
}

TEST(FormatTimestampCells, WallClockPreserved)
{
    std::string ws = RosCsvExport::format_value(1234567890.123456789, 9);
    EXPECT_FALSE(ws.empty());
    // First 10 chars should be the integer seconds part.
    EXPECT_EQ(ws.substr(0, 13), "1234567890.12");
}

TEST(FormatTimestampCells, ZeroTimestamp)
{
    int64_t sec = 0, nsec = 0;
    RosCsvExport::split_timestamp(0.0, 0, sec, nsec);
    EXPECT_EQ(sec, 0);
    EXPECT_EQ(nsec, 0);
    EXPECT_EQ(RosCsvExport::format_value(0.0, 3), "0.000");
}

// ---------------------------------------------------------------------------
// Construction / Config
// ---------------------------------------------------------------------------

TEST(Construction, DefaultConfig)
{
    CsvExportConfig cfg;
    EXPECT_EQ(cfg.separator, ',');
    EXPECT_EQ(cfg.precision, 9);
    EXPECT_EQ(cfg.wall_clock_precision, 9);
    EXPECT_TRUE(cfg.missing_value.empty());
    EXPECT_TRUE(cfg.write_header);
    EXPECT_EQ(cfg.line_ending, "\n");
}

TEST(Construction, ResultDefaults)
{
    CsvExportResult r;
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.row_count, 0u);
    EXPECT_EQ(r.column_count, 0u);
    EXPECT_TRUE(r.headers.empty());
    EXPECT_TRUE(r.row_data.empty());
}

TEST(Construction, EmptyToString)
{
    CsvExportResult r;
    EXPECT_EQ(r.to_string(), "");
}

TEST(ConfigSetters, SeparatorTab)
{
    CsvExportConfig cfg;
    cfg.separator = '\t';
    EXPECT_EQ(cfg.separator, '\t');
}

TEST(ConfigSetters, PrecisionZero)
{
    CsvExportConfig cfg;
    cfg.precision = 0;
    EXPECT_EQ(cfg.precision, 0);
}

TEST(ConfigSetters, MissingValueNA)
{
    CsvExportConfig cfg;
    cfg.missing_value = "N/A";
    EXPECT_EQ(cfg.missing_value, "N/A");
}

TEST(ConfigSetters, WriteHeaderFalse)
{
    CsvExportConfig cfg;
    cfg.write_header = false;
    EXPECT_FALSE(cfg.write_header);
}

// ---------------------------------------------------------------------------
// ExportSingleSeries — via CsvExportTestHarness
// ---------------------------------------------------------------------------

TEST(ExportSingleSeries, EmptySeriesYieldsOkZeroRows)
{
    TestLines mgr;
    int       id = mgr.add("/topic", "data", {}, {});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.row_count, 0u);
    // Headers still built.
    EXPECT_EQ(r.headers.size(), 4u);   // 3 ts + 1 value
}

TEST(ExportSingleSeries, SinglePointRow)
{
    TestLines mgr;
    int       id = mgr.add("/imu", "linear_acceleration.x", {1.0f}, {9.81f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.row_count, 1u);
    ASSERT_EQ(r.row_data[0].size(), 4u);
    EXPECT_EQ(r.row_data[0][0], "1");   // timestamp_sec
    EXPECT_EQ(r.row_data[0][1], "0");   // timestamp_nsec
}

TEST(ExportSingleSeries, ValueColumnIndex3)
{
    TestLines mgr;
    int       id = mgr.add("/t", "f", {2.0f}, {3.14f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    ASSERT_EQ(r.row_data[0].size(), 4u);
    double val = std::stod(r.row_data[0][3]);
    EXPECT_NEAR(val, 3.14, 1e-5);
}

TEST(ExportSingleSeries, MultipleRows)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {0.0f, 1.0f, 2.0f}, {10.0f, 20.0f, 30.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    EXPECT_EQ(r.row_count, 3u);
}

TEST(ExportSingleSeries, RowsAreSortedByTimestamp)
{
    TestLines mgr;
    // LineSeries is appended in order; x_data() preserves insertion order.
    int id = mgr.add("/t", "v", {3.0f, 1.0f, 2.0f}, {30.0f, 10.0f, 20.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    ASSERT_EQ(r.row_count, 3u);
    // Rows sorted by timestamp.
    double t0 = std::stod(r.row_data[0][0]);
    double t1 = std::stod(r.row_data[1][0]);
    double t2 = std::stod(r.row_data[2][0]);
    EXPECT_LE(t0, t1);
    EXPECT_LE(t1, t2);
}

TEST(ExportSingleSeries, HeaderContainsColumnName)
{
    TestLines mgr;
    int       id = mgr.add("/imu", "angular_velocity.z", {1.0f}, {0.5f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    ASSERT_GE(r.headers.size(), 4u);
    EXPECT_EQ(r.headers[3], "/imu/angular_velocity.z");
}

TEST(ExportSingleSeries, HeaderCountIs4)
{
    TestLines mgr;
    int       id = mgr.add("/t", "f", {1.0f}, {1.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    EXPECT_EQ(r.column_count, 4u);
    EXPECT_EQ(r.headers.size(), 4u);
}

TEST(ExportSingleSeries, PrecisionApplied)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f}, {3.141592653f});

    CsvExportTestHarness h;
    h.config.precision = 3;
    auto r             = h.export_plot(mgr, id);

    ASSERT_EQ(r.row_count, 1u);
    std::string val = r.row_data[0][3];
    EXPECT_EQ(val, "3.142");
}

TEST(ExportSingleSeries, WallClockColumnMatchesTimestamp)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {5.0f}, {1.0f});

    CsvExportTestHarness h;
    h.config.wall_clock_precision = 1;
    auto r                        = h.export_plot(mgr, id);

    ASSERT_EQ(r.row_count, 1u);
    // wall_clock column index = 2
    EXPECT_EQ(r.row_data[0][2], "5.0");
}

// ---------------------------------------------------------------------------
// ExportRangeFilter
// ---------------------------------------------------------------------------

TEST(ExportRangeFilter, FullModeIncludesAll)
{
    TestLines mgr;
    int id = mgr.add("/t", "v", {1.0f, 2.0f, 3.0f, 4.0f, 5.0f}, {1.0f, 2.0f, 3.0f, 4.0f, 5.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Full, 0.0, 0.0);
    EXPECT_EQ(r.row_count, 5u);
}

TEST(ExportRangeFilter, VisibleModeFiltersBelow)
{
    TestLines mgr;
    int id = mgr.add("/t", "v", {1.0f, 2.0f, 3.0f, 4.0f, 5.0f}, {1.0f, 2.0f, 3.0f, 4.0f, 5.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Visible, 2.0, 5.0);
    EXPECT_EQ(r.row_count, 4u);
}

TEST(ExportRangeFilter, VisibleModeFiltersAbove)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, 3.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Visible, 0.0, 2.0);
    EXPECT_EQ(r.row_count, 2u);
}

TEST(ExportRangeFilter, ExactBoundaryIncluded)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, 3.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Visible, 1.0, 3.0);
    EXPECT_EQ(r.row_count, 3u);
}

TEST(ExportRangeFilter, EmptyRangeYieldsZeroRows)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f, 2.0f}, {1.0f, 2.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Visible, 5.0, 10.0);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.row_count, 0u);
}

TEST(ExportRangeFilter, RangeDataValuesCorrect)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f, 2.0f, 3.0f}, {10.0f, 20.0f, 30.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Visible, 2.0, 3.0);

    ASSERT_EQ(r.row_count, 2u);
    EXPECT_NEAR(std::stod(r.row_data[0][3]), 20.0, 1e-4);
    EXPECT_NEAR(std::stod(r.row_data[1][3]), 30.0, 1e-4);
}

TEST(ExportRangeFilter, TimestampSecCorrectInRange)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {10.5f, 11.5f}, {1.0f, 2.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id, RosCsvExport::RangeMode::Visible, 10.0, 11.0);

    ASSERT_EQ(r.row_count, 1u);
    // timestamp_sec of 10.5 → 10
    EXPECT_EQ(r.row_data[0][0], "10");
}

// ---------------------------------------------------------------------------
// ExportMultiSeries
// ---------------------------------------------------------------------------

TEST(ExportMultiSeries, TwoSeriesSameX)
{
    TestLines mgr;
    int       id1 = mgr.add("/t1", "v1", {1.0f, 2.0f}, {10.0f, 20.0f});
    int       id2 = mgr.add("/t2", "v2", {1.0f, 2.0f}, {100.0f, 200.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {id1, id2});

    EXPECT_EQ(r.row_count, 2u);
    EXPECT_EQ(r.column_count, 5u);   // 3 ts + 2 values
}

TEST(ExportMultiSeries, HeaderContainsBothColumns)
{
    TestLines mgr;
    int       id1 = mgr.add("/a", "x", {1.0f}, {1.0f});
    int       id2 = mgr.add("/b", "y", {1.0f}, {2.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {id1, id2});

    ASSERT_GE(r.headers.size(), 5u);
    EXPECT_EQ(r.headers[3], "/a/x");
    EXPECT_EQ(r.headers[4], "/b/y");
}

TEST(ExportMultiSeries, MissingValueOnMismatchedX)
{
    TestLines mgr;
    int       id1 = mgr.add("/t1", "v1", {1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, 3.0f});
    int       id2 = mgr.add("/t2", "v2", {2.0f}, {99.0f});   // only at t=2

    CsvExportTestHarness h;
    h.config.missing_value = "N/A";
    auto r                 = h.export_plots(mgr, {id1, id2});

    // 3 rows (union of all X)
    ASSERT_EQ(r.row_count, 3u);

    // Row 0 (t=1.0): id2 missing
    EXPECT_EQ(r.row_data[0][4], "N/A");
    // Row 1 (t=2.0): id2 present
    EXPECT_NE(r.row_data[1][4], "N/A");
    // Row 2 (t=3.0): id2 missing
    EXPECT_EQ(r.row_data[2][4], "N/A");
}

TEST(ExportMultiSeries, UnionOfXCovers3Series)
{
    TestLines mgr;
    int       id1 = mgr.add("/t1", "v1", {1.0f}, {1.0f});
    int       id2 = mgr.add("/t2", "v2", {2.0f}, {2.0f});
    int       id3 = mgr.add("/t3", "v3", {3.0f}, {3.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {id1, id2, id3});

    EXPECT_EQ(r.row_count, 3u);
}

TEST(ExportMultiSeries, EmptyIdsReturnsError)
{
    TestLines            mgr;
    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {});
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(ExportMultiSeries, ValuesCorrectForBothSeries)
{
    TestLines mgr;
    int       id1 = mgr.add("/a", "x", {1.0f}, {42.0f});
    int       id2 = mgr.add("/b", "y", {1.0f}, {-7.5f});

    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {id1, id2});

    ASSERT_EQ(r.row_count, 1u);
    EXPECT_NEAR(std::stod(r.row_data[0][3]), 42.0, 1e-4);
    EXPECT_NEAR(std::stod(r.row_data[0][4]), -7.5, 1e-4);
}

TEST(ExportMultiSeries, DuplicateXDeduped)
{
    TestLines mgr;
    // Both series have the same X values — union should have 2 rows, not 4.
    int id1 = mgr.add("/t1", "v1", {1.0f, 2.0f}, {10.0f, 20.0f});
    int id2 = mgr.add("/t2", "v2", {1.0f, 2.0f}, {100.0f, 200.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {id1, id2});

    EXPECT_EQ(r.row_count, 2u);
}

// ---------------------------------------------------------------------------
// CsvExportResultToString
// ---------------------------------------------------------------------------

TEST(CsvExportResultToString, EmptyResultReturnsEmpty)
{
    CsvExportResult r;
    EXPECT_EQ(r.to_string(), "");
}

TEST(CsvExportResultToString, HeaderPresent)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f}, {1.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    std::string csv = r.to_string();
    EXPECT_TRUE(csv.find("timestamp_sec") != std::string::npos);
    EXPECT_TRUE(csv.find("timestamp_nsec") != std::string::npos);
    EXPECT_TRUE(csv.find("wall_clock") != std::string::npos);
}

TEST(CsvExportResultToString, SeparatorUsedBetweenColumns)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f}, {1.0f});

    CsvExportTestHarness h;
    h.config.separator = ';';
    auto r             = h.export_plot(mgr, id);

    std::string csv = r.to_string();
    // Header row should have ';' separators.
    EXPECT_TRUE(csv.find(';') != std::string::npos);
}

TEST(CsvExportResultToString, TabSeparator)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {2.0f}, {5.0f});

    CsvExportTestHarness h;
    h.config.separator = '\t';
    auto r             = h.export_plot(mgr, id);

    std::string csv = r.to_string();
    EXPECT_TRUE(csv.find('\t') != std::string::npos);
}

TEST(CsvExportResultToString, NoHeaderWhenDisabled)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f}, {1.0f});

    CsvExportTestHarness h;
    h.config.write_header = false;
    auto r                = h.export_plot(mgr, id);

    std::string csv = r.to_string();
    EXPECT_EQ(csv.find("timestamp_sec"), std::string::npos);
}

TEST(CsvExportResultToString, RowCountMatchesNewlines)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, 3.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    std::string csv = r.to_string();
    // header(1) + rows(3) = 4 newlines.
    size_t newline_count = std::count(csv.begin(), csv.end(), '\n');
    EXPECT_EQ(newline_count, 4u);
}

TEST(CsvExportResultToString, ZeroRowsOnlyHeader)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {}, {});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);
    // ok=true, row_count=0; to_string() returns empty because ok && row_data empty.
    std::string csv = r.to_string();
    // No rows → empty string.
    EXPECT_EQ(csv, "");
}

TEST(CsvExportResultToString, CustomLineEnding)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {1.0f}, {1.0f});

    CsvExportTestHarness h;
    h.config.line_ending = "\r\n";
    auto r               = h.export_plot(mgr, id);

    std::string csv = r.to_string();
    EXPECT_TRUE(csv.find("\r\n") != std::string::npos);
}

// ---------------------------------------------------------------------------
// SaveToFile
// ---------------------------------------------------------------------------

TEST(SaveToFile, EmptyResultReturnsFalse)
{
    CsvExportResult r;
    EXPECT_FALSE(r.save_to_file("/tmp/spectra_ros_csv_test_empty.csv"));
}

TEST(SaveToFile, EmptyPathReturnsFalse)
{
    CsvExportResult r;
    r.ok = true;
    EXPECT_FALSE(r.save_to_file(""));
}

TEST(SaveToFile, WritesAndCanBeRead)
{
    TestLines mgr;
    int       id = mgr.add("/sensor", "value", {1.0f, 2.0f}, {10.0f, 20.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    const std::string path = "/tmp/spectra_ros_csv_test_write.csv";
    ASSERT_TRUE(r.save_to_file(path));

    // Read back and verify.
    std::ifstream f(path);
    ASSERT_TRUE(f.is_open());
    std::string contents((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    EXPECT_TRUE(contents.find("timestamp_sec") != std::string::npos);
    EXPECT_TRUE(contents.find("/sensor/value") != std::string::npos);

    std::remove(path.c_str());
}

TEST(SaveToFile, ContentMatchesToString)
{
    TestLines mgr;
    int       id = mgr.add("/t", "v", {5.0f}, {42.0f});

    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);

    const std::string path = "/tmp/spectra_ros_csv_test_match.csv";
    ASSERT_TRUE(r.save_to_file(path));

    std::ifstream f(path);
    std::string   contents((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    EXPECT_EQ(contents, r.to_string());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// EdgeCases
// ---------------------------------------------------------------------------

TEST(EdgeCases, SingleSeriesNoPoints)
{
    TestLines            mgr;
    int                  id = mgr.add("/t", "v", {}, {});
    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.row_count, 0u);
}

TEST(EdgeCases, LargeTimestampSec)
{
    TestLines mgr;
    // ~2024 epoch seconds ≈ 1.7e9
    int                  id = mgr.add("/t", "v", {1720000000.0f}, {1.0f});
    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);
    ASSERT_EQ(r.row_count, 1u);
    // timestamp_sec should be ~1720000000
    int64_t sec_val = std::stoll(r.row_data[0][0]);
    EXPECT_GE(sec_val, 1719999990LL);
    EXPECT_LE(sec_val, 1720000010LL);
}

TEST(EdgeCases, NegativeValue)
{
    TestLines            mgr;
    int                  id = mgr.add("/t", "v", {1.0f}, {-999.5f});
    CsvExportTestHarness h;
    auto                 r = h.export_plot(mgr, id);
    ASSERT_EQ(r.row_count, 1u);
    EXPECT_NEAR(std::stod(r.row_data[0][3]), -999.5, 1e-3);
}

TEST(EdgeCases, PrecisionZeroTruncates)
{
    TestLines            mgr;
    int                  id = mgr.add("/t", "v", {1.0f}, {3.7f});
    CsvExportTestHarness h;
    h.config.precision = 0;
    auto r             = h.export_plot(mgr, id);
    ASSERT_EQ(r.row_count, 1u);
    EXPECT_EQ(r.row_data[0][3], "4");
}

TEST(EdgeCases, MissingValueEmptyByDefault)
{
    TestLines            mgr;
    int                  id1 = mgr.add("/t1", "v1", {1.0f, 2.0f}, {1.0f, 2.0f});
    int                  id2 = mgr.add("/t2", "v2", {3.0f}, {3.0f});   // no overlap with id1
    CsvExportTestHarness h;
    auto                 r = h.export_plots(mgr, {id1, id2});
    // Row 0 (t=1): id2 should be missing_value (empty)
    ASSERT_GE(r.row_count, 1u);
    EXPECT_EQ(r.row_data[0][4], "");
}

TEST(EdgeCases, ColumnCountAlwaysTimestampPlusN)
{
    TestLines mgr;
    int       id1 = mgr.add("/a", "x", {1.0f}, {1.0f});
    int       id2 = mgr.add("/b", "y", {1.0f}, {2.0f});
    int       id3 = mgr.add("/c", "z", {1.0f}, {3.0f});

    CsvExportTestHarness h;
    auto                 r1 = h.export_plots(mgr, {id1});
    auto                 r2 = h.export_plots(mgr, {id1, id2});
    auto                 r3 = h.export_plots(mgr, {id1, id2, id3});

    EXPECT_EQ(r1.column_count, 4u);
    EXPECT_EQ(r2.column_count, 5u);
    EXPECT_EQ(r3.column_count, 6u);
}

// ---------------------------------------------------------------------------
// export_series() � series the caller collected itself
// ---------------------------------------------------------------------------

namespace
{
RosCsvExport::SeriesData make_series(const std::string&  name,
                                     std::vector<double> x,
                                     std::vector<double> y)
{
    RosCsvExport::SeriesData sd;
    sd.column_name = name;
    sd.x           = std::move(x);
    sd.y           = std::move(y);
    return sd;
}
}   // namespace

TEST(ExportSeries, SeriesOffsetsAreInTheExportedValues)
{
    spectra::LineSeries a;
    spectra::LineSeries b;
    a.x_offset(3584.0);
    a.y_offset(31.25);
    b.x_offset(3520.0);
    const std::vector<float> ax{0.5f, 1.5f};
    const std::vector<float> bx{64.5f, 65.5f};
    const std::vector<float> ay{0.0000001f, 0.0000002f};
    const std::vector<float> by{7.0f, 8.0f};
    a.set_x(std::span<const float>(ax)).set_y(std::span<const float>(ay));
    b.set_x(std::span<const float>(bx)).set_y(std::span<const float>(by));

    RosCsvExport::SeriesData da;
    RosCsvExport::SeriesData db;
    da.column_name = "a";
    db.column_name = "b";
    RosCsvExport::copy_samples(a, da);
    RosCsvExport::copy_samples(b, db);
    ASSERT_EQ(da.x.size(), 2u);
    EXPECT_DOUBLE_EQ(da.x[0], 3584.5);
    EXPECT_NEAR(da.y[1], 31.2500002, 1e-12);

    // The same times under different offsets are one row each.
    const auto r = RosCsvExport().export_series({da, db});
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.row_count, 2u);
}

TEST(ExportSeries, OneSeriesWithTimestampColumns)
{
    RosCsvExport exporter;
    auto         r = exporter.export_series({make_series("a", {1.0f, 2.0f}, {10.0f, 20.0f})});
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.row_count, 2u);
    EXPECT_EQ(r.column_count, 4u);
    ASSERT_EQ(r.headers.size(), 4u);
    EXPECT_EQ(r.headers[3], "a");
}

TEST(ExportSeries, TimeOriginShiftsTimestampCells)
{
    RosCsvExport exporter;
    exporter.config().time_origin_s = 100.0;
    auto r                          = exporter.export_series({make_series("a", {1.5f}, {7.0f})});
    ASSERT_TRUE(r.ok) << r.error;
    ASSERT_EQ(r.row_count, 1u);
    EXPECT_EQ(r.row_data[0][0], "101");
    EXPECT_NEAR(std::stod(r.row_data[0][2]), 101.5, 1e-6);
    EXPECT_EQ(r.row_data[0][3], "7.000000000");
}

TEST(ExportSeries, RowsAreTheUnionOfTimestamps)
{
    RosCsvExport exporter;
    auto         r = exporter.export_series({make_series("a", {1.0f, 2.0f}, {1.0f, 2.0f}),
                                             make_series("b", {2.0f, 3.0f}, {20.0f, 30.0f})});
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.row_count, 3u);
    EXPECT_EQ(r.column_count, 5u);
    EXPECT_EQ(r.row_data[0][4], "");   // b has no sample at t=1
    EXPECT_EQ(r.row_data[2][3], "");   // a has no sample at t=3
}

TEST(RosCsvExportHeader, NamesWithTheSeparatorAreQuoted)
{
    RosCsvExport::SeriesData sd;
    sd.column_name = "norm($/a.x, $/a.y)";
    sd.x           = {1.0f};
    sd.y           = {2.0f};
    const RosCsvExport exporter;
    const auto         result = exporter.export_series({sd});
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_NE(result.to_string().find(",\"norm($/a.x, $/a.y)\""), std::string::npos)
        << result.to_string();
}

// Hours after the start one rounding step of the time is more than 1e-12 s.
TEST(ExportSeries, OneMessageIsOneRowAfterHours)
{
    std::vector<double> a;
    std::vector<double> b;
    for (int i = 0; i < 10; ++i)
    {
        a.push_back(20'000.1 + i * 1e-3);
        b.push_back(std::nextafter(a.back(), 1e9));
    }
    const std::vector<double> y(a.size(), 1.0);
    const auto r = RosCsvExport().export_series({make_series("a", a, y), make_series("b", b, y)});
    ASSERT_TRUE(r.ok) << r.error;
    ASSERT_EQ(r.row_count, a.size());
    for (const auto& row : r.row_data)
    {
        EXPECT_EQ(row[3], "1.000000000");
        EXPECT_EQ(row[4], "1.000000000");
    }
}

// The same through the lines: one starts later and one has lost its oldest
// samples, so they store X relative to different offsets.
TEST(ExportSeries, OneMessageIsOneRowWithDifferentOffsets)
{
    spectra::LineSeries a;
    spectra::LineSeries b;
    spectra::LineSeries c;
    constexpr int       kMessages = 3000;
    for (int i = 0; i < kMessages; ++i)
    {
        const double x = 0.123456789 + i * 10.0001;   // more than 8 hours
        a.append(x, 1.0);
        b.append(x, 2.0);
        if (i >= 701)
            c.append(x, 3.0);
    }
    b.erase_before(0.123456789 + 300.5 * 10.0001);
    ASSERT_NE(a.x_offset(), c.x_offset());

    RosCsvExport::SeriesData columns[3];
    RosCsvExport::copy_samples(a, columns[0]);
    RosCsvExport::copy_samples(b, columns[1]);
    RosCsvExport::copy_samples(c, columns[2]);
    const auto r = RosCsvExport().export_series({columns[0], columns[1], columns[2]});
    ASSERT_TRUE(r.ok) << r.error;
    ASSERT_EQ(r.row_count, size_t{kMessages});
    for (size_t i = 0; i < r.row_count; ++i)
    {
        ASSERT_EQ(r.row_data[i][4].empty(), i < 301) << i;
        ASSERT_EQ(r.row_data[i][5].empty(), i < 701) << i;
    }
}

// Stamps keep every nanosecond, hours into a session: two fields of one
// message are one row, whatever offset their lines store X with, and messages
// 1 us apart are two.
TEST(RosFigureCsv, EveryNanosecondOfTheStampIsKept)
{
    constexpr int64_t   kOrigin   = 1'700'000'000'000'000'000;
    constexpr int64_t   kStamps[] = {36'000'123'456'789, 36'000'123'457'789};
    spectra::LineSeries a;
    spectra::LineSeries b;
    b.x_offset(36'000.0);   // a's becomes its first stamp
    for (const int64_t ns : kStamps)
    {
        a.append(static_cast<double>(ns) / 1e9, 1.0);
        b.append(static_cast<double>(ns) / 1e9, 2.0);
    }
    const RosCsvLine lines[] = {{&a, "/m/a", kOrigin}, {&b, "/m/b", kOrigin}};
    const auto       csv     = ros_lines_csv(lines);
    ASSERT_TRUE(csv.ok) << csv.error;
    ASSERT_EQ(csv.row_count, 2u);
    EXPECT_EQ(csv.row_data[0][1], "123456789");
    EXPECT_EQ(csv.row_data[1][1], "123457789");
    for (const auto& row : csv.row_data)
    {
        EXPECT_EQ(row[0], "1700036000");
        EXPECT_EQ(row[3], "1.000000000");
        EXPECT_EQ(row[4], "2.000000000");
    }
}

// The add-on's export: X starts at zero, the file has the ROS time.
TEST(RosFigureCsv, RosTimesOfTwoLinesWithoutTheirBreaks)
{
    constexpr int64_t         kOrigin = 1'700'000'000'123'456'789;
    const double              nan     = std::numeric_limits<double>::quiet_NaN();
    spectra::LineSeries       a;
    spectra::LineSeries       b;
    const std::vector<double> xa{0.0, 0.5, 1.0};
    const std::vector<double> ya{1.0, nan, 3.0};
    const std::vector<double> xb{0.0};
    const std::vector<double> yb{7.0};
    a.set_x(std::span<const double>(xa));
    a.set_y(std::span<const double>(ya));
    b.set_x(std::span<const double>(xb));
    b.set_y(std::span<const double>(yb));
    const RosCsvLine lines[] = {{&a, "/a/data", kOrigin}, {&b, "/b/data", kOrigin + 1'000'000'000}};
    const auto       csv     = ros_lines_csv(lines);
    ASSERT_TRUE(csv.ok) << csv.error;
    ASSERT_EQ(csv.row_count, 2u);
    EXPECT_EQ(csv.row_data[0][0], "1700000000");
    EXPECT_EQ(csv.row_data[0][1], "123456789");
    EXPECT_EQ(csv.row_data[0][4], "");
    EXPECT_EQ(csv.row_data[1][0], "1700000001");
    EXPECT_EQ(csv.row_data[1][1], "123456789");
    EXPECT_EQ(csv.row_data[1][3], "3.000000000");
    EXPECT_EQ(csv.row_data[1][4], "7.000000000");
    EXPECT_FALSE(ros_lines_csv({}).ok);
}
