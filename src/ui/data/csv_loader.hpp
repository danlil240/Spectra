#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

// Lightweight CSV parser for numeric data.
//  - Separator: comma, semicolon, tab or pipe, voted over the first 20 lines;
//    runs of spaces when no line holds any of them (delimiter ' ').
//  - Leading '#' / '//' comment lines and blank lines are skipped.
//  - The first remaining row is a header if it contains a non-numeric field.
//  - Missing or unreadable cells are NaN (drawn as gaps), never 0.
//  - Dates: 2024-03-10, 20240310, 10 Mar 2024, 10.03.2024, 10/03/2024 and
//    3/10/2024, each alone or with a time (09:30, 9:30:15.250, 9:30 PM, 09:30
//    UTC), and times alone.
//    Digits alone are a number.  Only 14 (20240310093015) are a date, when every
//    number of the column reads as one from 1900 to 2199.

// Which number of a date such as 10/03/2024 is the day.
enum class CsvDateOrder : uint8_t
{
    None,   // no such dates: numbers, text, or dates that start with the year
    DayFirst,
    MonthFirst,
};

struct CsvData
{
    std::vector<std::string>         headers;   // Column names (generated if no header row)
    std::vector<std::vector<double>> columns;   // Column-major data, as written in the file
    // 1 for columns parsed from date/time text (values are Unix seconds; a
    // time alone counts from 1970-01-01): plot them with
    // Axes::xaxis_datetime(true).
    std::vector<uint8_t> column_is_datetime;
    // How the dates of a column were read.  The whole column decides: one 13
    // or more settles it.  When nothing does (every date reads both ways) the
    // column is ambiguous: the order is a guess that the user has to see and
    // can change (csv_with_date_order()).
    std::vector<CsvDateOrder> column_date_order;
    std::vector<uint8_t>      column_date_ambiguous;
    // 1 for columns where most cells are words (or none is a number): shown
    // greyed in pickers and not plottable.
    std::vector<uint8_t> column_is_text;
    // Raw cell text of the first rows, [row][column], for previews.
    std::vector<std::vector<std::string>> preview;
    size_t                                num_rows  = 0;
    size_t                                num_cols  = 0;
    char                                  delimiter = ',';
    // Cells of number and date columns that are neither (drawn as gaps; empty
    // ones and "NA" are not counted), and rows with more cells than columns
    // (the rest is ignored).  The first of each by line of the file, from 1.
    size_t      unreadable_cells      = 0;
    size_t      first_unreadable_line = 0;
    size_t      long_rows             = 0;
    size_t      first_long_line       = 0;
    std::string error;   // Non-empty on parse failure

    // False for text columns and out-of-range indices.
    bool plottable(size_t column) const;
    bool is_datetime(size_t column) const
    {
        return column < column_is_datetime.size() && column_is_datetime[column] != 0;
    }
    CsvDateOrder date_order(size_t column) const
    {
        return column < column_date_order.size() ? column_date_order[column] : CsvDateOrder::None;
    }
    bool ambiguous_date(size_t column) const
    {
        return column < column_date_ambiguous.size() && column_date_ambiguous[column] != 0;
    }
    // Header of a column, "Column N" when it has none.
    std::string header(size_t column) const;
};

// Parse a CSV file from disk.  `progress` (optional) is updated from 0 to 1
// while parsing, so a worker thread can report "Loading... N%".  Once `*cancel`
// is set, parsing stops soon with the error "Cancelled" and no data.
CsvData parse_csv(const std::string&       path,
                  std::atomic<float>*      progress = nullptr,
                  const std::atomic<bool>* cancel   = nullptr);

// Parse CSV text held in memory.
CsvData parse_csv_text(std::string_view         text,
                       std::atomic<float>*      progress = nullptr,
                       const std::atomic<bool>* cancel   = nullptr);

// What of the file did not make it into the data, for the user; "" when all did.
std::string csv_problems(const CsvData& data);

// The same data with the dates of an ambiguous column read in `order`.  Other
// columns, and orders the column already has, are left as they are.
CsvData csv_with_date_order(CsvData data, size_t column, CsvDateOrder order);

}   // namespace spectra
