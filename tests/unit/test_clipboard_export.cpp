#include <gtest/gtest.h>
#include <cstdlib>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "ui/data/clipboard_export.hpp"
#include "ui/data/csv_loader.hpp"

using namespace spectra;

TEST(ClipboardExport, EmptyInput)
{
    std::vector<const Series*> empty;
    EXPECT_TRUE(series_to_tsv(empty).empty());
}

TEST(ClipboardExport, SingleLineSeries)
{
    float      x[] = {1.0f, 2.0f, 3.0f};
    float      y[] = {4.0f, 5.0f, 6.0f};
    LineSeries ls(x, y);
    ls.label("temperature");

    std::vector<const Series*> series = {&ls};
    std::string                tsv    = series_to_tsv(series);

    EXPECT_NE(tsv.find("temperature_x\ttemperature_y"), std::string::npos);
    EXPECT_NE(tsv.find("1\t4"), std::string::npos);
    EXPECT_NE(tsv.find("3\t6"), std::string::npos);
    EXPECT_EQ(tsv.back(), '\n');
}

TEST(ClipboardExport, SingleScatterSeries)
{
    float         x[] = {10.0f, 20.0f};
    float         y[] = {30.0f, 40.0f};
    ScatterSeries ss(x, y);
    ss.label("pressure");

    std::vector<const Series*> series = {&ss};
    std::string                tsv    = series_to_tsv(series);

    EXPECT_NE(tsv.find("pressure_x\tpressure_y"), std::string::npos);
    EXPECT_NE(tsv.find("10\t30"), std::string::npos);
    EXPECT_NE(tsv.find("20\t40"), std::string::npos);
}

TEST(ClipboardExport, MultipleSeriesDifferentLengths)
{
    float      x1[] = {1.0f, 2.0f, 3.0f};
    float      y1[] = {4.0f, 5.0f, 6.0f};
    LineSeries ls1(x1, y1);
    ls1.label("A");

    float      x2[] = {10.0f, 20.0f};
    float      y2[] = {30.0f, 40.0f};
    LineSeries ls2(x2, y2);
    ls2.label("B");

    std::vector<const Series*> series = {&ls1, &ls2};
    std::string                tsv    = series_to_tsv(series);

    EXPECT_NE(tsv.find("A_x\tA_y\tB_x\tB_y"), std::string::npos);

    size_t line_count = 0;
    for (char c : tsv)
        if (c == '\n')
            ++line_count;
    EXPECT_EQ(line_count, 4u);   // header + 3 data rows
}

TEST(ClipboardExport, NullPointersSkipped)
{
    float      x[] = {1.0f};
    float      y[] = {2.0f};
    LineSeries ls(x, y);
    ls.label("valid");

    std::vector<const Series*> series = {nullptr, &ls, nullptr};
    std::string                tsv    = series_to_tsv(series);

    EXPECT_NE(tsv.find("valid_x\tvalid_y"), std::string::npos);
    size_t      tab_count  = 0;
    std::string first_line = tsv.substr(0, tsv.find('\n'));
    for (char c : first_line)
        if (c == '\t')
            ++tab_count;
    EXPECT_EQ(tab_count, 1u);
}

TEST(ClipboardExport, UnlabeledSeriesDefaultName)
{
    float      x[] = {1.0f};
    float      y[] = {2.0f};
    LineSeries ls(x, y);

    std::vector<const Series*> series = {&ls};
    std::string                tsv    = series_to_tsv(series);
    EXPECT_NE(tsv.find("series_x\tseries_y"), std::string::npos);
}

// ─── Precision: exported values read back exactly (QA S6-07) ────────────────

namespace
{
// Cells of the data rows (header dropped), row-major.
std::vector<std::string> data_cells(const std::string& text)
{
    std::vector<std::string> cells;
    size_t                   pos = text.find('\n') + 1;
    std::string              cell;
    for (; pos < text.size(); ++pos)
    {
        const char c = text[pos];
        if (c == '\t' || c == '\n')
        {
            cells.push_back(cell);
            cell.clear();
        }
        else
        {
            cell += c;
        }
    }
    return cells;
}
}   // namespace

TEST(ClipboardExport, PlainValuesRoundTripExactly)
{
    // 102.9989 was written as 102.999, 2966.31 as 2966.3 (6 digits).
    std::vector<float> x = {0.0f, 1.0f, 100000.0f, 16777216.0f, 1e20f, -0.5f};
    std::vector<float> y = {102.9989f, 103.0212f, 2966.31f, 0.1f, 1.2345679e-7f, 47.39774f};
    LineSeries         ls(x, y);
    ls.label("p");
    const auto cells = data_cells(series_to_tsv({&ls}));
    ASSERT_EQ(cells.size(), 2 * x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        EXPECT_EQ(std::strtof(cells[2 * i].c_str(), nullptr), x[i]) << cells[2 * i];
        EXPECT_EQ(std::strtof(cells[2 * i + 1].c_str(), nullptr), y[i]) << cells[2 * i + 1];
    }
    // Shortest form, integers in plain notation.
    EXPECT_EQ(cells[1], "102.9989");
    EXPECT_EQ(cells[3], "103.0212");
    EXPECT_EQ(cells[5], "2966.31");
    EXPECT_EQ(cells[4], "100000");
    EXPECT_EQ(cells[6], "16777216");
    EXPECT_EQ(cells[7], "0.1");
    EXPECT_EQ(cells[8], "1e+20");
    EXPECT_EQ(cells[9], "1.2345679e-07");
    EXPECT_EQ(cells[10], "-0.5");
    EXPECT_EQ(cells[11], "47.39774");
}

