// The Data Table: which columns and rows it has for a figure or a file, what its cells
// say, and sorting, filtering, summing and copying them.

#include <chrono>
#include <cmath>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <thread>
#include <vector>

#include "ui/data/csv_loader.hpp"
#include "ui/data/data_table.hpp"

using namespace spectra;
using ui::CellKind;
using ui::DataTable;

namespace
{

constexpr double NONE = std::numeric_limits<double>::quiet_NaN();

LineSeries& line(Axes&                      ax,
                 const std::string&         label,
                 const std::vector<double>& x,
                 const std::vector<double>& y)
{
    LineSeries& s = ax.line();
    s.set_x(std::span<const double>(x));
    s.set_y(std::span<const double>(y));
    s.label(label);
    return s;
}

StateSeries& strip(Axes&                           ax,
                   const std::string&              label,
                   const std::vector<double>&      x,
                   const std::vector<std::string>& states)
{
    StateSeries& s = ax.states(x, states);
    s.label(label);
    return s;
}

std::vector<double> numbers(std::size_t n, const std::function<double(double)>& f)
{
    std::vector<double> v;
    v.reserve(n);
    for (std::size_t i = 0; i < n; ++i)
        v.push_back(f(static_cast<double>(i)));
    return v;
}

// The cells of a column as text, top to bottom.
std::vector<std::string> texts(const DataTable& table, std::size_t column)
{
    std::vector<std::string> out;
    for (std::size_t r = 0; r < table.rows(); ++r)
        out.push_back(table.text(r, column));
    return out;
}

std::vector<std::string> titles(const DataTable& table)
{
    std::vector<std::string> out;
    for (const auto& c : table.columns())
        out.push_back(c.title);
    return out;
}

using Strings = std::vector<std::string>;

std::shared_ptr<const CsvData> csv(const std::string& text)
{
    return std::make_shared<const CsvData>(parse_csv_text(text));
}

ui::CellRange cells(std::size_t first, std::size_t last, std::vector<std::size_t> columns)
{
    return {first, last, std::move(columns)};
}

}   // namespace

// ─── Columns ─────────────────────────────────────────────────────────────────

TEST(DataTableColumns, OneForXAndOneForEachCurveOnTheSameX)
{
    Figure figure;
    Axes&  top    = figure.subplot(3, 1, 1);
    Axes&  bottom = figure.subplot(3, 1, 2);
    Axes&  other  = figure.subplot(3, 1, 3);
    bottom.xlabel("Time (s)");
    other.xlabel("Frequency (Hz)");
    const std::vector<double> t{0, 1, 2};
    line(top, "volts", t, {1, 2, 3});
    line(top, "hidden", t, {1, 2, 3}).visible(false);
    line(top.twinx(), "amps", t, {4, 5, 6});
    line(bottom, "volts", t, {7, 8, 9});
    line(other, "power", {10, 20}, {1, 1});
    top.hline(2.0);

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(titles(table), (Strings{"Time (s)", "volts", "amps", "volts"}));
    EXPECT_EQ(table.other_x(), 1u);
    EXPECT_TRUE(table.columns()[2].right_axis);
    // In a filter two curves of one name are told apart.
    EXPECT_EQ(table.columns()[0].name, "t");
    EXPECT_EQ(table.columns()[1].name, "volts");
    EXPECT_EQ(table.columns()[3].name, "volts_2");
    EXPECT_EQ(table.rows(), 3u);
    EXPECT_EQ(texts(table, 2), (Strings{"4", "5", "6"}));
    EXPECT_EQ(table.axes(), &top);
}

TEST(DataTableColumns, NothingToShow)
{
    DataTable table;
    table.show_figure(nullptr);
    EXPECT_TRUE(table.columns().empty());
    EXPECT_EQ(table.rows(), 0u);
    EXPECT_FALSE(table.row_at(1.0));
    EXPECT_FALSE(table.parse_x("1"));

    Figure figure;
    table.show_figure(&figure);
    EXPECT_TRUE(table.columns().empty());

    Axes& ax = figure.subplot(1, 1, 1);
    line(ax, "empty", {}, {});
    table.set_filter("empty > 1");
    table.show_figure(&figure);
    EXPECT_EQ(table.columns().size(), 2u);
    EXPECT_EQ(table.rows(), 0u);
    EXPECT_FALSE(table.nearest_row(0.0));
    EXPECT_TRUE(table.summarize(cells(0, 0, {1})).complete());
}

TEST(DataTableColumns, TheFigureAndItsCurvesMayGo)
{
    DataTable table;
    {
        Figure figure;
        line(figure.subplot(1, 1, 1), "a", {0, 1}, {1, 2});
        table.sort_by(DataTable::Sort{.key = 12345});
        table.set_filter("a > 1");
        table.show_figure(&figure);
        EXPECT_EQ(table.rows(), 1u);
        figure.axes()[0]->clear_series();
        table.show_figure(&figure);
        EXPECT_EQ(table.rows(), 0u);
    }
    table.show_figure(nullptr);
    EXPECT_EQ(table.rows(), 0u);
}

// ─── Values ──────────────────────────────────────────────────────────────────

