#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "ui/data/csv_loader.hpp"

namespace
{

class TempCsvFile
{
   public:
    explicit TempCsvFile(const std::string& contents)
        : path_(std::filesystem::temp_directory_path()
                / ("spectra_csv_loader_" + std::to_string(unique_suffix_++) + ".csv"))
    {
        std::ofstream out(path_);
        out << contents;
    }

    ~TempCsvFile()
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    TempCsvFile(const TempCsvFile&)            = delete;
    TempCsvFile& operator=(const TempCsvFile&) = delete;
    TempCsvFile(TempCsvFile&&)                 = delete;
    TempCsvFile& operator=(TempCsvFile&&)      = delete;

    std::string path() const { return path_.string(); }

   private:
    std::filesystem::path  path_;
    static inline uint64_t unique_suffix_ =
        static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
};

}   // namespace

TEST(CsvLoader, ParsesDatetimeColumnAsSeconds)
{
    TempCsvFile file("time,value\n"
                     "2026-03-15T20:47:00Z,1\n"
                     "2026-03-15T20:47:01.500Z,2\n"
                     "2026-03-15T20:47:03Z,3\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_cols, 2u);
    ASSERT_EQ(data.num_rows, 3u);
    ASSERT_EQ(data.headers.size(), 2u);
    EXPECT_EQ(data.headers[0], "time");
    EXPECT_EQ(data.headers[1], "value");
    ASSERT_EQ(data.columns[0].size(), 3u);
    ASSERT_EQ(data.columns[1].size(), 3u);
    EXPECT_NEAR(data.columns[0][0], 1773607620.0, 1e-6);
    EXPECT_NEAR(data.columns[0][1] - data.columns[0][0], 1.5, 1e-5f);
    EXPECT_NEAR(data.columns[0][2] - data.columns[0][0], 3.0, 1e-5f);
    EXPECT_FLOAT_EQ(data.columns[1][0], 1.0f);
    EXPECT_FLOAT_EQ(data.columns[1][1], 2.0f);
    EXPECT_FLOAT_EQ(data.columns[1][2], 3.0f);
}

TEST(CsvLoader, DoesNotTreatDatetimeFirstRowAsHeader)
{
    TempCsvFile file("2026-03-15T20:47:00+02:00,1\n"
                     "2026-03-15T18:47:02Z,2\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_cols, 2u);
    ASSERT_EQ(data.num_rows, 2u);
    ASSERT_EQ(data.headers.size(), 2u);
    EXPECT_EQ(data.headers[0], "Column 1");
    EXPECT_EQ(data.headers[1], "Column 2");
    ASSERT_EQ(data.columns[0].size(), 2u);
    ASSERT_EQ(data.columns[1].size(), 2u);
    EXPECT_NEAR(data.columns[0][0], 1773600420.0, 1e-6);
    EXPECT_NEAR(data.columns[0][1] - data.columns[0][0], 2.0, 1e-5f);
    EXPECT_FLOAT_EQ(data.columns[1][0], 1.0f);
    EXPECT_FLOAT_EQ(data.columns[1][1], 2.0f);
}

TEST(CsvLoader, SupportsAdditionalCommonDatetimeFormats)
{
    TempCsvFile file("time;value\n"
                     "2026-03-04_15-09-55_718414;1\n"
                     "2026-03-04T15:09:56.718414;2\n"
                     "2026/03/04 15:09:57,718414;3\n"
                     "20260304 150958.718414;4\n"
                     "20260304150959.718414;5\n"
                     "2026.03.04 15:10:00;6\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_rows, 6u);
    ASSERT_EQ(data.columns[0].size(), 6u);
    EXPECT_NEAR(data.columns[0][0], 1772636995.718414, 1e-6);
    EXPECT_NEAR(data.columns[0][1] - data.columns[0][0], 1.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][2] - data.columns[0][0], 2.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][3] - data.columns[0][0], 3.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][4] - data.columns[0][0], 4.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][5] - data.columns[0][0], 4.281586, 1e-5f);
}

TEST(CsvLoader, EpochTimestampsKeepEveryDigit)
{
    TempCsvFile file("ros_time_s,value\n"
                     "1783350621.752999,1\n"
                     "1783350621.772817,2\n"
                     "1783350621.792635,3\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    EXPECT_EQ(data.columns[0],
              (std::vector<double>{1783350621.752999, 1783350621.772817, 1783350621.792635}));
    EXPECT_EQ(data.columns[1], (std::vector<double>{1.0, 2.0, 3.0}));
}

// 100 Hz for a day: relative to the first row floats step by 8 ms at the end,
// so samples got uneven or equal times.
TEST(CsvLoader, LongLogsKeepEvenTimeSteps)
{
    std::string text = "t,v\n";
    for (int i = 0; i < 200; ++i)
        text += std::format("{:.2f},{}\n", i < 100 ? i * 0.01 : 86300.0 + i * 0.01, i);
    const spectra::CsvData data = spectra::parse_csv_text(text);
    ASSERT_EQ(data.num_rows, 200u);
    for (size_t i = 101; i < 200; ++i)
        EXPECT_NEAR(data.columns[0][i] - data.columns[0][i - 1], 0.01, 1e-9) << "row " << i;
}

TEST(CsvLoader, DoesNotNormalizeSmallNumericValues)
{
    // Values below 1e6 should be stored as-is with zero offset.
    TempCsvFile file("x,y\n"
                     "100,1\n"
                     "200,2\n"
                     "300,3\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_rows, 3u);
    EXPECT_FLOAT_EQ(data.columns[0][0], 100.0f);
    EXPECT_FLOAT_EQ(data.columns[0][1], 200.0f);
    EXPECT_FLOAT_EQ(data.columns[0][2], 300.0f);
}

TEST(CsvLoader, SupportsTimezoneVariants)
{
    TempCsvFile file("time,value\n"
                     "2026-03-04_15-09-55_718414+02:00,1\n"
                     "2026-03-04T13:09:56.718414Z,2\n"
                     "2026-03-04 13:09:57.718414-00:00,3\n"
                     "2026-03-04 15:09:58.718414+0200,4\n"
                     "2026-03-04 15:09:59.718414+02_00,5\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_rows, 5u);
    ASSERT_EQ(data.columns[0].size(), 5u);
    EXPECT_NEAR(data.columns[0][0], 1772629795.718414, 1e-6);
    EXPECT_NEAR(data.columns[0][1] - data.columns[0][0], 1.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][2] - data.columns[0][0], 2.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][3] - data.columns[0][0], 3.0, 1e-5f);
    EXPECT_NEAR(data.columns[0][4] - data.columns[0][0], 4.0, 1e-5f);
}

// ─── QA 2026-12: values above 1e6 ───────────────────────────────────────────

namespace
{

double absolute(const spectra::CsvData& d, size_t col, size_t row)
{
    return d.columns[col][row];
}

}   // namespace

TEST(CsvLoader, ColumnCrossingOneMillionKeepsEveryRowAbsolute)
{
    // 0 .. 2M in steps of 250k: the base is chosen when the first value above
    // 1e6 shows up, and the rows before it must be rebased too.
    std::string text = "t,v\n";
    for (int i = 0; i <= 8; ++i)
        text += std::to_string(i * 250000) + "," + std::to_string(i) + "\n";
    TempCsvFile file(text);

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_rows, 9u);
    for (size_t i = 0; i <= 8; ++i)
        EXPECT_NEAR(absolute(data, 0, i), static_cast<double>(i) * 250000.0, 0.5) << "row " << i;
    // Monotonic input stays monotonic (the bug folded the first half onto the second).
    for (size_t i = 1; i <= 8; ++i)
        EXPECT_GT(data.columns[0][i], data.columns[0][i - 1]);
}