TEST(ClipboardExport, OffsetValuesRoundTripExactly)
{
    // A double origin (as for timestamps): every exported value must map back
    // to the same stored float relative to the origin.
    std::vector<double> x, y;
    for (int i = 0; i < 200; ++i)
    {
        x.push_back(1.7e9 + 0.037 * i);
        y.push_back(47.3977419 + 1e-7 * i);
    }
    LineSeries ls;
    ls.set_x(std::span<const double>(x));
    ls.set_y(std::span<const double>(y));
    ls.label("lat");
    ASSERT_NE(ls.x_offset(), 0.0);
    ASSERT_NE(ls.y_offset(), 0.0);
    const auto cells = data_cells(series_to_tsv({&ls}));
    ASSERT_EQ(cells.size(), 2 * x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double ax = std::strtod(cells[2 * i].c_str(), nullptr);
        const double ay = std::strtod(cells[2 * i + 1].c_str(), nullptr);
        EXPECT_EQ(static_cast<float>(ax - ls.x_offset()), ls.x_data()[i]) << cells[2 * i];
        EXPECT_EQ(static_cast<float>(ay - ls.y_offset()), ls.y_data()[i]) << cells[2 * i + 1];
        EXPECT_NEAR(ay, y[i], 1e-12) << cells[2 * i + 1];
    }
    EXPECT_EQ(cells[0], "1700000000");
    EXPECT_EQ(cells[1], "47.3977419");
}

TEST(ClipboardExport, ALongStreamOfDoublesIsWrittenExactly)
{
    std::vector<double> x = {1.7e9};
    std::vector<double> y = {0.1};
    for (int i = 0; i < 50; ++i)
    {
        x.push_back(1.7e9 + 86400.0 + i * 1e-3);
        y.push_back(-0.1 * i);
    }
    LineSeries ls;
    for (size_t i = 0; i < x.size(); ++i)
        ls.append(x[i], y[i]);
    const auto cells = data_cells(series_to_tsv({&ls}));
    ASSERT_EQ(cells.size(), 2 * x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        EXPECT_NEAR(std::strtod(cells[2 * i].c_str(), nullptr), x[i], 1e-6) << cells[2 * i];
        EXPECT_EQ(std::strtod(cells[2 * i + 1].c_str(), nullptr), y[i]) << cells[2 * i + 1];
    }
    EXPECT_EQ(cells[1], "0.1");
}

// The first y of a stream becomes its offset; values far below it keep their
// digits, and times next to it stay apart.
TEST(ClipboardExport, SmallValuesAfterALargeFirstOneAreWrittenAsGiven)
{
    const std::vector<double> x = {1.7e9, 1.7e9 + 1e-6, 1.7e9 + 0.001, 1.7e9 + 86400.123456};
    const std::vector<double> y = {2000.0, 0.1, -12.34, 1e-3};
    LineSeries                ls;
    for (size_t i = 0; i < x.size(); ++i)
        ls.append(x[i], y[i]);
    ASSERT_EQ(ls.y_offset(), 2000.0);
    const auto cells = data_cells(series_to_tsv({&ls}));
    EXPECT_EQ(cells,
              (std::vector<std::string>{"1700000000",
                                        "2000",
                                        "1700000000.000001",
                                        "0.1",
                                        "1700000000.001",
                                        "-12.34",
                                        "1700086400.123456",
                                        "0.001"}));
}

// Dates stay dates, written with as many digits as the column needs, and the file
// opens with the same times.
TEST(ClipboardExport, TimesOnADateAxisAreWrittenAsDates)
{
    constexpr double T     = 1735776000.0;   // 2025-01-02 00:00:00
    const auto       table = [](const std::vector<double>& times, bool dates = true)
    {
        Figure fig;
        Axes&  ax = fig.subplot(1, 1, 1);
        ax.xlabel("date");
        ax.xaxis_datetime(dates);
        ax.line(times, std::vector<double>(times.size(), 1.5)).label("v");
        const std::string csv  = figure_series_table(fig, {}, ',');
        const CsvData     read = parse_csv_text(csv);
        EXPECT_EQ(read.is_datetime(0), dates) << csv;
        EXPECT_EQ(read.columns.size(), 2u);
        for (size_t i = 0; i < times.size() && i < read.columns[0].size(); ++i)
            EXPECT_NEAR(read.columns[0][i], times[i], 1e-6) << csv;
        return csv;
    };
    EXPECT_EQ(table({T, T + 86400.0}), "date,v\n2025-01-02,1.5\n2025-01-03,1.5\n");
    EXPECT_EQ(table({T, T + 90.0}), "date,v\n2025-01-02 00:00:00,1.5\n2025-01-02 00:01:30,1.5\n");
    EXPECT_EQ(table({T, T + 0.25}),
              "date,v\n2025-01-02 00:00:00.00,1.5\n2025-01-02 00:00:00.25,1.5\n");
    EXPECT_EQ(table({T, T + 1.0}, false), "date,v\n1735776000,1.5\n1735776001,1.5\n");
    EXPECT_EQ(table({36000.0, 36001.0}), "date,v\n10:00:00,1.5\n10:00:01,1.5\n");
    EXPECT_EQ(table({86399.0, 86401.0}), "date,v\n23:59:59,1.5\n00:00:01,1.5\n");   // past midnight
    // Times without a date up to a later day: seconds, a clock could not say them.
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    ax.line(std::vector<double>{0.0, 300000.0}, std::vector<double>{1.0, 2.0}).label("v");
    EXPECT_EQ(figure_series_table(fig, {}, ','), "x,v\n0,1\n300000,2\n");
}