TEST(DataTableCells, CurvesWithOtherTimesAreReadAtTheTimeOfTheRow)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "fast", {0, 1, 2, 3, 4}, {0, 1, 2, 3, 4});
    line(ax, "slow", {0, 2, 3.5}, {0, 20, 35});

    DataTable table;
    table.show_figure(&figure);
    ASSERT_EQ(table.rows(), 5u);
    EXPECT_FALSE(table.columns()[2].same_x);
    EXPECT_EQ(table.cell(0, 2).kind, CellKind::Sample);
    EXPECT_EQ(table.cell(1, 2).kind, CellKind::Interpolated);
    EXPECT_DOUBLE_EQ(table.cell(1, 2).value, 10.0);
    EXPECT_EQ(table.cell(2, 2).kind, CellKind::Sample);
    // Behind the last sample there is no value.
    EXPECT_EQ(table.cell(4, 2).kind, CellKind::Blank);
    EXPECT_EQ(texts(table, 2), (Strings{"0", "10", "20", "30", ""}));

    // As the crosshair is set to read them.
    table.show_figure(&figure, nullptr, probe::ProbeMode::Nearest);
    EXPECT_EQ(table.cell(3, 2).kind, CellKind::Nearest);
    EXPECT_DOUBLE_EQ(table.cell(3, 2).value, 35.0);
    EXPECT_EQ(table.cell(2, 2).kind, CellKind::Sample);
}

TEST(DataTableCells, AValueBetweenSamplesHasNoNeedlessDigits)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "rows", {0, 1, 2, 3, 4, 5}, {0, 0, 0, 0, 0, 0});
    line(ax, "small steps", {0, 3, 5}, {10.02, 10.01, 10.01});
    line(ax, "large steps", {0, 3, 5}, {0, 100, -500});
    line(ax, "large values", {0, 3, 5}, {1700000000, 1700000001, 1700000000000});
    line(ax, "tiny values", {0, 3, 5}, {1e-12, 2e-12, 0});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 2),
              (Strings{"10.02", "10.01667", "10.01333", "10.01", "10.01", "10.01"}));
    EXPECT_EQ(texts(table, 3), (Strings{"0", "33.33", "66.67", "100", "-200", "-500"}));
    EXPECT_EQ(texts(table, 4),
              (Strings{"1700000000",
                       "1700000000.333",
                       "1700000000.667",
                       "1700000001",
                       "850850000000",
                       "1700000000000"}));
    EXPECT_EQ(table.text(1, 5), "1.333e-12");
}

TEST(DataTableCells, TheRowsCanBeThoseOfAnotherCurve)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "fast", {0, 1, 2, 3, 4}, {0, 1, 2, 3, 4});
    line(ax, "fast too", {0, 1, 2, 3, 4}, {0, 1, 2, 3, 4});
    const LineSeries* slow = &line(ax, "slow", {0, 2, 3.5}, {0, 20, 35});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(table.row_choices(), (std::vector<std::size_t>{1, 3}));
    table.set_row_curve(slow->instance_id());
    table.show_figure(&figure);
    EXPECT_EQ(table.row_curve(), slow->instance_id());
    EXPECT_EQ(texts(table, 0), (Strings{"0", "2", "3.5"}));
    EXPECT_EQ(texts(table, 1), (Strings{"0", "2", "3.5"}));

    Figure same;
    line(same.subplot(1, 1, 1), "a", {0, 1}, {0, 1});
    line(same.subplot(1, 1, 1), "b", {0, 1}, {0, 1});
    table.show_figure(&same);
    EXPECT_TRUE(table.row_choices().empty());
}

TEST(DataTableCells, ShowTheSampleItself)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    // 1.8e9 with fractions, and what a float cannot hold.
    line(ax, "count", {1800000000.0, 1800000000.125, 1800000000.25}, {123456789.25, NONE, 0.1});
    LineSeries& floats = ax.line(std::vector<float>{0.0f, 0.125f, 0.25f},
                                 std::vector<float>{0.1f, 102.9989f, -3.0f});
    floats.x_offset(1800000000.0);
    floats.label("floats");

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"1800000000", "1800000000.125", "1800000000.25"}));
    EXPECT_EQ(texts(table, 1), (Strings{"123456789.25", "", "0.1"}));
    EXPECT_EQ(texts(table, 2), (Strings{"0.1", "102.9989", "-3"}));
    EXPECT_EQ(table.cell(1, 2).kind, CellKind::Sample);
}

TEST(DataTableCells, DatesAreDates)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    // 2024-03-10 09:30:00 and later.
    line(ax, "v", {1710063000.0, 1710063000.25, 1710063001.0}, {1, 2, 3});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_TRUE(table.columns()[0].dates);
    EXPECT_EQ(
        texts(table, 0),
        (Strings{"2024-03-10 09:30:00.00", "2024-03-10 09:30:00.25", "2024-03-10 09:30:01.00"}));

    Figure days;
    Axes&  daily = days.subplot(1, 1, 1);
    daily.xaxis_datetime(true);
    line(daily, "v", {1710028800.0, 1710115200.0}, {1, 2});
    table.show_figure(&days);
    EXPECT_EQ(texts(table, 0), (Strings{"2024-03-10", "2024-03-11"}));
}