TEST(CsvLoader, AlwaysLargePositiveColumnIsAbsoluteWithOffset)
{
    TempCsvFile file("day,volume\n"
                     "1,2700000\n"
                     "2,4500000\n"
                     "3,3591970\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    EXPECT_NEAR(absolute(data, 1, 0), 2700000.0, 0.5);
    EXPECT_NEAR(absolute(data, 1, 1), 4500000.0, 0.5);
    EXPECT_NEAR(absolute(data, 1, 2), 3591970.0, 0.5);
}

TEST(CsvLoader, EpochScaleColumnAfterSmallValuesIsRebased)
{
    TempCsvFile file("stamp,v\n"
                     "0,1\n"
                     "1700000000.25,2\n"
                     "1700000001.50,3\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    EXPECT_NEAR(absolute(data, 0, 0), 0.0, 1e-9);
    EXPECT_NEAR(absolute(data, 0, 1), 1700000000.25, 1e-3);
    EXPECT_NEAR(absolute(data, 0, 2), 1700000001.50, 1e-3);
}

TEST(CsvLoader, HighPrecisionDecimalsKeepEveryDigit)
{
    // QA S1-29: GPS latitude in 1e-7 steps collapsed to ~27 float values (a
    // staircase), pressure in 0.001 steps at 101325 to ~129.
    std::string text = "t_us,pressure_pa,lat,plain\n";
    for (int i = 0; i < 1000; ++i)
        text += std::format("{},{:.3f},{:.7f},{:.4f}\n",
                            900000 + 10 * i,
                            101325.123 + 0.001 * i,
                            47.3977419 + 1e-7 * i,
                            102.9989 + 0.0001 * i);
    const spectra::CsvData data = spectra::parse_csv_text(text);
    ASSERT_TRUE(data.error.empty()) << data.error;
    ASSERT_EQ(data.num_rows, 1000u);
    for (size_t c : {size_t{1}, size_t{2}})
    {
        std::vector<double> seen;
        for (size_t i = 0; i < data.num_rows; ++i)
            seen.push_back(absolute(data, c, i));
        std::sort(seen.begin(), seen.end());
        EXPECT_EQ(std::unique(seen.begin(), seen.end()) - seen.begin(), 1000) << "column " << c;
    }
    for (size_t i = 0; i < data.num_rows; i += 37)
    {
        EXPECT_NEAR(absolute(data, 1, i), 101325.123 + 0.001 * static_cast<double>(i), 1e-6);
        EXPECT_NEAR(absolute(data, 2, i), 47.3977419 + 1e-7 * static_cast<double>(i), 1e-11);
    }
    EXPECT_EQ(data.columns[3][0], 102.9989);
}

TEST(CsvLoader, LossyDecimalAfterExactValuesRebasesEarlierRows)
{
    const spectra::CsvData data = spectra::parse_csv_text("v\n0.5\n12\n47.3977419\n47.3977420\n");
    ASSERT_TRUE(data.error.empty()) << data.error;
    EXPECT_NEAR(absolute(data, 0, 0), 0.5, 1e-5);
    EXPECT_NEAR(absolute(data, 0, 1), 12.0, 1e-5);
    EXPECT_NEAR(absolute(data, 0, 2), 47.3977419, 1e-12);
    EXPECT_NEAR(absolute(data, 0, 3) - absolute(data, 0, 2), 1e-7, 1e-12);
}

// ─── QA 2026-12: robustness ─────────────────────────────────────────────────

TEST(CsvLoader, SkipsLeadingCommentsAndBlankLines)
{
    const spectra::CsvData data = spectra::parse_csv_text("# exported from logger v2\n"
                                                          "\n"
                                                          "// second comment\n"
                                                          "a,b\n"
                                                          "1,2\n"
                                                          "\n"
                                                          "3,4\n");
    ASSERT_TRUE(data.error.empty()) << data.error;
    ASSERT_EQ(data.num_cols, 2u);
    EXPECT_EQ(data.headers[0], "a");
    EXPECT_EQ(data.headers[1], "b");
    ASSERT_EQ(data.num_rows, 2u);
    EXPECT_FLOAT_EQ(data.columns[1][1], 4.0f);
}

TEST(CsvLoader, MessySemicolonFile)
{
    // Comment line, quoted headers with units, an empty cell, a text column.
    const spectra::CsvData data =
        spectra::parse_csv_text("# exported from logger v2\n"
                                "\"Time [ms]\";\"Voltage (V)\";\"Current (A)\";Status\n"
                                "0;;1.800;WARN\n"
                                "10;12.050;1.799;OK\n"
                                "20;12.100;1.797;OK\n");
    ASSERT_TRUE(data.error.empty()) << data.error;
    EXPECT_EQ(data.delimiter, ';');
    ASSERT_EQ(data.num_cols, 4u);
    EXPECT_EQ(data.headers[0], "Time [ms]");
    EXPECT_EQ(data.headers[1], "Voltage (V)");
    ASSERT_EQ(data.num_rows, 3u);
    // The missing cell is a gap, not a spike to zero.
    EXPECT_TRUE(std::isnan(data.columns[1][0]));
    EXPECT_FLOAT_EQ(data.columns[1][1], 12.05f);
    // "Status" is a text column: not plottable.
    EXPECT_TRUE(data.plottable(0));
    EXPECT_TRUE(data.plottable(1));
    EXPECT_FALSE(data.plottable(3));
    EXPECT_FALSE(data.plottable(99));
    // Raw text for the preview.
    ASSERT_GE(data.preview.size(), 2u);
    EXPECT_EQ(data.preview[0][3], "WARN");
    EXPECT_EQ(data.preview[0][1], "");
}

TEST(CsvLoader, VotesSeparatorOverSeveralLines)
{
    // The header has a comma in a quoted name and tabs between columns.
    EXPECT_EQ(spectra::parse_csv_text("\"a, raw\"\tb\n1\t2\n3\t4\n").delimiter, '\t');
    EXPECT_EQ(spectra::parse_csv_text("a|b|c\n1|2|3\n4|5|6\n").delimiter, '|');
    EXPECT_EQ(spectra::parse_csv_text("a,b\n1,2\n3,4\n").delimiter, ',');
    // Decimal commas inside a semicolon file.
    const spectra::CsvData eu = spectra::parse_csv_text("t;v\n0,5;1,25\n1,0;2,50\n");
    EXPECT_EQ(eu.delimiter, ';');
    ASSERT_EQ(eu.num_rows, 2u);
    EXPECT_FLOAT_EQ(eu.columns[0][0], 0.5f);
    EXPECT_FLOAT_EQ(eu.columns[1][1], 2.5f);
    // Excel's explicit separator line.
    const spectra::CsvData sep = spectra::parse_csv_text("sep=;\na;b\n1;2\n");
    EXPECT_EQ(sep.delimiter, ';');
    EXPECT_EQ(sep.num_cols, 2u);
}

TEST(CsvLoader, MostlyNumericColumnWithAFewWordsStaysNumeric)
{
    const spectra::CsvData data = spectra::parse_csv_text("a,b\n1,2\nn/a,3\n4,5\n");
    ASSERT_TRUE(data.error.empty());
    EXPECT_TRUE(data.plottable(0));
    EXPECT_TRUE(std::isnan(data.columns[0][1]));
    EXPECT_FLOAT_EQ(data.columns[0][2], 4.0f);
}

TEST(CsvLoader, RejectsBinaryAndNonNumericFiles)
{
    const std::string      png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    const spectra::CsvData binary = spectra::parse_csv_text(png);
    EXPECT_NE(binary.error.find("binary"), std::string::npos) << binary.error;

    const spectra::CsvData words = spectra::parse_csv_text("name,city\nann,oslo\nbob,rome\n");
    EXPECT_EQ(words.error, "No numeric values found");

    EXPECT_EQ(spectra::parse_csv_text("").error, "File is empty");
    EXPECT_EQ(spectra::parse_csv_text("# only a comment\n\n").error, "File is empty");
}

TEST(CsvLoader, HeaderOnlyFileSaysSo)
{
    const spectra::CsvData data = spectra::parse_csv_text("time,value\n");
    EXPECT_EQ(data.error, "No data rows below the header");
    EXPECT_EQ(data.num_rows, 0u);
    ASSERT_EQ(data.headers.size(), 2u);
}

TEST(CsvLoader, RecordsDatetimeColumns)
{
    const spectra::CsvData data = spectra::parse_csv_text("date,price\n"
                                                          "2024-01-02T09:30:00,187.1\n"
                                                          "2024-01-02T10:30:00,187.9\n");
    ASSERT_TRUE(data.error.empty());
    EXPECT_TRUE(data.is_datetime(0));
    EXPECT_FALSE(data.is_datetime(1));
    EXPECT_EQ(data.preview[0][0], "2024-01-02T09:30:00");
    EXPECT_NEAR(data.columns[0][1] - data.columns[0][0], 3600.0, 1e-3f);
}

TEST(CsvLoader, ReportsProgress)
{
    std::atomic<float>     progress{-1.0f};
    const spectra::CsvData data = spectra::parse_csv_text("a,b\n1,2\n", &progress);
    EXPECT_TRUE(data.error.empty());
    EXPECT_FLOAT_EQ(progress.load(), 1.0f);
}

// QA S1-23: a space-separated .txt ("t x y" / "0.1 1 1") was read as one
// column named "t x y" (then as "no numeric values"): spaces were never a
// separator.
TEST(CsvLoader, SpaceSeparatedColumns)
{
    const spectra::CsvData d = spectra::parse_csv_text("t x y\n0.1 1 1\n0.2  2\t4\n  0.3 3 9  \n");
    ASSERT_TRUE(d.error.empty()) << d.error;
    EXPECT_EQ(d.delimiter, ' ');
    ASSERT_EQ(d.num_cols, 3u);
    EXPECT_EQ(d.headers[0], "t");
    EXPECT_EQ(d.headers[2], "y");
    ASSERT_EQ(d.num_rows, 3u);
    EXPECT_FLOAT_EQ(d.columns[0][2], 0.3f);
    EXPECT_FLOAT_EQ(d.columns[1][1], 2.0f) << "a run of spaces is one separator";
    EXPECT_FLOAT_EQ(d.columns[2][1], 4.0f) << "tabs and spaces mixed";
    EXPECT_FLOAT_EQ(d.columns[2][2], 9.0f);

    // Commas still win, and spaces inside a comma file stay in the fields.
    const spectra::CsvData commas = spectra::parse_csv_text("my time,my value\n1, 2\n3, 4\n");
    EXPECT_EQ(commas.delimiter, ',');
    EXPECT_EQ(commas.num_cols, 2u);
    EXPECT_EQ(commas.headers[1], "my value");

    // One date-and-time column is not split at its space.
    const spectra::CsvData stamps =
        spectra::parse_csv_text("2024-01-02 09:30:00\n2024-01-02 09:31:00\n");
    EXPECT_EQ(stamps.num_cols, 1u);

    // Words with nothing to split them on: the message names the separators.
    const spectra::CsvData one = spectra::parse_csv_text("name\nann\nbob\n");
    EXPECT_NE(one.error.find("one column"), std::string::npos) << one.error;
}

// QA S1-24: a Latin-1 header ("Temp \xB0C") showed as "Temp �" in the
// picker and legend, and the raw byte reached get_figure_info's JSON.
TEST(CsvLoader, Latin1HeadersAreReadAsWindows1252)
{
    const spectra::CsvData d = spectra::parse_csv_text("zeit,Temp \xB0"
                                                       "C,Druck \xB5"
                                                       "bar,\x80/kWh\n0,20,1\n1,21,2\n");
    ASSERT_TRUE(d.error.empty()) << d.error;
    ASSERT_EQ(d.num_cols, 4u);
    EXPECT_EQ(d.headers[1],
              "Temp \xC2\xB0"
              "C");
    EXPECT_EQ(d.headers[2],
              "Druck \xC2\xB5"
              "bar");
    EXPECT_EQ(d.headers[3], "\xE2\x82\xAC/kWh") << "0x80 is the euro sign in 1252";
    EXPECT_FLOAT_EQ(d.columns[1][1], 21.0f);

    // UTF-8 files are left as they are.
    const spectra::CsvData utf8 = spectra::parse_csv_text("t,Temp \xC2\xB0"
                                                          "C\n0,1\n");
    EXPECT_EQ(utf8.headers[1],
              "Temp \xC2\xB0"
              "C");
}

namespace
{

// `ascii` as UTF-16 with its byte order mark.
std::string utf16(std::string_view ascii, bool big_endian)
{
    std::string out = big_endian ? "\xFE\xFF" : "\xFF\xFE";
    for (const char c : ascii)
    {
        out += big_endian ? '\0' : c;
        out += big_endian ? c : '\0';
    }
    return out;
}

}   // namespace

// "Unicode Text" of Excel, and what PowerShell writes with > file.csv.
TEST(CsvLoader, Utf16WithAByteOrderMarkIsRead)
{
    for (const bool big_endian : {false, true})
    {
        const spectra::CsvData d =
            spectra::parse_csv_text(utf16("t\tv\r\n0\t1.5\r\n1\t-2\r\n", big_endian));
        ASSERT_TRUE(d.error.empty()) << d.error;
        EXPECT_EQ(d.headers, (std::vector<std::string>{"t", "v"}));
        EXPECT_EQ(d.delimiter, '\t');
        ASSERT_EQ(d.num_rows, 2u);
        EXPECT_EQ(d.columns[1], (std::vector<double>{1.5, -2.0}));
        EXPECT_EQ(d.first_lines.front().second, "t\tv");
    }

    // "Temp °C" and a letter above U+FFFF, then half of such a letter.
    std::string text = utf16("t,", false);
    text += std::string("\xB0\0C\0,\0\x35\xD8\x65\xDC,\0\x35\xD8\n\0", 16);
    text += utf16("0,1,2,3\n", false).substr(2);
    const spectra::CsvData names = spectra::parse_csv_text(text);
    ASSERT_EQ(names.headers.size(), 4u) << names.error;
    EXPECT_EQ(names.headers[1],
              "\xC2\xB0"
              "C");
    EXPECT_EQ(names.headers[2], "\xF0\x9D\x91\xA5");
    EXPECT_EQ(names.headers[3], "\xEF\xBF\xBD");

    // NUL characters are no text in any encoding.
    EXPECT_NE(spectra::parse_csv_text(utf16(std::string_view("a\0b\n1", 5), false)).error, "");
    // A file cut inside a character.
    EXPECT_EQ(spectra::parse_csv_text(utf16("t,v\n0,1\n", false) + "2").num_rows, 1u);
}

// The columns of a large file are found from its beginning, which ends anywhere.
TEST(CsvLoader, TheBeginningOfAUtf16FileHasWholeRows)
{
    const auto file = std::filesystem::temp_directory_path() / "spectra_csv_loader_utf16.txt";
    {
        std::string text = "t;v\n";
        for (int i = 0; i < 40000; ++i)
            text += std::to_string(i) + ";1.5\n";
        std::ofstream(file, std::ios::binary) << utf16(text, false);
    }
    const std::string head = spectra::read_csv_head(file.string());
    std::filesystem::remove(file);
    EXPECT_TRUE(head.starts_with("t;v\n0;1.5\n"));
    EXPECT_TRUE(head.ends_with(";1.5\n"));
    const spectra::CsvData d = spectra::parse_csv_text(head);
    EXPECT_EQ(d.headers, (std::vector<std::string>{"t", "v"}));
    EXPECT_GT(d.num_rows, 1000u);
    EXPECT_EQ(d.unreadable_cells, 0u);
}

// numpy.savetxt(header="time,a,b") writes the names as a comment.
TEST(CsvLoader, NamesInACommentAreUsed)
{
    using Names = std::vector<std::string>;
    const spectra::CsvData d =
        spectra::parse_csv_text("# made by a test\n# time,a,b\n0,1,2\n1,2,3\n");
    ASSERT_TRUE(d.error.empty()) << d.error;
    EXPECT_EQ(d.headers, (Names{"time", "a", "b"}));
    EXPECT_EQ(d.num_rows, 2u);
    EXPECT_EQ(d.columns[0], (std::vector<double>{0.0, 1.0}));
    EXPECT_EQ(d.header_line, 2u);
    // Layouts made before the names were read say "Column 2".
    EXPECT_EQ(d.column_before_names("Column 2"), 1u);
    EXPECT_EQ(d.column_before_names("Column 4"), std::string::npos);
    EXPECT_EQ(d.column_before_names("Column 0"), std::string::npos);
    EXPECT_EQ(d.column_before_names("a"), std::string::npos);

    const auto  names = [](const char* text) { return spectra::parse_csv_text(text).headers; };
    const Names none  = {"Column 1", "Column 2", "Column 3"};
    // The separator of the names need not be that of the rows.
    EXPECT_EQ(names("# time a b\n0 1 2\n1 2 3\n"), (Names{"time", "a", "b"}));
    EXPECT_EQ(names("# time a b\n0\t1\t2\n1\t2\t3\n"), (Names{"time", "a", "b"}));
    EXPECT_EQ(names("# time,a,b\n0 1 2\n1 2 3\n"), (Names{"time", "a", "b"}));
    EXPECT_EQ(names("#time, a, b\n0 1 2\n1 2 3\n"), (Names{"time", "a", "b"}));
    EXPECT_EQ(names("//t;a;a\n\n0;1;2\n1;2;3\n"), (Names{"t", "a", "a (2)"}));
    EXPECT_EQ(names("# speed\n1\n2\n"), (Names{"speed"}));
    // Units below the names.
    EXPECT_EQ(names("# t,a,b\n# s,m,m\n0,1,2\n1,2,3\n"), (Names{"t", "a", "b"}));
    EXPECT_EQ(names("# t,a,b\n# [s],[m],[V]\n0,1,2\n1,2,3\n"), (Names{"t", "a", "b"}));
    // Other comments, and rows that are commented out, name nothing.
    EXPECT_EQ(names("# made on Monday\n0,1,2\n1,2,3\n"), none);
    EXPECT_EQ(names("# time,a\n0,1,2\n1,2,3\n"), none);
    EXPECT_EQ(names("# time,,b\n0,1,2\n1,2,3\n"), none);
    EXPECT_EQ(names("# 5,6,7\n0,1,2\n1,2,3\n"), none);
    EXPECT_EQ(names("0,1,2\n# time,a,b\n1,2,3\n"), none);
    EXPECT_EQ(names("# made on Monday\n1\n2\n"), (Names{"Column 1"}));
    // A header row counts more, and the user's choice most.
    EXPECT_EQ(names("# x,y,z\ntime,a,b\n0,1,2\n1,2,3\n"), (Names{"time", "a", "b"}));
    EXPECT_EQ(spectra::parse_csv_text("# time,a,b\n0,1,2\n",
                                      nullptr,
                                      nullptr,
                                      {.header_line = spectra::CsvOptions::NO_HEADER})
                  .headers,
              none);
}

// QA S1-31: repeated column names get a number, so the picker, the legend and
// the Data sidebar can tell the columns apart.
TEST(CsvLoader, DuplicateHeadersAreNumbered)
{
    const spectra::CsvData d =
        spectra::parse_csv_text("t,value,value,value (2),value\n0,1,2,3,4\n1,5,6,7,8\n");
    ASSERT_TRUE(d.error.empty()) << d.error;
    ASSERT_EQ(d.headers.size(), 5u);
    EXPECT_EQ(d.headers[0], "t");
    EXPECT_EQ(d.headers[1], "value");
    EXPECT_EQ(d.headers[2], "value (3)") << "the file already has a \"value (2)\"";
    EXPECT_EQ(d.headers[3], "value (2)");
    EXPECT_EQ(d.headers[4], "value (4)");
    EXPECT_FLOAT_EQ(d.columns[2][1], 6.0f);
}

// Paths are UTF-8 strings, on Windows too, whatever the system's code page is.
TEST(CsvLoader, AFileWithAHebrewNameOpens)
{
    const auto file =
        std::filesystem::temp_directory_path() / u8"spectra_\u05d8\u05d9\u05e1\u05d4.csv";
    std::ofstream(file) << "t,v\n0,1\n1,2\n";
    const std::u8string    utf8 = file.u8string();
    const spectra::CsvData d    = spectra::parse_csv(std::string(utf8.begin(), utf8.end()));
    std::filesystem::remove(file);
    ASSERT_EQ(d.headers.size(), 2u) << d.error;
    EXPECT_EQ(d.headers[1], "v");
}

// ─── Dates that do not start with the year ──────────────────────────────────

namespace
{

// 2024-month-day hh:mm:ss as Unix seconds (days 1..28).
double at_2024(int month, int day, int hour = 0, int minute = 0, double second = 0.0)
{
    static constexpr int BEFORE[] = {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335};
    const int            days     = 19723 + BEFORE[month - 1] + day - 1;   // 19723: 2024-01-01
    return days * 86400.0 + hour * 3600.0 + minute * 60.0 + second;
}

}   // namespace

TEST(CsvDates, DottedDatesAreDayFirst)
{
    const spectra::CsvData d = spectra::parse_csv_text("Zeit;Wert\n"
                                                       "01.02.2024 09:30:00;1,5\n"
                                                       "02.02.2024 9:30:15.250;2,5\n"
                                                       "03.02.2024;3,5\n");
    ASSERT_TRUE(d.error.empty()) << d.error;
    ASSERT_EQ(d.num_cols, 2u);
    EXPECT_TRUE(d.is_datetime(0));
    EXPECT_FALSE(d.column_is_text[0]);
    EXPECT_FALSE(d.ambiguous_date(0));
    EXPECT_EQ(
        d.columns[0],
        (std::vector<double>{at_2024(2, 1, 9, 30), at_2024(2, 2, 9, 30, 15.25), at_2024(2, 3)}));
}

TEST(CsvDates, OneDateSettlesTheWholeColumn)
{
    // The 25th shows the order, also for the rows before it.
    const spectra::CsvData us =
        spectra::parse_csv_text("t,v\n3/4/2024 1:05 PM,1\n3/25/2024 12:00 AM,2\n");
    EXPECT_EQ(us.date_order(0), spectra::CsvDateOrder::MonthFirst);
    EXPECT_FALSE(us.ambiguous_date(0));
    EXPECT_EQ(us.columns[0], (std::vector<double>{at_2024(3, 4, 13, 5), at_2024(3, 25)}));

    const spectra::CsvData eu = spectra::parse_csv_text("t,v\n04/03/2024,1\n25/03/2024,2\n");
    EXPECT_EQ(eu.date_order(0), spectra::CsvDateOrder::DayFirst);
    EXPECT_FALSE(eu.ambiguous_date(0));
    EXPECT_EQ(eu.columns[0], (std::vector<double>{at_2024(3, 4), at_2024(3, 25)}));
}

TEST(CsvDates, DatesThatReadBothWaysAreMarked)
{
    using spectra::CsvDateOrder;
    spectra::CsvData d = spectra::parse_csv_text("t,v\n01/02/2024,1\n02/02/2024,2\n");
    EXPECT_TRUE(d.ambiguous_date(0));
    EXPECT_FALSE(d.ambiguous_date(1));
    EXPECT_EQ(d.date_order(0), CsvDateOrder::MonthFirst);
    EXPECT_EQ(d.columns[0], (std::vector<double>{at_2024(1, 2), at_2024(2, 2)}));

    d = spectra::csv_with_date_order(std::move(d), 0, CsvDateOrder::DayFirst);
    EXPECT_TRUE(d.ambiguous_date(0));
    EXPECT_EQ(d.columns[0], (std::vector<double>{at_2024(2, 1), at_2024(2, 2)}));

    // Read month first these would run backwards: 11 March after 10 April.
    d = spectra::parse_csv_text("t,v\n10/03/2024,1\n11/03/2024,2\n01/04/2024,3\n");
    EXPECT_TRUE(d.ambiguous_date(0));
    EXPECT_EQ(d.date_order(0), CsvDateOrder::DayFirst);
}

TEST(CsvDates, ADateIsNoHeaderAndNoTwoColumns)
{
    const spectra::CsvData rows = spectra::parse_csv_text("13.02.2024;1\n14.02.2024;2\n");
    EXPECT_EQ(rows.num_rows, 2u);
    const spectra::CsvData one =
        spectra::parse_csv_text("13.02.2024 09:30:00\n14.02.2024 09:31:00\n");
    EXPECT_EQ(one.num_cols, 1u);
    EXPECT_EQ(one.num_rows, 2u);
}

TEST(CsvDates, TimesAloneRunPastMidnight)
{
    const spectra::CsvData d =
        spectra::parse_csv_text("t,v\n23:59:59.5,1\n00:00:00.5,2\n00:01,3\n");
    EXPECT_TRUE(d.is_datetime(0));
    EXPECT_EQ(d.columns[0], (std::vector<double>{86399.5, 86400.5, 86460.0}));
}

// Nanoseconds of a clock that runs since boot: 14 digits, some of which could
// be a date and time.  A column of numbers holds no dates.
TEST(CsvDates, NumbersThatCouldBeDatesStayNumbers)
{
    for (const long long first : {10111210000000LL, 20240101000000LL})
    {
        std::string         text = "t_ns,v,back\n";
        std::vector<double> expected;
        for (int i = 0; i < 5000; ++i)
        {
            const long long t = first + i * 20LL;
            expected.push_back(static_cast<double>(t));
            text += std::to_string(t) + "," + std::to_string(i) + "," + std::to_string(t) + ".5\n";
        }
        const spectra::CsvData d = spectra::parse_csv_text(text);
        ASSERT_EQ(d.num_rows, 5000u) << d.error;
        EXPECT_FALSE(d.is_datetime(0)) << first;
        EXPECT_EQ(d.columns[0], expected) << first;
        for (double& t : expected)
            t += 0.5;
        EXPECT_EQ(d.columns[2], expected) << first;
        EXPECT_EQ(spectra::csv_problems(d), "");
    }

    // The last cell decides too, and what stood between stays as it was.
    const spectra::CsvData late = spectra::parse_csv_text(
        "n;v\n20240101000000;1\n;2\n# note\n20240101000001,5;3\nnan;4\n7;5\n");
    ASSERT_EQ(late.num_rows, 5u) << late.error;
    EXPECT_FALSE(late.is_datetime(0));
    EXPECT_EQ(late.columns[0][0], 20240101000000.0);
    EXPECT_TRUE(std::isnan(late.columns[0][1]));
    EXPECT_EQ(late.columns[0][2], 20240101000001.5);
    EXPECT_TRUE(std::isnan(late.columns[0][3]));
    EXPECT_EQ(late.columns[0][4], 7.0);

    // Dates of the year 1011 are none, however well they read.
    const spectra::CsvData old = spectra::parse_csv_text("n\n10111210000000\n10111210000001\n");
    EXPECT_FALSE(old.is_datetime(0));
    EXPECT_EQ(old.columns[0], (std::vector<double>{10111210000000.0, 10111210000001.0}));
}

TEST(CsvDates, CompactTimestampsAreDates)
{
    // With a header, a fraction, empty cells and words for "no value".
    const spectra::CsvData d = spectra::parse_csv_text(
        "stamp,v\n,0\n20240310093015,1\nn/a,2\n20240310093016.250,3\nNaN,4\n,5\n"
        "20240311000000,6\n");
    ASSERT_EQ(d.num_rows, 7u) << d.error;
    EXPECT_TRUE(d.is_datetime(0));
    EXPECT_FALSE(d.is_datetime(1));
    EXPECT_EQ(d.columns[0][1], at_2024(3, 10, 9, 30, 15.0));
    EXPECT_NEAR(d.columns[0][3], at_2024(3, 10, 9, 30, 16.25), 1e-6);
    EXPECT_EQ(d.columns[0][6], at_2024(3, 11));
    for (size_t row : {0u, 2u, 4u, 5u})
        EXPECT_TRUE(std::isnan(d.columns[0][row])) << row;
    EXPECT_EQ(spectra::csv_problems(d), "");

    // Without a header, next to a column of numbers of the same length.
    const spectra::CsvData two =
        spectra::parse_csv_text("20240310093015,20240310093015\n20240310093016,20240310093099\n");
    ASSERT_EQ(two.num_rows, 2u) << two.error;
    EXPECT_TRUE(two.is_datetime(0));
    EXPECT_FALSE(two.is_datetime(1));
    EXPECT_EQ(two.columns[0],
              (std::vector<double>{at_2024(3, 10, 9, 30, 15.0), at_2024(3, 10, 9, 30, 16.0)}));
    EXPECT_EQ(two.columns[1], (std::vector<double>{20240310093015.0, 20240310093099.0}));
}

TEST(CsvLoader, ACancelledParseStopsSoonWithoutData)
{
    std::string text = "t,v\n";
    for (int i = 0; i < 400'000; ++i)
        text += std::to_string(i) + "," + std::to_string(i * 0.5) + "\n";
    std::atomic<float> progress{0.0f};
    std::atomic<bool>  cancel{false};
    auto               parsing = std::async(std::launch::async,
                              [&] { return spectra::parse_csv_text(text, &progress, &cancel); });
    while (progress.load() == 0.0f)
        std::this_thread::yield();
    cancel                   = true;
    const spectra::CsvData d = parsing.get();
    EXPECT_EQ(d.error, "Cancelled");
    EXPECT_EQ(d.num_rows, 0u);
    EXPECT_TRUE(d.columns.empty());
    EXPECT_LT(progress.load(), 1.0f);
}

TEST(CsvDates, CommonSpellings)
{
    const double at_ten = at_2024(1, 15, 10);
    for (const auto& [cell, expected] : std::vector<std::pair<std::string, double>>{
             {"2024-01-15 9:30", at_2024(1, 15, 9, 30)},
             {"2024-01-15T9:30:15.250", at_2024(1, 15, 9, 30, 15.25)},
             {"2024-01-15 9:30 PM", at_2024(1, 15, 21, 30)},
             {"2024-1-5", at_2024(1, 5)},
             {"2024/1/5 10:00", at_2024(1, 5, 10)},
             {"2024-1-15 10:00:00Z", at_ten},
             {"2024-01-15 10:00:00 UTC", at_ten},
             {"2024-01-15 10:00 GMT", at_ten},
             {"2024-01-15 12:00 UTC+02:00", at_ten},
             {"2024-01-15 23:59:60", at_2024(1, 16)},
             {"15 Jan 2024 10:00", at_ten},
             {"15 January 2024 10:00:00", at_ten},
             {"15-Jan-2024 10:00", at_ten},
             {"15-JAN-24 10:00", at_ten},
             {"2024-Jan-15 10:00", at_ten},
             {"\"Jan 15, 2024 10:00\"", at_ten},
             {"Jan 15 2024 10:00 AM", at_ten},
             {"\"Mon, 15 Jan 2024 10:00:00 GMT\"", at_ten},
             {"5 Sept 2024", at_2024(9, 5)},
             {"10:00:00 UTC", 36000.0},
         })
    {
        // Also as the first row: a date is no header.
        const auto d = spectra::parse_csv_text("t,v\n" + cell + ",1\n" + cell + ",2\n");
        const auto n = spectra::parse_csv_text(cell + ",1\n" + cell + ",2\n");
        EXPECT_TRUE(d.is_datetime(0)) << cell;
        EXPECT_FALSE(d.ambiguous_date(0)) << cell;
        EXPECT_EQ(d.columns.at(0), (std::vector<double>{expected, expected})) << cell;
        EXPECT_EQ(n.columns.at(0), (std::vector<double>{expected, expected})) << cell;
    }
    // The mornings of a day, next to its other hours.
    const auto day =
        spectra::parse_csv_text("t,v\n2024-01-15 9:30,1\n2024-01-15 9:45,2\n2024-01-15 10:00,3\n");
    EXPECT_EQ(day.columns[0],
              (std::vector<double>{at_2024(1, 15, 9, 30), at_2024(1, 15, 9, 45), at_ten}));
    EXPECT_EQ(spectra::csv_problems(day), "");
}

TEST(CsvDates, OtherTextIsNoDate)
{
    for (const char* cell : {"31.02.2024",
                             "1.2.3",
                             "10.0.0.12",
                             "25/25/2024",
                             "12:75",
                             "a:b",
                             "2024-13-1",
                             "2024-1",
                             "2024-01-15 25:00",
                             "2024-01-15 9",
                             "2024-01-15 10:00:61",
                             "2024-01-15 10:00 UTX",
                             "31 Feb 2024",
                             "15 Jam 2024",
                             "Jan 2024",
                             "Jan 15",
                             "15 Jan 2024 word",
                             "Marker 5 2024",
                             "1 mar"})
    {
        const auto d = spectra::parse_csv_text(std::string("k,v\n") + cell + ",1\n");
        EXPECT_FALSE(d.plottable(0)) << cell;
    }
}

TEST(CsvLoader, AQuotedFieldMaySpanLines)
{
    TempCsvFile file("time,\"Temp\n(C)\",note\n"
                     "1,10,\"first line\nsecond, line\n\"\"third\"\"\"\n"
                     "2,20,plain\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty()) << data.error;
    ASSERT_EQ(data.num_cols, 3u);
    EXPECT_EQ(data.headers[1], "Temp (C)");
    ASSERT_EQ(data.num_rows, 2u);
    EXPECT_EQ(data.columns[0], (std::vector<double>{1.0, 2.0}));
    EXPECT_EQ(data.columns[1], (std::vector<double>{10.0, 20.0}));
    EXPECT_EQ(data.preview[0][2], "first line second, line \"third\"");
}

TEST(CsvLoader, AStrayQuoteLosesNoRows)
{
    // Inches, a quote in a comment, quotes that are never closed, and a quoted
    // text whose next quote belongs to a later row.
    TempCsvFile file("t,v,note\n"
                     "1,10,5\" pipe\n"
                     "2,20,6\" pipe\n"
                     "# he said \"stop\n"
                     "3,30,\"never closed\n"
                     "4,40,\"closed\"\n"
                     "5,50,\"also open\n"
                     "6,60,end\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty()) << data.error;
    EXPECT_EQ(data.columns[0], (std::vector<double>{1.0, 2.0, 3.0, 4.0, 5.0, 6.0}));
    EXPECT_EQ(data.columns[1], (std::vector<double>{10.0, 20.0, 30.0, 40.0, 50.0, 60.0}));
}

// Oscilloscopes and loggers write their settings above the table.
TEST(CsvLoader, TheTableBelowOtherLinesIsFound)
{
    const std::string rows = "-1e-4,0.5,1\n0,0.6,2\n1e-4,0.7,3\n2e-4,0.8,4\n";
    using Names            = std::vector<std::string>;
    const Names scope      = {"TIME", "CH1", "CH2"};
    const Names numbered   = {"Column 1", "Column 2", "Column 3"};
    struct Case
    {
        std::string text;
        Names       headers;
        size_t      line;   // of the names
        size_t      rows = 4;
    };
    for (const Case& c : std::vector<Case>{
             {"Model,DPO4054\nSample Interval,1e-6\nRecord Length,200\n\nTIME,CH1,CH2\n" + rows,
              scope,
              5},
             {"Exported by Lab 3\nTIME,CH1,CH2\n" + rows, scope, 2},
             {"Lab 3\n" + rows, numbered, 0},
             {"Model,DPO4054\nLength,200\n\n" + rows, numbered, 0},
             // The names may be numbers, or stand above their units.
             {"Spectrometer\n\nwavelength,400,500\n" + rows, {"wavelength", "400", "500"}, 3},
             {"Model,X\nTIME,CH1,CH2\ns,V,V\n" + rows, scope, 2},
             // As many cells as the table.
             {"Model,DPO\nRate,1e-6\nTIME,CH1\n0,1\n1,2\n2,3\n3,4\n", {"TIME", "CH1"}, 3},
             {"Model,DPO\nVertical,Volts\n\nTIME,CH1\n0,1\n1,2\n2,3\n3,4\n", {"TIME", "CH1"}, 4},
             // One row of data only.
             {"Model,DPO4054\nLength,1\nTIME,CH1,CH2\n0,1,2\n", scope, 3, 1},
         })
    {
        for (const std::string separator : {",", ";", "\t"})
        {
            std::string text = c.text;
            for (size_t at = 0; (at = text.find(',', at)) != std::string::npos; ++at)
                text.replace(at, 1, separator);
            const auto d = spectra::parse_csv_text(text);
            EXPECT_EQ(d.error, "") << text;
            EXPECT_EQ(d.headers, c.headers) << text;
            EXPECT_EQ(d.header_line, c.line) << text;
            EXPECT_EQ(d.num_rows, c.rows) << text;
        }
    }

    // A long text says nothing about the separator below it.
    std::string text;
    for (int i = 0; i < 30; ++i)
        text += "Note " + std::to_string(i) + ": probe, cable and load were checked\n";
    text += "t x y\n";
    for (int i = 0; i < 30; ++i)
        text += std::to_string(i) + "  1.5  2\n";
    const auto spaces = spectra::parse_csv_text(text);
    EXPECT_EQ(spaces.headers, (Names{"t", "x", "y"}));
    EXPECT_EQ(spaces.header_line, 31u);
    EXPECT_EQ(spaces.num_rows, 30u);

    // Tables of words and numbers begin with their first line, as they are.
    for (const char* table : {"key,val\nfoo,1\nbar,2\nbaz,3\n",
                              "time,level,msg,code\n1,INFO,a,\n2,WARN,b,\n3,INFO,c,4\n4,,,5\n"
                              "5,,,6\n6,,,7\n",
                              "name,a,b\nfoo,,\nbar,1,2\nbaz,2,3\nqux,3,4\n",
                              "country,1990,1991\nA,1,2\nB,3,4\nC,5,6\n",
                              "a,b\n1,2,3\n4,5,6\n7,8,9\n"})
        EXPECT_EQ(spectra::parse_csv_text(table).header_line, 1u) << table;
}

// The first sample of a file without names may hold a word.
TEST(CsvLoader, AFirstRowWithAWordIsNoHeader)
{
    for (const char* text : {"0,FAIL,0.0\n1,OK,0.5\n2,OK,1.0\n",
                             "0,NA,3\n1,2,3\n2,3,3\n",
                             "0,-,3\n1,2,3\n2,3,3\n",
                             "null,1,3\n1,2,3\n2,3,3\n",
                             "2024-01-01,on,3\n2024-01-02,off,3\n2024-01-03,off,3\n"})
    {
        const auto d = spectra::parse_csv_text(text);
        EXPECT_EQ(d.num_rows, 3u) << text;
        EXPECT_EQ(d.header(0), "Column 1") << text;
        EXPECT_EQ(d.header_line, 0u) << text;
    }
    // Names that look like that are still names.
    for (const char* text : {"1,b,c\n1,2,3\n2,3,3\n", "NA,b\n1,2\n2,3\n", ",a,b\n0,1,2\n1,2,3\n"})
        EXPECT_EQ(spectra::parse_csv_text(text).header_line, 1u) << text;
}

TEST(CsvLoader, HeaderSeparatorAndDecimalSignCanBeChosen)
{
    using spectra::CsvOptions;
    const auto read = [](const std::string& text, const CsvOptions& options)
    { return spectra::parse_csv_text(text, nullptr, nullptr, options); };
    const std::string text = "site,1\n\n# t,v\nstart,0\n0,1\n1,2\n";
    auto              d    = read(text, {.header_line = 4});
    EXPECT_EQ(d.headers, (std::vector<std::string>{"start", "0"}));
    EXPECT_EQ(d.num_rows, 2u);
    EXPECT_EQ(d.options, (CsvOptions{.header_line = 4}));
    d = read(text, {.header_line = 3});   // a comment
    EXPECT_EQ(d.headers, (std::vector<std::string>{"t", "v"}));
    EXPECT_EQ(d.header_line, 3u);
    EXPECT_EQ(d.num_rows, 3u);
    d = read("FAIL,0\nOK,1\n", {.header_line = CsvOptions::NO_HEADER});
    EXPECT_EQ(d.num_rows, 2u);
    EXPECT_EQ(d.header(1), "Column 2");
    EXPECT_NE(read(text, {.header_line = 9}).error, "");
    // The lines to choose from.
    using Line = std::pair<size_t, std::string>;
    EXPECT_EQ(d.first_lines, (std::vector<Line>{{1, "FAIL,0"}, {2, "OK,1"}}));
    EXPECT_EQ(read(text, {}).first_lines.at(1), (Line{3, "# t,v"}));

    d = read("a|b;c\n1|2;3\n", {.separator = '|'});
    EXPECT_EQ(d.headers, (std::vector<std::string>{"a", "b;c"}));

    const std::string money = "a;b;c;d;e\n1.234;1.234,5;-12.345.678;1,5;1.23\n";
    d                       = read(money, {.decimal = ','});
    const auto cell         = [&](size_t c) { return d.columns.at(c).at(0); };
    EXPECT_EQ(cell(0), 1234.0);
    EXPECT_EQ(cell(1), 1234.5);
    EXPECT_EQ(cell(2), -12345678.0);
    EXPECT_EQ(cell(3), 1.5);
    EXPECT_TRUE(d.holds_words(4));
    d = read(money, {});
    EXPECT_EQ(cell(0), 1.234);
    EXPECT_EQ(cell(3), 1.5);
    d = read("a;b;c\n1,234;1,234.5e3;1,5\n", {.decimal = '.'});
    EXPECT_EQ(cell(0), 1234.0);
    EXPECT_EQ(cell(1), 1234500.0);
    EXPECT_TRUE(d.holds_words(2));

    // For the layout that names the file.
    for (const CsvOptions& o : {CsvOptions{},
                                CsvOptions{.header_line = 0, .separator = '\t', .decimal = ','},
                                CsvOptions{.header_line = 12, .separator = ' ', .decimal = '.'}})
        EXPECT_EQ(spectra::csv_options_from_text(csv_options_text(o)), o) << csv_options_text(o);
    EXPECT_EQ(csv_options_text(CsvOptions{}), "");
    EXPECT_EQ(spectra::csv_options_from_text("header:x;foo;separator:dot;:;decimal"), CsvOptions{});
}

// A file of some MB is read in pieces at once.  Nothing may depend on where it
// is cut.
TEST(CsvLoader, ALargeFileReadsLikeASmallOne)
{
    constexpr int       ROWS = 300'000;
    std::string         text = "t,v,day,clock,stamp,note\n";
    std::vector<double> t;
    std::vector<double> v;
    std::vector<double> day;
    std::vector<double> clock;
    std::vector<double> stamp;
    const double        nan = std::numeric_limits<double>::quiet_NaN();
    for (int i = 0; i < ROWS; ++i)
    {
        if (i % 1000 == 7)
            text += "\n# a comment\n";
        t.push_back(i * 0.25);
        v.push_back(i % 5 == 3 ? nan : -i / 1000.0);
        // Both ways, but for the last one.
        const int d = i == ROWS - 1 ? 13 : i % 12 + 1;
        day.push_back(at_2024(3, d));
        const int s = i % 86400;
        clock.push_back(i);
        // Digits that a number in the last row makes numbers.
        stamp.push_back(i == ROWS - 1 ? 5.0 : 20240101000000.0 + s % 60);
        text += std::format("{},{},{}/03/2024,{:02}:{:02}:{:02},{:.0f},{}\n",
                            t.back(),
                            i % 5 == 3 ? "NA" : std::format("{:.3f}", v.back()),
                            d,
                            s / 3600,
                            s / 60 % 60,
                            s % 60,
                            stamp.back(),
                            i == 200'000 ? "x,too,many" : "ok");
    }
    const auto same = [](const std::vector<double>& a, const std::vector<double>& b)
    {
        for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
            if (a[i] != b[i] && !(std::isnan(a[i]) && std::isnan(b[i])))
                return "row " + std::to_string(i) + ": " + std::to_string(a[i]) + " and "
                       + std::to_string(b[i]);
        return a.size() == b.size() ? std::string{} : "other number of rows";
    };
    const auto d = spectra::parse_csv_text(text);
    ASSERT_EQ(d.error, "");
    EXPECT_EQ(d.num_rows, static_cast<size_t>(ROWS));
    EXPECT_EQ(same(d.columns[0], t), "");
    EXPECT_EQ(same(d.columns[1], v), "");
    EXPECT_EQ(same(d.columns[2], day), "");
    EXPECT_EQ(d.date_order(2), spectra::CsvDateOrder::DayFirst);
    EXPECT_FALSE(d.ambiguous_date(2));
    EXPECT_EQ(same(d.columns[3], clock), "");
    EXPECT_FALSE(d.is_datetime(4));
    EXPECT_EQ(same(d.columns[4], stamp), "");
    EXPECT_FALSE(d.plottable(5));
    EXPECT_EQ(d.preview.size(), 8u);
    EXPECT_EQ(d.long_rows, 1u);
    EXPECT_EQ(d.first_long_line, 1u + 200'001u + 2 * 200u);
    EXPECT_EQ(d.unreadable_cells, 0u);

    // A field with many lines, wherever the cut is.
    std::string notes = "v,note\n";
    for (int i = 0; i < 100; ++i)
    {
        notes += std::to_string(i) + ",\"";
        for (int line = 0; line < 3000; ++line)
            notes += "1,2 of the text\n";
        notes += "\"\n";
    }
    const auto quoted = spectra::parse_csv_text(notes);
    EXPECT_EQ(quoted.num_rows, 100u);
    EXPECT_EQ(quoted.columns[0].back(), 99.0);

    // The first row decides that digits are no date, and so what a time is.
    std::string digits = "a,b\n7,1\n";
    for (int i = 0; i < 200'000; ++i)
        digits += i % 2 == 0 ? "20240101000000,1\n" : "10:30,1\n";
    const auto mixed = spectra::parse_csv_text(digits);
    EXPECT_EQ(mixed.columns[0][1], 20240101000000.0);
    EXPECT_EQ(mixed.columns[0].back(), 37800.0);
}

// A header with many names over many rows of one value.
TEST(CsvLoader, AFileThatIsNoTableTakesLittleMemory)
{
    std::string text;
    for (int i = 0; i < 20'000; ++i)
        text += "c" + std::to_string(i) + ",";
    text += "end\n";
    for (int i = 0; i < 20'000; ++i)
        text += "1\n";
    const auto d = spectra::parse_csv_text(text);
    EXPECT_NE(d.error.find("far fewer cells"), std::string::npos) << d.error;
    EXPECT_TRUE(d.columns.empty());
}

TEST(CsvLoader, NumbersDoNotDependOnTheLocale)
{
    const std::string before = std::setlocale(LC_NUMERIC, nullptr);
    bool              found  = false;
    for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "de-DE", "fr_FR.UTF-8"})
        found = found || std::setlocale(LC_NUMERIC, name) != nullptr;
    if (!found)
        GTEST_SKIP() << "no locale with a decimal comma installed";

    TempCsvFile            file("t,v\n0.5,1.25e3\n1.5,-2.5\n");
    const spectra::CsvData data = spectra::parse_csv(file.path());
    std::setlocale(LC_NUMERIC, before.c_str());

    ASSERT_TRUE(data.error.empty()) << data.error;
    EXPECT_EQ(data.columns[0], (std::vector<double>{0.5, 1.5}));
    EXPECT_EQ(data.columns[1], (std::vector<double>{1250.0, -2.5}));
}

// Cells that are no numbers become gaps: the user is told how many and where.
TEST(CsvProblems, BadCellsAndLongRowsAreCounted)
{
    const auto good = spectra::parse_csv_text("t,v\n0,1\n1,\n2,NA\n3,4,\n");
    EXPECT_EQ(good.unreadable_cells, 0u) << "empty cells and NA say themselves that they are none";
    EXPECT_EQ(good.long_rows, 0u);
    EXPECT_EQ(spectra::csv_problems(good), "");

    // Line numbers are those of the file, comments and blank lines included.
    const auto bad = spectra::parse_csv_text(
        "# log\n\nt,v,name\n0,1,a\n1,oops,b\n#### broken ####,,\n3,4,d,9,9\n4,5,e\n5,x7,f\n");
    EXPECT_EQ(bad.num_rows, 5u);
    EXPECT_EQ(bad.unreadable_cells, 2u) << "words in a text column are not an error";
    EXPECT_EQ(bad.first_unreadable_line, 5u);
    EXPECT_EQ(bad.long_rows, 1u);
    EXPECT_EQ(bad.first_long_line, 7u);
    EXPECT_EQ(spectra::csv_problems(bad),
              "2 cells are not a number and left as gaps (first in line 5). 1 row has more cells "
              "than there are columns (line 7): the rest is ignored.");
}

// ─── Columns of words ────────────────────────────────────────────────────────

namespace
{

// The words of a column row by row, "" for a gap.
std::vector<std::string> words_of(const spectra::CsvData& d, size_t column)
{
    std::vector<std::string> out;
    for (const double v : d.columns[column])
        out.push_back(std::isnan(v) ? "" : d.column_words[column][static_cast<size_t>(v)]);
    return out;
}

}   // namespace

TEST(CsvLoaderWords, ATextColumnKeepsItsWords)
{
    const auto d = spectra::parse_csv_text("t,state,v\n"
                                           "0,OK,1\n"
                                           "1,\"WARN, hot\",2\n"
                                           "2,,3\n"
                                           "3,NaN,4\n"
                                           "4,None,5\n"
                                           "5,OK,6\n"
                                           "6\n");
    ASSERT_TRUE(d.error.empty()) << d.error;
    EXPECT_TRUE(d.has_states(1));
    EXPECT_FALSE(d.has_states(0));
    EXPECT_FALSE(d.plottable(1));
    EXPECT_EQ(d.blocked_reason(1), "");
    EXPECT_EQ(d.column_words[1], (std::vector<std::string>{"OK", "WARN, hot", "None"}));
    EXPECT_EQ(words_of(d, 1),
              (std::vector<std::string>{"OK", "WARN, hot", "", "", "None", "OK", ""}));
    EXPECT_EQ(d.unreadable_cells, 0u);
}

TEST(CsvLoaderWords, TheFewNumbersOfATextColumnAreWordsToo)
{
    const auto d = spectra::parse_csv_text("t,code\n0,A1\n1,7\n2,B2\n3,A1\n");
    ASSERT_TRUE(d.has_states(1));
    EXPECT_EQ(words_of(d, 1), (std::vector<std::string>{"A1", "7", "B2", "A1"}));
    // Mostly numbers: the words are gaps, as before.
    const auto n = spectra::parse_csv_text("t,v\n0,1\n1,ERR\n2,3\n3,4\n");
    EXPECT_FALSE(n.has_states(1));
    EXPECT_TRUE(n.plottable(1));
    EXPECT_TRUE(std::isnan(n.columns[1][1]));
}

TEST(CsvLoaderWords, TooManyDifferentTextsAreSaid)
{
    std::string text = "t,name,state,empty\n";
    for (int i = 0; i < 65; ++i)
        text +=
            std::to_string(i) + ",id" + std::to_string(i) + ",s" + std::to_string(i % 64) + ",\n";
    const auto d = spectra::parse_csv_text(text);
    EXPECT_FALSE(d.has_states(1));
    EXPECT_TRUE(d.holds_words(1));
    EXPECT_EQ(d.blocked_reason(1),
              "This column has more than 64 different texts, too many to plot as states");
    EXPECT_TRUE(std::isnan(d.columns[1][0]));
    EXPECT_TRUE(d.has_states(2)) << "64 are not too many";
    EXPECT_EQ(d.column_words[2].size(), 64u);
    EXPECT_EQ(d.blocked_reason(3), "This column is empty");
    EXPECT_EQ(d.blocked_reason(0), "");
}

// Read in pieces side by side: each meets the words in an order of its own.
TEST(CsvLoaderWords, AFileReadInPiecesHasOneListOfWords)
{
    const std::vector<std::string> names = {"IDLE", "RUN", "FAULT", "", "STOP"};
    std::string                    text  = "t,state,many\n";
    std::vector<std::string>       expected;
    for (int i = 0; text.size() < 5 * 1024 * 1024; ++i)
    {
        const std::string& name = names[static_cast<size_t>(i / 9973) % names.size()];
        text += std::to_string(i) + "," + name + ",n" + std::to_string(i / 3000) + "\n";
        expected.push_back(name);
    }
    const auto d = spectra::parse_csv_text(text);
    ASSERT_EQ(d.num_rows, expected.size());
    ASSERT_TRUE(d.has_states(1));
    EXPECT_EQ(d.column_words[1], (std::vector<std::string>{"IDLE", "RUN", "FAULT", "STOP"}));
    EXPECT_TRUE(words_of(d, 1) == expected);
    // No piece has too many, all together have.
    EXPECT_FALSE(d.has_states(2));
    EXPECT_TRUE(d.holds_words(2));
}

// ─── Units in the row under the names ────────────────────────────────────────

TEST(CsvLoader, ARowOfUnitsUnderTheNamesIsNoData)
{
    using Names  = std::vector<std::string>;
    using Values = std::vector<double>;
    struct Case
    {
        std::string text;
        Names       headers;
        Names       units;
        Values      first;   // column
        Values      last;
        std::string options = "";
    };
    const double      nan    = std::nan("");
    const std::string degree = "\xC2\xB0";
    for (const Case& c : std::vector<Case>{
             // An oscilloscope.
             {"Model,DPO4054\nSample Interval,1e-6\n\nTIME,CH1\n(s),(V)\n0,1.5\n1,2.5\n",
              {"TIME", "CH1"},
              {"s", "V"},
              {0, 1},
              {1.5, 2.5}},
             // A logger with a decimal comma, in UTF-8 and in Windows-1252.
             {"zeit;temp\r\ns;" + degree + "C\r\n0,0;21,5\r\n0,1;21,6\r\n",
              {"zeit", "temp"},
              {"s", degree + "C"},
              {0.0, 0.1},
              {21.5, 21.6}},
             {"zeit;temp\ns;\xB0"
              "C\n0,0;21,5\n0,1;21,6\n",
              {"zeit", "temp"},
              {"s", degree + "C"},
              {0.0, 0.1},
              {21.5, 21.6}},
             // Read as the user said.
             {"Logger 7\nt\tp\n[ms]\t[kPa]\n0\t1\n1\t2\n",
              {"t", "p"},
              {"ms", "kPa"},
              {0, 1},
              {1, 2},
              "header:2;separator:tab"},
             // No unit for words, and none for a ratio.
             {"t;gain;state\ns;-;\n0;5;OK\n1;6;SAT\n",
              {"t", "gain", "state"},
              {"s", "", ""},
              {0, 1},
              {0, 1}},
             // A sensor that starts late, and one that fails.
             {"t,a,b\ns,V,A\n0,,1\n1,,FAIL\n", {"t", "a", "b"}, {"s", "V", "A"}, {0, 1}, {1, nan}},
             {"v\nmV\n1\n2\n", {"v"}, {"mV"}, {1, 2}, {1, 2}},
             {"\"t\",\"v\",\n\"s\",\"(m)/(s)\",\n\n0,1,\n",
              {"t", "v", ""},
              {"s", "(m)/(s)", ""},
              {0},
              {nan}},
         })
    {
        SCOPED_TRACE(c.text);
        const auto d = spectra::parse_csv_text(c.text,
                                               nullptr,
                                               nullptr,
                                               spectra::csv_options_from_text(c.options));
        ASSERT_EQ(d.error, "");
        EXPECT_EQ(d.headers, c.headers);
        EXPECT_EQ(d.units, c.units);
        ASSERT_EQ(d.num_rows, c.first.size());
        for (size_t r = 0; r < d.num_rows; ++r)
        {
            EXPECT_EQ(d.columns.front()[r], c.first[r]);
            EXPECT_TRUE(d.columns.back()[r] == c.last[r] || std::isnan(c.last[r]))
                << d.columns.back()[r];
        }
        EXPECT_EQ(d.preview.size(), d.num_rows);
        EXPECT_EQ(d.unreadable_cells, c.text.find("FAIL") == std::string::npos ? 0u : 1u);
        EXPECT_EQ(d.first_unreadable_line, c.text.find("FAIL") == std::string::npos ? 0u : 4u);
    }
}

// What is no row of units is data, whatever it holds.
TEST(CsvLoader, OnlyWordsAboveNumbersAreUnits)
{
    for (const std::string text : {
             "t,state\n0,OK\n1,SAT\n2,OK\n",
             "t,state,v\n,OK,\n1,SAT,2\n2,OK,3\n",
             "t,mode\ns,text\n0,AUTO\n1,MAN\n",
             "name,score\nAnna,\nBen,3\nCarl,4\n",
             "t,a,b\n0,,\n1,,2\n2,3,4\n",
             "t,a,b\n,,\n1,,2\n2,3,4\n",
             "t,v\nNA,NA\n1,2\n2,3\n",
             "t,v\ns,5\n1,2\n2,3\n",
             // The word comes again.
             "t,v\nSAT,SAT\n1,2\n2,SAT\n3,4\n",
             "t,v\ns,V\nlow,high\n1,2\n2,3\n3,4\n",
             "t,v\nstarted by hand after lunch,\n1,2\n2,3\n",
         })
    {
        SCOPED_TRACE(text);
        const auto d = spectra::parse_csv_text(text);
        ASSERT_EQ(d.error, "");
        EXPECT_EQ(d.header_line, 1u);
        EXPECT_TRUE(d.units.empty());
        EXPECT_EQ(d.num_rows, static_cast<size_t>(std::count(text.begin(), text.end(), '\n')) - 1);
    }
    // There are no names.
    const auto d = spectra::parse_csv_text("s,V\n0,1\n1,2\n",
                                           nullptr,
                                           nullptr,
                                           {.header_line = spectra::CsvOptions::NO_HEADER});
    EXPECT_TRUE(d.units.empty());
    EXPECT_EQ(d.num_rows, 3u);
}

// ─── A file that grows ───────────────────────────────────────────────────────

namespace
{

void expect_same_table(const spectra::CsvData& got, const spectra::CsvData& want)
{
    EXPECT_EQ(got.error, want.error);
    EXPECT_EQ(got.headers, want.headers);
    EXPECT_EQ(got.units, want.units);
    EXPECT_EQ(got.delimiter, want.delimiter);
    ASSERT_EQ(got.num_rows, want.num_rows);
    ASSERT_EQ(got.num_cols, want.num_cols);
    EXPECT_EQ(got.column_is_datetime, want.column_is_datetime);
    EXPECT_EQ(got.column_date_order, want.column_date_order);
    EXPECT_EQ(got.column_date_ambiguous, want.column_date_ambiguous);
    EXPECT_EQ(got.column_is_text, want.column_is_text);
    EXPECT_EQ(got.column_has_zone, want.column_has_zone);
    EXPECT_EQ(got.column_words, want.column_words);
    EXPECT_EQ(got.column_many_words, want.column_many_words);
    EXPECT_EQ(got.unreadable_cells, want.unreadable_cells);
    EXPECT_EQ(got.first_unreadable_line, want.first_unreadable_line);
    EXPECT_EQ(got.long_rows, want.long_rows);
    EXPECT_EQ(got.first_long_line, want.first_long_line);
    for (size_t c = 0; c < want.num_cols; ++c)
    {
        ASSERT_EQ(got.columns[c].size(), want.num_rows);
        for (size_t r = 0; r < want.num_rows; ++r)
        {
            const double a = got.columns[c][r];
            const double b = want.columns[c][r];
            ASSERT_TRUE(a == b || (std::isnan(a) && std::isnan(b)))
                << "column " << c << ", row " << r << ": " << a << " instead of " << b;
        }
    }
}

// A file that is written in pieces, read after each of them.
struct GrowingFile
{
    spectra::CsvTail tail{};
    spectra::CsvData data{};
    std::string      text{};
    size_t           read       = 0;
    int              read_again = 0;   // the whole of it, after the first time

    void write(std::string_view more, bool ended = false)
    {
        text += more;
        if (data.num_rows > 0)
        {
            if (const auto rows = tail.more(std::string_view(text).substr(read), ended))
            {
                EXPECT_EQ(rows->rows_before, data.num_rows);
                csv_add_rows(data, *rows);
                read += tail.taken();
                return;
            }
            ++read_again;
        }
        data = tail.start(text, ended);
        read = tail.taken();
    }
};

// Writes `text` in pieces that end anywhere.
GrowingFile write_in_pieces(const std::string& text, unsigned seed, size_t largest)
{
    std::mt19937 random(seed);
    GrowingFile  file;
    for (size_t at = 0; at < text.size();)
    {
        const size_t n = std::min(text.size() - at, 1 + random() % largest);
        at += n;
        file.write(std::string_view(text).substr(at - n, n), at == text.size());
    }
    return file;
}

std::string many_rows(int rows, const std::function<std::string(int)>& row)
{
    std::string out;
    for (int i = 0; i < rows; ++i)
        out += row(i);
    return out;
}

}   // namespace

TEST(CsvTail, RowsThatComeLaterReadAsInTheWholeFile)
{
    const auto two = [](int n) { return std::format("{:02}", n); };
    // After each: how often the whole file has to be read again, at most.
    const std::vector<std::pair<std::string, int>> files = {
        {"t,a,b\n"
             + many_rows(700, [](int i) { return std::format("{},{},{}\n", i * 0.1, i, -i); }),
         0},
        // Windows line ends, a separator at the end, empty cells, comments.
        {"t;a;b;\r\n"
             + many_rows(600,
                         [](int i)
                         {
                             return (i % 50 == 7 ? std::string("# note\r\n\r\n") : std::string())
                                    + std::format("{};{},5;{};\r\n", i, i, i % 3 ? "NA" : "");
                         }),
         0},
        // Quoted fields with separators, quotes and line ends in them.
        {"t,note,v\n"
             + many_rows(500,
                         [](int i)
                         { return std::format("{},\"a, \"\"b\"\"\n{}\",{}\n", i, i, i * 2); }),
         0},
        // Text turns up in a column of numbers, and the other way round.
        {"t,v,late\n"
             + many_rows(900,
                         [](int i)
                         {
                             return std::format("{},{},{}\n",
                                                i,
                                                i < 300 ? std::to_string(i) : "broken",
                                                i < 500 ? "" : std::to_string(i));
                         }),
         0},
        // Times that pass midnight, twice.
        {"clock,v\n"
             + many_rows(700,
                         [&](int i)
                         {
                             const int m = (22 * 60 + i * 5) % 1440;
                             return two(m / 60) + ":" + two(m % 60) + "," + std::to_string(i)
                                    + "\n";
                         }),
         0},
        // ... and go back later: then none of them is of the next day.
        {"clock,v\n"
             + many_rows(700,
                         [&](int i)
                         {
                             const int m = i == 600 ? 0 : (22 * 60 + i) % 1440;
                             return two(m / 60) + ":" + two(m % 60) + "," + std::to_string(i)
                                    + "\n";
                         }),
         1},
        // Numbers first, then times, which pass midnight before they are the most.
        {"x,v\n"
             + many_rows(900,
                         [&](int i)
                         {
                             const int m = (22 * 60 + i - 250) % 1440;
                             return (i < 250 ? std::to_string(i) : two(m / 60) + ":" + two(m % 60))
                                    + "," + std::to_string(i) + "\n";
                         }),
         1},
        // Dates that read both ways until the 13th.
        {"date,v\n"
             + many_rows(700,
                         [&](int i) {
                             return two(1 + i / 30) + "/02/2024 " + two(i % 30 / 2) + ":00,"
                                    + std::to_string(i) + "\n";
                         }),
         1},
        // Digits that look like dates, then a number.
        {"id,v\n"
             + many_rows(600,
                         [&](int i)
                         {
                             return (i < 400 ? "202403100930" + two(i % 60) : std::to_string(i))
                                    + "," + std::to_string(i) + "\n";
                         }),
         1},
        // States, a new one now and then, also from numbers; gaps; ids without end.
        {"t,state,code,id\n"
             + many_rows(900,
                         [](int i)
                         {
                             return std::format(
                                 "{},{},{},n{}\n",
                                 i,
                                 i % 90 == 5 ? std::string("NaN") : "s" + std::to_string(i / 40),
                                 i % 5 == 3 ? std::to_string(i % 7) : "E1",
                                 i / 8);
                         }),
         1},
        // Words that turn into numbers, mostly.
        {"t,v\n"
             + many_rows(900,
                         [](int i) {
                             return std::format("{},{}\n", i, i < 300 ? "wait" : std::to_string(i));
                         }),
         1},
        // Excel's marker, no names, rows with too many cells.
        {"\xEF\xBB\xBF"
             + many_rows(500,
                         [](int i) {
                             return std::format("{}\t{}{}\n", i, i, i % 100 == 99 ? "\t9\t9" : "");
                         }),
         0},
        // Windows-1252 text.
        {"t,Temp \xB0"
         "C,site\n"
             + many_rows(500, [](int i) { return std::format("{},{},K\xF6ln\n", i, i * 0.5); }),
         0},
        // Lines above the table, no line end after the last row.
        {"Model X\nSerial 5\n\nt,v\n"
             + many_rows(400, [](int i) { return std::format("{},{}\n", i, i); }) + "400,40",
         1},
        // Units under the names.
        {"zeit;temp;state\r\ns;\xB0"
         "C;\r\n"
             + many_rows(600, [](int i) { return std::format("{},5;{};s{}\r\n", i, i, i / 40); }),
         0},
        {"Model,X\nLength,600\n\nTIME,CH1\n(s),(V)\n"
             + many_rows(600, [](int i) { return std::format("{},{}\n", i, i); }),
         1},
        // What looked like a unit was the first of many words.
        {"t,v\ns,V\n"
             + many_rows(600,
                         [](int i) {
                             return std::format("{},{}\n", i, i < 20 ? "" : i % 2 ? "ON" : "OFF");
                         }),
         1},
    };
    for (size_t f = 0; f < files.size(); ++f)
    {
        const spectra::CsvData want = spectra::parse_csv_text(files[f].first);
        ASSERT_EQ(want.error, "") << "file " << f;
        for (const size_t largest : {7u, 400u, 5000u, 100000u})
        {
            SCOPED_TRACE("file " + std::to_string(f) + " in pieces of up to "
                         + std::to_string(largest));
            const GrowingFile file =
                write_in_pieces(files[f].first, static_cast<unsigned>(f + largest), largest);
            expect_same_table(file.data, want);
            EXPECT_EQ(file.read, file.text.size());
            // A piece that has all rows but no names yet may start it over.
            if (largest >= 400)
            {
                EXPECT_LE(file.read_again, files[f].second + 1);
            }
        }
    }
}

// The first rows, which are always looked at, end above the names here.
TEST(CsvTail, UnitsAreFoundBelowALongText)
{
    const spectra::CsvOptions options{.header_line = 241, .separator = ','};
    const std::string         names =
        many_rows(240, [](int i) { return std::format("note {}\n", i); }) + "t,v\ns,V\n";
    const auto rows = [](int from, int to, const std::string& v)
    {
        std::string out;
        for (int i = from; i < to; ++i)
            out += std::format("{},{}\n", i, v.empty() ? std::to_string(i) : v);
        return out;
    };
    for (const std::string v : {"", "ON"})
    {
        GrowingFile file{.tail = spectra::CsvTail(options)};
        file.write(names);
        EXPECT_EQ(file.data.error, "No numeric values found");
        file.write("0,\n1,\n");
        EXPECT_EQ(file.data.units, (std::vector<std::string>{"s", "V"}));
        EXPECT_EQ(file.data.num_rows, 2u);
        for (int i = 2; i < 300; i += 7)
            file.write(rows(i, i + 7, v));
        expect_same_table(file.data, spectra::parse_csv_text(file.text, nullptr, nullptr, options));
        EXPECT_EQ(file.data.units.empty(), !v.empty());
        EXPECT_EQ(file.tail.data_start(),
                  v.empty() ? names.size() : names.size() - std::string("s,V\n").size());
    }
}

TEST(CsvTail, RowsWaitUntilTheyAreComplete)
{
    GrowingFile file;
    file.write("time,val");
    EXPECT_NE(file.data.error, "") << "the names are not complete";
    EXPECT_EQ(file.read, 0u);
    file.write("ue\r");
    file.write("\n1,10\r\n2,2");
    ASSERT_EQ(file.data.error, "");
    EXPECT_EQ(file.data.headers, (std::vector<std::string>{"time", "value"}));
    EXPECT_EQ(file.data.columns[1], std::vector<double>{10}) << "2 is the start of 25";
    file.write("5\r");
    EXPECT_EQ(file.data.num_rows, 1u);
    file.write("\n");
    EXPECT_EQ(file.data.columns[1], (std::vector<double>{10, 25}));
    // At the end of the input nothing comes after the last row.
    file.write("3,30", true);
    EXPECT_EQ(file.data.columns[1], (std::vector<double>{10, 25, 30}));
}

// Where a file ends that is just being written, the names of its columns too.
TEST(CsvTail, TheFirstRowsAreReadUpToTheLastCompleteOne)
{
    const std::vector<std::vector<std::string>> files = {
        {"\"time,\ns\",note,v\n", "0,\"a\nb\",1\n", "1,\"c;\n;d\n\",2\n", "2,e,3\n"},
        // The start of the last row has as many cells as the title.
        {"\"run 1,\"\n", "65,88\n", "\"x\n\",62\n"},
    };
    for (const auto& lines : files)
    {
        std::string text;
        for (const std::string& line : lines)
            text += line;
        for (size_t n = 1; n <= text.size(); ++n)
        {
            SCOPED_TRACE(text.substr(0, n));
            std::string complete;
            for (const std::string& line : lines)
            {
                if (complete.size() + line.size() > n)
                    break;
                complete += line;
            }
            spectra::CsvTail       tail{};
            const spectra::CsvData got  = tail.start(text.substr(0, n), false);
            const spectra::CsvData want = spectra::parse_csv_text(complete);
            ASSERT_EQ(got.error.empty(), want.error.empty()) << got.error << want.error;
            if (want.error.empty())
            {
                expect_same_table(got, want);
                EXPECT_EQ(tail.taken(), complete.size());
            }
        }
    }
}

TEST(CsvTail, AQuotedFieldThatGoesOnIsNoRowYet)
{
    std::string text = "t,note\n" + many_rows(300, [](int i) { return std::format("{},x\n", i); });
    GrowingFile file;
    file.write(text);
    ASSERT_EQ(file.data.num_rows, 300u);
    file.write("300,\"first line\n");
    file.write("301,not a row\n");
    EXPECT_EQ(file.data.num_rows, 300u);
    file.write("last line\"\n301,y\n");
    EXPECT_EQ(file.data.num_rows, 302u);
    EXPECT_EQ(file.data.columns[0].back(), 301.0);
    EXPECT_EQ(file.read_again, 0);
}

// Half a character may be missing at its end, and its bytes are counted otherwise.
TEST(CsvTail, Utf16IsNotFollowed)
{
    using namespace std::string_view_literals;
    spectra::CsvTail tail{};
    EXPECT_NE(tail.start("\xFF\xFEt\0\n\0"sv, true).error.find("UTF-16"), std::string::npos);
    EXPECT_NE(tail.start("\xFE\xFF\0t\0\n"sv, true).error.find("UTF-16"), std::string::npos);
    EXPECT_EQ(tail.taken(), 0u);
}

TEST(CsvTail, OldRowsCanGo)
{
    spectra::CsvData data = spectra::parse_csv_text("t,v\n0,5\n1,6\n2,7\n");
    csv_drop_rows(data, 2);
    EXPECT_EQ(data.num_rows, 1u);
    EXPECT_EQ(data.rows_before, 2u);
    EXPECT_EQ(data.columns[1], std::vector<double>{7});
    csv_drop_rows(data, 5);
    EXPECT_EQ(data.num_rows, 0u);
    EXPECT_EQ(data.rows_before, 3u);
}
