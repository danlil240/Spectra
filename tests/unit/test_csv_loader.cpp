#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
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

TEST(CsvLoader, ParsesDatetimeColumnAsRelativeSeconds)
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
    EXPECT_NEAR(data.columns[0][0], 0.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][1], 1.5f, 1e-5f);
    EXPECT_NEAR(data.columns[0][2], 3.0f, 1e-5f);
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
    EXPECT_NEAR(data.columns[0][0], 0.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][1], 2.0f, 1e-5f);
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
    EXPECT_NEAR(data.columns[0][0], 0.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][1], 1.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][2], 2.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][3], 3.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][4], 4.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][5], 4.281586f, 1e-5f);
}

TEST(CsvLoader, PreservesLargeNumericTimestampsViaColumnOffset)
{
    // Epoch-style timestamps (~1.7e9) exceed float's ~7-digit precision.
    // The loader stores them as small relative floats plus a double base in
    // column_offsets, so the absolute value is fully recoverable.
    TempCsvFile file("ros_time_s,value\n"
                     "1783350621.752999,1\n"
                     "1783350621.772817,2\n"
                     "1783350621.792635,3\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.num_cols, 2u);
    ASSERT_EQ(data.num_rows, 3u);
    ASSERT_EQ(data.columns[0].size(), 3u);
    ASSERT_EQ(data.column_offsets.size(), 2u);
    // Base offset holds the first absolute value at double precision
    EXPECT_NEAR(data.column_offsets[0], 1783350621.752999, 1e-6);
    // Stored floats are relative: first value 0, sub-second diffs preserved
    EXPECT_NEAR(data.columns[0][0], 0.0f, 1e-4f);
    EXPECT_NEAR(data.columns[0][1], 0.019818f, 1e-4f);
    EXPECT_NEAR(data.columns[0][2], 0.039636f, 1e-4f);
    // Absolute value round-trips: offset + float ≈ original
    EXPECT_NEAR(data.column_offsets[0] + static_cast<double>(data.columns[0][2]),
                1783350621.792635,
                1e-4);
    // Y column unaffected (small values, zero offset)
    EXPECT_EQ(data.column_offsets[1], 0.0);
    EXPECT_FLOAT_EQ(data.columns[1][0], 1.0f);
    EXPECT_FLOAT_EQ(data.columns[1][1], 2.0f);
    EXPECT_FLOAT_EQ(data.columns[1][2], 3.0f);
}

TEST(CsvLoader, DatetimeColumnRecordsEpochBaseInColumnOffsets)
{
    TempCsvFile file("time,value\n"
                     "2026-03-15T20:47:00Z,1\n"
                     "2026-03-15T20:47:01.500Z,2\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    ASSERT_EQ(data.column_offsets.size(), 2u);
    // Base is the epoch seconds of the first datetime (non-zero)
    EXPECT_GT(data.column_offsets[0], 1e9);
    EXPECT_EQ(data.column_offsets[1], 0.0);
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
    ASSERT_EQ(data.column_offsets.size(), 2u);
    EXPECT_EQ(data.column_offsets[0], 0.0);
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
    EXPECT_NEAR(data.columns[0][0], 0.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][1], 1.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][2], 2.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][3], 3.0f, 1e-5f);
    EXPECT_NEAR(data.columns[0][4], 4.0f, 1e-5f);
}

// ─── QA 2026-12: values above 1e6 ───────────────────────────────────────────

namespace
{

double absolute(const spectra::CsvData& d, size_t col, size_t row)
{
    return d.column_offsets[col] + static_cast<double>(d.columns[col][row]);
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
    EXPECT_EQ(data.column_offsets[0], 0.0);
}

TEST(CsvLoader, EpochScaleColumnAfterSmallValuesIsRebased)
{
    TempCsvFile file("stamp,v\n"
                     "0,1\n"
                     "1700000000.25,2\n"
                     "1700000001.50,3\n");

    const spectra::CsvData data = spectra::parse_csv(file.path());

    ASSERT_TRUE(data.error.empty());
    EXPECT_NEAR(absolute(data, 0, 0), 0.0, 200.0);   // float cannot hold -1.7e9 exactly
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
    // Integers and decimals that float holds as written keep plain values.
    EXPECT_EQ(data.column_offsets[0], 0.0);
    EXPECT_EQ(data.column_offsets[3], 0.0);
    EXPECT_EQ(data.columns[3][0], 102.9989f);
}

TEST(CsvLoader, LossyDecimalAfterExactValuesRebasesEarlierRows)
{
    const spectra::CsvData data = spectra::parse_csv_text("v\n0.5\n12\n47.3977419\n47.3977420\n");
    ASSERT_TRUE(data.error.empty()) << data.error;
    EXPECT_NE(data.column_offsets[0], 0.0);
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
    EXPECT_NEAR(data.columns[0][1], 3600.0f, 1e-3f);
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