TEST(DataTableCells, DatesAreInTheTimeZoneOfTheFigure)
{
    Figure figure;
    figure.time_zone("+02:00");
    Axes& ax = figure.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    ax.yaxis_datetime(true);
    ax.xlabel("time");
    // 2024-03-10 09:30 UTC, and midnight in the zone.
    line(ax, "at", {1710063000.0, 1710064800.0}, {1710108000.0, 1710021600.0});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(table.heading(0), "time (UTC+2)");
    EXPECT_EQ(table.heading(1), "at (UTC+2)");
    EXPECT_EQ(table.columns()[0].title, "time");
    EXPECT_EQ(texts(table, 0), (Strings{"2024-03-10 11:30:00", "2024-03-10 12:00:00"}));
    EXPECT_EQ(texts(table, 1), (Strings{"2024-03-11", "2024-03-10"}));
    const auto copied = table.tsv({0, 0, {0}}, true, 1000);
    ASSERT_TRUE(copied);
    EXPECT_EQ(*copied, "time (UTC+2)\n2024-03-10 11:30:00\n");

    // Go to: the time as the table shows it, unless the text names its own zone.
    EXPECT_EQ(table.parse_x("2024-03-10 11:30"), 1710063000.0);
    EXPECT_EQ(table.parse_x("11:45"), 1710063900.0);
    EXPECT_EQ(table.parse_x("2024-03-10T09:30:00Z"), 1710063000.0);
    EXPECT_EQ(table.parse_x("1710063000"), 1710063000.0);

    // Another zone: all is written again.
    figure.time_zone("UTC");
    table.show_figure(&figure);
    EXPECT_EQ(table.heading(0), "time (UTC)");
    EXPECT_EQ(texts(table, 1), (Strings{"2024-03-10 22:00:00", "2024-03-09 22:00:00"}));
    figure.time_zone("");
    table.show_figure(&figure);
    EXPECT_EQ(table.heading(0), "time");

    // Of a file: the texts say which zone they are in, or it is not known.
    table.show_file(csv("at,v\n2024-03-10T09:30:00Z,1\n2024-03-10T09:31:00Z,2\n"), 0);
    EXPECT_EQ(table.heading(0), "at (UTC)");
    table.show_file(csv("at,v\n2024-03-10 09:30:00,1\n2024-03-10 09:31:00,2\n"), 0);
    EXPECT_EQ(table.heading(0), "at");
}

TEST(DataTableCells, OfAFile)
{
    const auto file = csv("time,current_a,state,when\n"
                          "0,1.5,idle,2024-03-10\n"
                          "0.5,,run,2024-03-11\n"
                          "1,9.25,run,2024-03-12\n");
    DataTable  table;
    table.show_file(file, 0);
    EXPECT_EQ(titles(table), (Strings{"time", "current_a", "state", "when"}));
    EXPECT_EQ(table.texts(), 0u);
    EXPECT_EQ(texts(table, 0), (Strings{"0", "0.5", "1"}));
    EXPECT_EQ(texts(table, 1), (Strings{"1.5", "", "9.25"}));
    EXPECT_EQ(texts(table, 2), (Strings{"idle", "run", "run"}));
    EXPECT_EQ(texts(table, 3), (Strings{"2024-03-10", "2024-03-11", "2024-03-12"}));

    // Against the row number.
    table.show_file(file, -1);
    EXPECT_EQ(titles(table), (Strings{"Row", "time", "current_a", "state", "when"}));
    EXPECT_EQ(texts(table, 0), (Strings{"0", "1", "2"}));
    table.set_filter("current_a > 2 ");
    table.show_file(file, -1);
    EXPECT_EQ(texts(table, 0), (Strings{"2"}));
}

TEST(DataTableCells, OfAFileThatGrows)
{
    const auto file = std::make_shared<CsvData>(parse_csv_text("t,a,s\n0,5,on\n1,6,off\n"));
    const auto more = [&](const char* rows)
    {
        CsvData data = parse_csv_text(std::string("t,a,s\n") + rows);
        // As the reader numbers them: after those it knows.
        data.column_words = {{}, {}, {"on", "off", "FAULT"}};
        csv_add_rows(*file, data);
    };
    DataTable table;
    table.show_file(file, 0, true);
    table.set_filter("a > 5");
    table.show_file(file, 0, true);
    EXPECT_EQ(texts(table, 0), (Strings{"1"}));
    const auto source = table.source();

    more("2,7,on\n3,2,on\n4,9,on\n");
    table.show_file(file, 0, true);
    EXPECT_EQ(table.source(), source);
    EXPECT_EQ(texts(table, 0), (Strings{"1", "2", "4"}));

    // The first rows go: the ones that stay keep their number.
    csv_drop_rows(*file, 2);
    table.show_file(file, 0, true);
    EXPECT_EQ(texts(table, 0), (Strings{"2", "4"}));
    EXPECT_EQ(table.id_of(1), 4u);
    EXPECT_EQ(table.row_at(4.0), std::optional<std::size_t>(1));
    table.set_filter("i == 3");
    table.show_file(file, 0, true);
    EXPECT_EQ(texts(table, 0), (Strings{"3"}));

    // The number of a row is the one that a curve over it has.
    table.set_filter("");
    table.show_file(file, -1, true);
    EXPECT_EQ(texts(table, 0), (Strings{"2", "3", "4"}));
    EXPECT_EQ(table.row_at(3.0), std::optional<std::size_t>(1));

    // Time goes back: it is no order to look a time up in.
    table.show_file(file, 0, true);
    EXPECT_TRUE(table.columns().front().ascending);
    more("1,1,on\n");
    table.show_file(file, 0, true);
    EXPECT_FALSE(table.columns().front().ascending);
    EXPECT_EQ(table.row_at(1.0), std::optional<std::size_t>(3));
}

