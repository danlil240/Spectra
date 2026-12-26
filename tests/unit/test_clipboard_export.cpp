#include <gtest/gtest.h>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <vector>

#ifdef __linux__
    #include <sys/resource.h>
#endif

#include "ui/accessibility/sonification.hpp"
#include "ui/data/clipboard_export.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/data/html_table_export.hpp"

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

// Times in another zone than UTC say which: with their offset in a file, which then
// opens with the same times, and in the header of what is pasted.
TEST(ClipboardExport, TimesOfAZoneSayWhichOneItIs)
{
    constexpr double T = 1735776000.0;   // 2025-01-02 00:00:00
    Figure           fig;
    Axes&            ax = fig.subplot(1, 1, 1);
    ax.xlabel("date");
    ax.xaxis_datetime(true);
    ax.line(std::vector<double>{T, T + 86400.0}, std::vector<double>{1.0, 2.0}).label("v");
    fig.time_zone("UTC");
    EXPECT_EQ(figure_series_table(fig, {}, ','), "date,v\n2025-01-02,1\n2025-01-03,2\n");
    EXPECT_EQ(figure_series_table(fig, {}, '\t'), "date (UTC)\tv\n2025-01-02\t1\n2025-01-03\t2\n");

    fig.time_zone("-05:00");
    const std::string csv = figure_series_table(fig, {}, ',');
    EXPECT_EQ(csv, "date,v\n2025-01-01 19:00:00-05:00,1\n2025-01-02 19:00:00-05:00,2\n");
    const CsvData read = parse_csv_text(csv);
    ASSERT_EQ(read.columns.size(), 2u);
    EXPECT_EQ(read.columns[0], (std::vector<double>{T, T + 86400.0}));
    EXPECT_TRUE(read.has_zone(0));
    EXPECT_EQ(figure_series_table(fig, {}, '\t'),
              "date (UTC-5)\tv\n2025-01-01 19:00:00\t1\n2025-01-02 19:00:00\t2\n");
}

// Values on the right y axis (twinx()) were left out of the table without a word.
TEST(FigureTable, HoldsTheSeriesOnTheRightAxis)
{
    Figure             fig({.width = 320, .height = 240});
    std::vector<float> xs = {0.0f, 1.0f, 2.0f, 3.0f};
    auto&              ax = fig.subplot(1, 1, 1);
    ax.xlabel("t");
    ax.line(xs, std::vector<float>{10.0f, 11.0f, 12.0f, 13.0f}).label("a");
    auto& b = ax.twinx().line(xs, std::vector<float>{20.0f, 21.0f, 22.0f, 23.0f});
    b.label("b");

    CsvExportOptions options;
    SeriesTableStats stats;
    EXPECT_EQ(figure_series_table(fig, options, ',', &stats),
              "t,a,b\n0,10,20\n1,11,21\n2,12,22\n3,13,23\n");
    EXPECT_EQ(stats.series, 2u);
    EXPECT_EQ(stats.columns, 3u);

    // Only it, the subplot's part, and the visible range of the shared x axis.
    options.only_series = {&b};
    EXPECT_EQ(figure_series_table(fig, options, ','), "t,b\n0,20\n1,21\n2,22\n3,23\n");
    options           = {};
    options.only_axes = {&ax};
    EXPECT_EQ(figure_table_stats(fig, options).series, 2u);
    ax.xlim(0.5, 2.5);
    EXPECT_TRUE(figure_is_x_zoomed(fig));
    options                    = {};
    options.visible_range_only = true;
    EXPECT_EQ(figure_series_table(fig, options, ','), "t,a,b\n1,11,21\n2,12,22\n");
}

TEST(FigureTable, OneSeriesWithAnotherXKeepsTheSharedColumn)
{
    Figure             fig({.width = 320, .height = 240});
    std::vector<float> t  = {0.0f, 1.0f, 2.0f};
    auto&              ax = fig.subplot(1, 1, 1);
    ax.xlabel("t");
    ax.line(t, std::vector<float>{1.0f, 2.0f, 3.0f}).label("a");
    ax.line(std::vector<float>{0.5f, 1.5f}, std::vector<float>{7.0f, 8.0f}).label("d");
    ax.line(t, std::vector<float>{4.0f, 5.0f, 6.0f}).label("b");

    CsvExportOptions options;
    SeriesTableStats stats;
    EXPECT_EQ(figure_series_table(fig, options, ',', &stats),
              "t,a,b,d_x,d\n0,1,4,0.5,7\n1,2,5,1.5,8\n2,3,6,,\n");
    EXPECT_EQ(stats.columns, 5u);
    EXPECT_EQ(figure_table_stats(fig, options).columns, 5u);

    options.shared_x = false;
    EXPECT_EQ(figure_series_table(fig, options, ',', &stats),
              "a_x,a_y,d_x,d_y,b_x,b_y\n0,1,0.5,7,0,4\n1,2,1.5,8,1,5\n2,3,,,2,6\n");
    EXPECT_EQ(stats.columns, 6u);
}