TEST(DataTableCells, AFileThatGrowsIsSortedOnAnotherThread)
{
    constexpr std::size_t N    = 200'000;
    const auto            file = std::make_shared<CsvData>(parse_csv_text("t,a\n0,1\n"));
    CsvData               more = parse_csv_text("t,a\n0,1\n");
    more.num_rows              = N;
    more.columns               = {numbers(N, [](double i) { return i + 1.0; }),
                                  numbers(N, [](double i) { return -i; })};
    csv_add_rows(*file, more);

    DataTable table;
    table.set_background([] {});
    table.show_file(file, 0, true);
    table.sort_by(DataTable::Sort{table.columns()[1].key, false});
    table.show_file(file, 0, true);
    ASSERT_TRUE(table.working());
    // Rows come and go while it runs: its columns move in memory.
    for (int i = 0; i < 4; ++i)
    {
        csv_add_rows(*file, more);
        csv_drop_rows(*file, N);
        file->columns[1].shrink_to_fit();
    }
    for (int i = 0; i < 4000 && table.working(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        table.show_file(file, 0, true);
    }
    ASSERT_FALSE(table.working());
    EXPECT_EQ(table.text(0, 1), std::to_string(-static_cast<int>(N) + 1));
}

// ─── Words ───────────────────────────────────────────────────────────────────

TEST(DataTableWords, AStateHoldsUntilTheNextSample)
{
    Figure       figure;
    Axes&        ax   = figure.subplot(1, 1, 1);
    StateSeries& mode = strip(ax, "mode", {1, 3, 5, 7}, {"IDLE", "RUN", "", "IDLE"});
    line(ax, "speed", {0, 1, 2, 3, 4, 5, 6, 7, 8}, {0, 10, 20, 30, 40, 50, 60, 70, 80});

    DataTable table;
    for (const auto read : {probe::ProbeMode::Interpolate, probe::ProbeMode::Nearest})
    {
        table.show_figure(&figure, nullptr, read);
        // The rows are those of the first curve with numbers.
        ASSERT_EQ(table.rows(), 9u);
        EXPECT_EQ(texts(table, 1), (Strings{"", "IDLE", "IDLE", "RUN", "RUN", "", "", "IDLE", ""}));
        EXPECT_EQ(table.cell(1, 1).kind, CellKind::Sample);
        EXPECT_EQ(table.cell(2, 1).kind, CellKind::Held);
        EXPECT_EQ(table.cell(3, 1).kind, CellKind::Sample);
        EXPECT_EQ(table.cell(5, 1).kind, CellKind::Blank);
        EXPECT_EQ(table.cell(8, 1).kind, CellKind::Blank);
    }
    // Each state has a colour of its own.
    EXPECT_FALSE(table.columns()[1].color);

    // Its samples as the rows.
    EXPECT_EQ(table.row_choices(), (std::vector<std::size_t>{1, 2}));
    table.set_row_curve(mode.instance_id());
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"1", "3", "5", "7"}));
    EXPECT_EQ(texts(table, 1), (Strings{"IDLE", "RUN", "", "IDLE"}));
    EXPECT_EQ(table.cell(1, 2).value, 30.0);
    EXPECT_EQ(table.nearest_row(3.2), 1u);
}

TEST(DataTableWords, AStripAloneGivesTheRows)
{
    Figure figure;
    strip(figure.subplot(1, 1, 1), "mode", {1, 3}, {"IDLE", "RUN"});
    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"1", "3"}));
    EXPECT_EQ(texts(table, 1), (Strings{"IDLE", "RUN"}));
}

// Two series over dates store them from other origins.
TEST(DataTableWords, ASampleAtTheTimeOfTheRowIsOne)
{
    constexpr std::size_t    N    = 3000;
    const auto               time = [](double i) { return 1.7e9 + i / 10.0; };
    std::vector<double>      at;
    std::vector<std::string> states;
    for (std::size_t i = 1; i < N; i += 3)
    {
        at.push_back(time(static_cast<double>(i)));
        states.push_back(i % 2 == 0 ? "even" : "odd");
    }
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", numbers(N, time), numbers(N, [](double i) { return i; }));
    strip(ax, "s", at, states);

    DataTable table;
    table.show_figure(&figure);
    ASSERT_NE(table.columns()[0].x_offset, table.columns()[2].x_offset);
    std::size_t wrong = 0;
    for (std::size_t i = 1; i <= N - 2; ++i)
    {
        const std::size_t sample = i - (i - 1) % 3;
        const auto        cell   = table.cell(i, 2);
        const bool        exact  = cell.kind == CellKind::Sample;
        wrong +=
            exact != (sample == i) || table.text(cell, 2) != (sample % 2 == 0 ? "even" : "odd");
    }
    EXPECT_EQ(wrong, 0u);
    // The filter goes through them one after the other.
    table.set_filter("s == 'even'");
    table.show_figure(&figure);
    for (std::size_t r = 0; r < table.rows(); ++r)
        wrong += table.text(r, 2) != "even";
    EXPECT_EQ(wrong, 0u);
    EXPECT_EQ(table.rows(), 499u * 3 + 1);   // of the last one only the sample itself
}

TEST(DataTableWords, OfSamplesInNoOrder)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {0, 1, 2, 3, 4, 5, 6, 7}, {0, 0, 0, 0, 0, 0, 0, 0});
    strip(ax, "s", {6, 1, NONE, 3, 5}, {"C", "A", "X", "B", ""});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 2), (Strings{"", "A", "A", "B", "B", "", "C", ""}));
    EXPECT_EQ(table.cell(4, 2).kind, CellKind::Held);
    table.set_filter("s != \"A\"");
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"3", "4", "6"}));

    // Backwards, with a sample without a time.
    strip(ax, "down", {6, 3, NONE, 1}, {"C", "B", "X", "A"});
    table.set_filter("down != \"C\"");
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 3), (Strings{"A", "A", "B", "B", "B"}));
}

TEST(DataTableWords, AColumnWithManyIsCounted)
{
    std::string text = "t,few,many\n";
    for (int i = 0; i < 100; ++i)
        text += std::to_string(i) + (i % 2 == 0 ? ",on" : ",off") + ",w" + std::to_string(i) + "\n";
    DataTable table;
    table.show_file(csv(text), 0);
    EXPECT_EQ(titles(table), (Strings{"t", "few"}));
    EXPECT_EQ(table.texts(), 1u);
    EXPECT_EQ(table.text(3, 1), "off");
}

TEST(DataTableWords, AreComparedInAFilter)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "speed", {0, 1, 2, 3, 4, 5}, {0, 1, 2, 3, 4, 5});
    StateSeries& state =
        strip(ax, "motor.state", {0, 2, 3, 4, 5}, {"OK", "FAULT", "", "WARN", "OK"});

    DataTable  table;
    const auto rows = [&](const std::string& filter)
    {
        table.set_filter(filter);
        table.show_figure(&figure);
        return texts(table, 0);
    };
    EXPECT_EQ(rows("state == \"FAULT\""), (Strings{"2"}));
    EXPECT_EQ(rows("'OK' == motor_state"), (Strings{"0", "1", "5"}));
    EXPECT_EQ(rows("state != \"OK\""), (Strings{"2", "4"}));   // not in the gap
    EXPECT_EQ(rows("state != \"OK\" && speed > 2"), (Strings{"4"}));
    EXPECT_EQ(rows("state == \"WARN\" || state == \"FAULT\""), (Strings{"2", "4"}));
    EXPECT_EQ(table.filter_error(), "");

    const auto error = [&](const std::string& filter)
    {
        EXPECT_EQ(rows(filter).size(), 6u);
        return table.filter_error();
    };
    EXPECT_EQ(error("state == \"FAIL\""), "state is never \"FAIL\". It has OK, FAULT, WARN");
    EXPECT_EQ(error("speed == \"OK\""), "speed holds numbers, it cannot be compared with \"OK\"");
    EXPECT_EQ(error("i == \"OK\""), "i holds numbers, it cannot be compared with \"OK\"");
    EXPECT_EQ(error("state > 1"), "state holds states: compare it with one, as in state == \"OK\"");

    // It comes later.
    state.append_state(6.0, "a\nb");
    EXPECT_EQ(error("state == \"FAIL\""), "state is never \"FAIL\". It has OK, FAULT, WARN, a b");
    state.append_state(7.0, "FAIL");
    line(ax, "more", {6.0, 7.0}, {0, 0});
    table.set_row_curve(state.instance_id());
    EXPECT_EQ(rows("state == \"FAIL\""), (Strings{"7"}));

    // Nothing has come yet.
    ax.clear_series();
    strip(ax, "state", {0, 1}, {"", ""});
    rows("state == \"OK\"");
    EXPECT_EQ(table.filter_error(), "state is never \"OK\"");
    rows("state");
    EXPECT_EQ(table.filter_error(),
              "state holds states: compare it with one, as in state == \"OK\"");
}

TEST(DataTableWords, AreSortedByTheAlphabet)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {0, 1, 2, 3, 4, 5, 6}, {0, 0, 0, 0, 0, 0, 0});
    StateSeries& s =
        strip(ax, "s", {0, 1, 2, 3, 4, 5, 6}, {"stop", "Run", "", "10", "run", "2", "Run"});

    DataTable table;
    auto      now = DataTable::Clock::now();
    table.show_figure(&figure);
    const auto sorted = [&](bool descending)
    {
        now += std::chrono::seconds(10);
        table.sort_by(DataTable::Sort{table.columns()[2].key, descending});
        table.show_figure(&figure, nullptr, probe::ProbeMode::Interpolate, now);
        return texts(table, 2);
    };
    EXPECT_EQ(sorted(false), (Strings{"2", "10", "Run", "Run", "run", "stop", ""}));
    EXPECT_EQ(sorted(true), (Strings{"stop", "run", "Run", "Run", "10", "2", ""}));
    // Of the same word the rows stay in their order.
    EXPECT_EQ(table.text(2, 0), "1");
    EXPECT_EQ(table.text(3, 0), "6");

    // A new word finds its place.
    table.set_row_curve(s.instance_id());
    sorted(false);
    s.append_state(7.0, "land");
    EXPECT_EQ(sorted(false), (Strings{"2", "10", "land", "Run", "Run", "run", "stop", ""}));

    // Of a file.
    const auto file = csv("t,mode\n0,b\n1,\n2,a\n3,b\n");
    table.show_file(file, 0);
    table.sort_by(DataTable::Sort{table.columns()[1].key, false});
    table.show_file(file, 0);
    EXPECT_EQ(texts(table, 0), (Strings{"2", "0", "3", "1"}));
}