TEST(FigureTable, HoldsChunkedLines)
{
    Figure fig({.width = 320, .height = 240});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlabel("t");
    ax.chunked_line()
        .set_data(std::vector<float>{0.0f, 1.0f}, std::vector<float>{5.0f, 6.0f})
        .label("c");
    EXPECT_EQ(figure_series_table(fig, {}, ','), "t,c\n0,5\n1,6\n");
}

TEST(FigureTable, AReversedAxisThatShowsAllDataIsNotZoomed)
{
    Figure fig({.width = 320, .height = 240});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0.0f, 1.0f, 2.0f}, std::vector<float>{1.0f, 2.0f, 3.0f});
    ax.xlim(2.0, 0.0);
    EXPECT_FALSE(figure_is_x_zoomed(fig));
    ax.xlim(2.0, 1.0);
    EXPECT_TRUE(figure_is_x_zoomed(fig));
}

// The proposed name was that of the recording: Save and Replace lost it.
TEST(FigureTable, TheProposedNameIsNeverThatOfThePlottedFile)
{
    Figure fig({.width = 320, .height = 240});
    auto&  line = fig.subplot(1, 1, 1).line(std::vector<float>{0.0f}, std::vector<float>{1.0f});
    EXPECT_EQ(csv_export_name(fig, "sensors"), "sensors.csv");
    line.set_data_binding("csv://sensors.csv?x=t#speed");
    EXPECT_EQ(csv_export_name(fig, "sensors"), "sensors_export.csv");
    EXPECT_EQ(csv_export_name(fig, "other"), "other.csv");
}

#ifdef __linux__
TEST(FigureTable, AFailedExportLeavesTheOldFile)
{
    namespace fs       = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "spectra_figure_table";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = (dir / "out.csv").string();
    std::ofstream(path) << "the last export";

    Figure             fig({.width = 320, .height = 240});
    std::vector<float> xs(20000);
    for (size_t i = 0; i < xs.size(); ++i)
        xs[i] = static_cast<float>(i) * 0.37f;
    fig.subplot(1, 1, 1).line(xs, xs);

    // Files of this process end at 64 KiB: no room for the table.
    rlimit before{};
    ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &before), 0);
    const rlimit small{64 * 1024, before.rlim_max};
    const auto   handler = std::signal(SIGXFSZ, SIG_IGN);
    ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &small), 0);
    std::string error;
    const bool  table = export_figure_csv(fig, path, CsvExportOptions{}, nullptr, &error);
    const bool  pairs = export_figure_csv(fig, path);
    const bool  html  = figure_to_html_table_file(fig, path);
    const bool  wav   = write_wav(path, std::vector<int16_t>(100000, 1), 44100);
    setrlimit(RLIMIT_FSIZE, &before);
    std::signal(SIGXFSZ, handler);

    std::ifstream     in(path);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    in.close();
    fs::remove_all(dir);
    EXPECT_FALSE(table || pairs || html || wav);
    EXPECT_NE(error.find("out.csv"), std::string::npos) << error;
    EXPECT_EQ(text, "the last export");
}
#endif

TEST(ClipboardExport, StatesAreWrittenByName)
{
    StateSeries mode(std::vector<double>{0, 1, 2},
                     std::vector<std::string>{"OK", "WARN, \"hot\"", ""});
    mode.label("mode");
    LineSeries speed(std::vector<float>{0, 1, 2}, std::vector<float>{5, 6, 7});
    speed.label("speed");
    EXPECT_EQ(series_to_delimited({&mode}, ','),
              "mode_x,mode_y\n0,OK\n1,\"WARN, \"\"hot\"\"\"\n2,\n");
    SeriesTableOptions options;
    options.sep      = ',';
    options.shared_x = true;
    options.x_header = "t";
    EXPECT_EQ(series_to_table({&speed, &mode}, options),
              "t,speed,mode\n0,5,OK\n1,6,\"WARN, \"\"hot\"\"\"\n2,7,\n");
}