TEST(DataTableWords, AreSortedAndFilteredOnAnotherThread)
{
    constexpr std::size_t N = 200'000;
    Figure                figure;
    Axes&                 ax = figure.subplot(1, 1, 1);
    const auto            x  = numbers(N, [](double i) { return i; });
    line(ax, "a", x, x);
    // "c" from 0, "a" from 50000, "b" from 100000 and "c" at the end.
    StateSeries& s = strip(ax, "s", {0, 50'000, 100'000, N - 1}, {"c", "a", "b", "c"});

    DataTable table;
    table.set_background([] {});
    table.show_figure(&figure);
    const auto wait = [&]
    {
        table.show_figure(&figure);
        EXPECT_TRUE(table.working());
        for (int i = 0; i < 2000 && table.working(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            table.show_figure(&figure);
        }
        EXPECT_FALSE(table.working());
    };
    table.sort_by(DataTable::Sort{table.columns()[2].key, false});
    table.show_figure(&figure);
    // The one that runs has its own copy.
    while (table.working() && table.progress() == 0.0)
        std::this_thread::yield();
    s.set_data(std::vector<double>{0}, std::vector<std::string>{"other"});
    s.set_data(std::vector<double>{0, 50'000, 100'000, N - 1},
               std::vector<std::string>{"c", "a", "b", "c"});
    wait();
    EXPECT_EQ(table.text(0, 0), "50000");
    EXPECT_EQ(table.text(50'000, 0), "100000");
    EXPECT_EQ(table.text(N - 1, 0), std::to_string(N - 1));

    table.sort_by(std::nullopt);
    table.set_filter("s == 'b' && a > 100");
    wait();
    EXPECT_EQ(table.rows(), 99'999u);
    EXPECT_EQ(table.text(0, 0), "100000");
}

TEST(DataTableWords, AreNoNumbersToSum)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {10, 20, 30}, {1, 2, 3});
    strip(ax, "s", {10, 20, 30}, {"x", "y", "z"});
    DataTable table;
    table.show_figure(&figure);
    const auto& s = table.summarize(cells(0, 2, {0, 1, 2}));
    EXPECT_EQ(s.columns, (std::vector<std::size_t>{1}));
    EXPECT_EQ(s.count, 3u);
    EXPECT_DOUBLE_EQ(s.sum, 6.0);
    EXPECT_EQ(table.summarize(cells(0, 2, {2})).count, 0u);
    // The only numbers are those of x.
    EXPECT_DOUBLE_EQ(table.summarize(cells(0, 2, {0, 2})).sum, 60.0);
}

TEST(DataTableWords, AreCopiedAsOneCellEach)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {0, 1, 2}, {1, 2, 3});
    strip(ax, "s", {0, 1, 2}, {"over\theat", "", "two\r\nlines"});
    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(table.tsv(cells(0, 2, {0, 2, 1}), true, 1000),
              "x\ts\ta\n0\tover heat\t1\n1\t\t2\n2\ttwo  lines\t3\n");
}

// ─── Rows ────────────────────────────────────────────────────────────────────

TEST(DataTableRows, AreFoundByTheirX)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {0, 1, 2, 3}, {5, 1, 7, 3});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(table.row_at(1.4), 1u);
    EXPECT_EQ(table.row_at(1.6), 2u);
    EXPECT_FALSE(table.row_at(3.5));   // no row there
    EXPECT_EQ(table.nearest_row(99.0), 3u);

    table.sort_by(DataTable::Sort{table.columns()[1].key, true});
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"2", "0", "3", "1"}));
    EXPECT_EQ(table.row_at(1.4), 3u);
    EXPECT_EQ(table.nearest_row(99.0), 2u);

    table.set_filter("a > 2");
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"2", "0", "3"}));
    EXPECT_FALSE(table.row_at(1.0));   // filtered out
    EXPECT_EQ(table.nearest_row(1.1), 0u);
}

TEST(DataTableRows, OfXInNoOrder)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {3, 1, NONE, 2}, {30, 10, 0, 20});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"3", "1", "", "2"}));
    EXPECT_EQ(table.row_at(1.9), 3u);
    table.sort_by(DataTable::Sort{table.columns()[0].key, false});
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 1), (Strings{"10", "20", "30", "0"}));
}

TEST(DataTableRows, GoToATime)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    ax.xaxis_datetime(true);
    line(ax, "v", {1710063000.0, 1710120000.0}, {1, 2});   // 2024-03-10 09:30 to 03-11 01:20

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(table.parse_x(" 1710063000.5 "), 1710063000.5);
    EXPECT_EQ(table.parse_x("2024-03-10 09:31"), 1710063060.0);
    EXPECT_EQ(table.parse_x("09:31"), 1710063060.0);
    EXPECT_EQ(table.parse_x("01:00"), 1710118800.0);   // the next day
    EXPECT_FALSE(table.parse_x("soon"));
    EXPECT_FALSE(table.parse_x(""));

    // Seconds from the start of a log.
    ax.xaxis_datetime(false);
    ax.xaxis_time_origin(1710063000.0);
    ax.clear_series();
    line(ax, "v", {0, 100}, {1, 2});
    table.show_figure(&figure);
    EXPECT_EQ(table.parse_x("12.5"), 12.5);
    EXPECT_EQ(table.parse_x("2024-03-10 09:31:00"), 60.0);
}

// ─── Sort and filter ─────────────────────────────────────────────────────────

TEST(DataTableOrder, SortsByAColumn)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {0, 1, 2, 3, 4}, {2, NONE, 1, 2, 3});

    DataTable  table;
    const auto sorted = [&](std::size_t column, bool descending)
    {
        table.show_figure(&figure);
        table.sort_by(DataTable::Sort{table.columns()[column].key, descending});
        table.show_figure(&figure);
        return texts(table, 0);
    };
    // Equal ones stay as they were, and those without a value come last.
    EXPECT_EQ(sorted(1, false), (Strings{"2", "0", "3", "4", "1"}));
    EXPECT_EQ(sorted(1, true), (Strings{"4", "0", "3", "2", "1"}));
    EXPECT_EQ(sorted(0, true), (Strings{"4", "3", "2", "1", "0"}));
    EXPECT_EQ(table.row_of(4), 0u);
    EXPECT_EQ(table.nearest_row(3.1), 1u);
    table.sort_by(std::nullopt);
    table.show_figure(&figure);
    EXPECT_EQ(texts(table, 0), (Strings{"0", "1", "2", "3", "4"}));
}

TEST(DataTableOrder, SortsLongColumns)
{
    constexpr std::size_t N = 400'000;
    Figure                figure;
    Axes&                 ax = figure.subplot(1, 1, 1);
    line(ax,
         "a",
         numbers(N, [](double i) { return i; }),
         numbers(N, [](double i) { return std::fmod(i * 7919.0, 100'003.0); }));

    DataTable table;
    table.show_figure(&figure);
    table.sort_by(DataTable::Sort{table.columns()[1].key, false});
    table.show_figure(&figure);
    ASSERT_EQ(table.rows(), N);
    std::size_t wrong = 0;
    for (std::size_t r = 1; r < N; ++r)
    {
        const double a = table.cell(r - 1, 1).value;
        const double b = table.cell(r, 1).value;
        wrong += a < b || (a == b && table.sample_of(r - 1) < table.sample_of(r)) ? 0 : 1;
    }
    EXPECT_EQ(wrong, 0u);
}

TEST(DataTableOrder, FiltersByAFormula)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "battery.current_a", {0, 1, 2, 3}, {7, 9, NONE, 10});
    line(ax, "speed", {0, 2, 3}, {0, 20, 30});

    DataTable  table;
    const auto rows = [&](const std::string& filter)
    {
        table.set_filter(filter);
        table.show_figure(&figure);
        return texts(table, 0);
    };
    EXPECT_EQ(rows("battery_current_a > 8"), (Strings{"1", "3"}));
    // The end of the name is enough, and so is the label.
    EXPECT_EQ(rows("current_a > 8"), (Strings{"1", "3"}));
    EXPECT_EQ(rows("$battery.current_a > 8"), (Strings{"1", "3"}));
    // A curve with other times counts with its value there.
    EXPECT_EQ(rows("speed == 10"), (Strings{"1"}));
    EXPECT_EQ(rows("t >= 2"), (Strings{"2", "3"}));
    EXPECT_EQ(rows("i == 2"), (Strings{"2"}));
    EXPECT_EQ(rows("deriv(speed) > 9 ? 1 : 0"), (Strings{"1", "2", "3"}));
    EXPECT_EQ(rows("  "), (Strings{"0", "1", "2", "3"}));
    EXPECT_EQ(table.filter_error(), "");

    EXPECT_EQ(rows("speed >"), (Strings{"0", "1", "2", "3"}));
    EXPECT_NE(table.filter_error(), "");
    EXPECT_EQ(rows("sped > 1"), (Strings{"0", "1", "2", "3"}));
    EXPECT_EQ(table.filter_error(),
              "There is no column sped. The columns are t, battery_current_a, speed");
    line(ax, "motor.current_a", {0, 1}, {1, 1});
    rows("current_a > 1");
    EXPECT_EQ(table.filter_error(), "current_a can be battery_current_a or motor_current_a");
}

TEST(DataTableOrder, ReadsCurvesInNoOrderAsTheCellsDo)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "rows", {0, 1, 2, 3, 4}, {0, 0, 0, 0, 0});
    line(ax, "down", {4, 2.5, 0}, {40, 25, 0});
    line(ax, "gap", {4, NONE, 2.5, 0}, {40, 3, 25, 0});
    line(ax, "random", {3, 0.1, 4, 2}, {30, 1, 40, 20});

    DataTable table;
    table.show_figure(&figure);
    for (std::size_t c = 2; c < 5; ++c)
    {
        SCOPED_TRACE(table.columns()[c].title);
        std::vector<double> shown;
        table.sort_by(std::nullopt);
        table.show_figure(&figure);
        for (std::size_t r = 0; r < 5; ++r)
            if (table.cell(r, c).value >= 10.0)
                shown.push_back(table.x_of(r));
        table.set_filter(table.columns()[c].name + " >= 10");
        table.show_figure(&figure);
        std::vector<double> kept;
        for (std::size_t r = 0; r < table.rows(); ++r)
            kept.push_back(table.x_of(r));
        EXPECT_EQ(kept, shown);
        EXPECT_FALSE(kept.empty());
        table.set_filter("");
        table.show_figure(&figure);
    }
}

TEST(DataTableOrder, NewSamplesOfALiveCurveCome)
{
    Figure      figure;
    Axes&       ax   = figure.subplot(1, 1, 1);
    LineSeries& a    = line(ax, "a", {0, 1, 2}, {1, 5, 6});
    LineSeries& slow = line(ax, "slow", {0, 1}, {1, 1});

    DataTable  table;
    auto       now  = DataTable::Clock::now();
    const auto show = [&](std::chrono::milliseconds later)
    {
        now += later;
        table.show_figure(&figure, nullptr, probe::ProbeMode::Interpolate, now);
        return texts(table, 0);
    };
    using std::chrono::milliseconds;
    table.set_filter("a > 4");
    EXPECT_EQ(show(milliseconds(0)), (Strings{"1", "2"}));
    const auto version = table.order_version();
    a.append(3.0, 7.0);
    a.append(4.0, 2.0);
    EXPECT_EQ(show(milliseconds(1)), (Strings{"1", "2", "3"}));
    EXPECT_EQ(table.order_version(), version);   // nothing moved

    // A curve that is behind: the row comes once it has a value there.
    table.set_filter("slow > 0");
    EXPECT_EQ(show(milliseconds(1)), (Strings{"0", "1"}));
    slow.append(3.0, 1.0);
    EXPECT_EQ(show(milliseconds(1)), (Strings{"0", "1", "2", "3"}));

    // Old samples go.
    table.set_filter("a > 4");
    show(milliseconds(1));
    a.trim_to_max_points(3);
    EXPECT_EQ(show(milliseconds(1)), (Strings{"2", "3"}));
    EXPECT_EQ(table.id_of(0), 2u);
    EXPECT_EQ(table.row_of(3), 1u);
    EXPECT_FALSE(table.row_of(1));

    // Newest first.
    table.set_filter("");
    table.sort_by(DataTable::Sort{table.columns()[0].key, true});
    EXPECT_EQ(show(milliseconds(1)), (Strings{"4", "3", "2"}));
    a.append(5.0, 0.0);
    EXPECT_EQ(show(milliseconds(1)), (Strings{"5", "4", "3", "2"}));

    // Sorting all of them again waits a moment.
    table.sort_by(DataTable::Sort{table.columns()[1].key, false});
    EXPECT_EQ(show(milliseconds(1)), (Strings{"5", "4", "2", "3"}));
    a.append(6.0, 1.0);
    EXPECT_EQ(show(milliseconds(1)), (Strings{"5", "4", "2", "3"}));
    EXPECT_TRUE(table.wants_frame());
    EXPECT_EQ(show(milliseconds(2000)), (Strings{"5", "6", "4", "2", "3"}));

    // Other samples altogether.
    a.set_x(std::vector<double>{0, 1});
    a.set_y(std::vector<double>{4, 3});
    EXPECT_EQ(show(milliseconds(1)), (Strings{"1", "0"}));
}

TEST(DataTableOrder, LongTablesAreSortedOnAnotherThread)
{
    constexpr std::size_t N = 200'000;
    Figure                figure;
    Axes&                 ax = figure.subplot(1, 1, 1);
    LineSeries&           a  = line(ax,
                         "a",
                         numbers(N, [](double i) { return i; }),
                         numbers(N, [](double i) { return -i; }));

    std::atomic<int> woken{0};
    DataTable        table;
    table.set_background([&] { ++woken; });
    table.show_figure(&figure);
    table.sort_by(DataTable::Sort{table.columns()[1].key, false});
    table.show_figure(&figure);
    // The rows stay as they are until then, and the samples may change.
    EXPECT_TRUE(table.working());
    EXPECT_EQ(table.rows(), N);
    EXPECT_EQ(table.text(0, 0), "0");
    a.append(static_cast<double>(N), 1.0);

    // The one asked for before is not waited for.
    table.set_filter("a <= -10");
    table.show_figure(&figure);
    EXPECT_TRUE(table.working());
    for (int i = 0; i < 2000 && table.working(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        table.show_figure(&figure);
    }
    EXPECT_FALSE(table.working());
    EXPECT_GE(woken.load(), 1);
    EXPECT_EQ(table.rows(), N - 10);
    EXPECT_EQ(table.text(0, 0), std::to_string(N - 1));

    // Closed while one runs.
    table.sort_by(DataTable::Sort{table.columns()[1].key, true});
    table.show_figure(&figure);
}

// ─── Of some cells ───────────────────────────────────────────────────────────

TEST(DataTableSummary, OfTheSelectedCells)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    line(ax, "a", {10, 20, 30, 40}, {1, NONE, 3, 100});
    line(ax, "b", {10, 20, 30, 40}, {-2, 5, 0.5, 100});

    DataTable table;
    table.show_figure(&figure);
    const auto& s = table.summarize(cells(0, 2, {0, 1, 2}));
    ASSERT_TRUE(s.complete());
    EXPECT_EQ(s.count, 5u);   // x does not count, nor does the gap
    EXPECT_DOUBLE_EQ(s.sum, 7.5);
    EXPECT_DOUBLE_EQ(s.mean(), 1.5);
    EXPECT_DOUBLE_EQ(s.min, -2.0);
    EXPECT_DOUBLE_EQ(s.max, 5.0);
    EXPECT_EQ(table.summarize(cells(1, 3, {0})).count, 3u);
    EXPECT_DOUBLE_EQ(table.summarize(cells(1, 3, {0})).min, 20.0);
    EXPECT_EQ(table.summarize(cells(1, 1, {1})).count, 0u);
    EXPECT_EQ(table.summarize(cells(3, 99, {1})).count, 1u);
}

TEST(DataTableSummary, OfManyCellsTakesSeveralFrames)
{
    constexpr std::size_t N = 1'000'000;
    Figure                figure;
    Axes&                 ax = figure.subplot(1, 1, 1);
    line(ax, "a", numbers(N, [](double i) { return i; }), numbers(N, [](double) { return 0.1; }));
    DataTable table;
    table.show_figure(&figure);
    const auto range = cells(0, N - 1, {1});
    EXPECT_FALSE(table.summarize(range, std::chrono::microseconds(0)).complete());
    int frames = 1;
    while (!table.summarize(range, std::chrono::microseconds(0)).complete())
    {
        table.show_figure(&figure);
        ++frames;
    }
    EXPECT_GT(frames, 100);
    EXPECT_EQ(table.summarize(range).count, N);
    EXPECT_DOUBLE_EQ(table.summarize(range).sum, 100'000.0);
}

TEST(DataTableCopy, IsTabSeparated)
{
    Figure figure;
    Axes&  ax = figure.subplot(1, 1, 1);
    ax.xlabel("t");
    line(ax, "a", {0, 1, 2}, {1.5, NONE, 3});
    line(ax, "b\tc", {0, 1, 2}, {1, 2, 3});

    DataTable table;
    table.show_figure(&figure);
    EXPECT_EQ(table.tsv(cells(0, 1, {0, 1, 2}), false, 1000), "0\t1.5\t1\n1\t\t2\n");
    EXPECT_EQ(table.tsv(cells(2, 2, {2, 1}), true, 1000), "b c\ta\n3\t3\n");
    EXPECT_FALSE(table.tsv(cells(0, 2, {0, 1, 2}), false, 10));
}
