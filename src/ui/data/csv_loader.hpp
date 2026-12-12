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
struct CsvData
{
    std::vector<std::string>        headers;   // Column names (generated if no header row)
    std::vector<std::vector<float>> columns;   // Column-major data (relative to column_offsets)
    // Per-column double-precision base offset.  Columns whose values exceed
    // float precision (datetimes, epoch timestamps, values above 1e6) are
    // stored as small relative floats; the absolute value of EVERY row is
    // column_offsets[c] + columns[c][i].  Zero for ordinary numeric columns.
    std::vector<double> column_offsets;
    // 1 for columns parsed from date/time text (absolute values are Unix
    // seconds): plot them with Axes::xaxis_datetime(true).
    std::vector<uint8_t> column_is_datetime;
    // 1 for columns where most cells are words (or none is a number): shown
    // greyed in pickers and not plottable.
    std::vector<uint8_t> column_is_text;
    // Raw cell text of the first rows, [row][column], for previews.
    std::vector<std::vector<std::string>> preview;
    size_t                                num_rows  = 0;
    size_t                                num_cols  = 0;
    char                                  delimiter = ',';
    std::string                           error;   // Non-empty on parse failure

    // False for text columns and out-of-range indices.
    bool plottable(size_t column) const;
    bool is_datetime(size_t column) const
    {
        return column < column_is_datetime.size() && column_is_datetime[column] != 0;
    }
    double offset(size_t column) const
    {
        return column < column_offsets.size() ? column_offsets[column] : 0.0;
    }
    // Header of a column, "Column N" when it has none.
    std::string header(size_t column) const;
};

// Parse a CSV file from disk.  `progress` (optional) is updated from 0 to 1
// while parsing, so a worker thread can report "Loading... N%".
CsvData parse_csv(const std::string& path, std::atomic<float>* progress = nullptr);

// Parse CSV text held in memory.
CsvData parse_csv_text(std::string_view text, std::atomic<float>* progress = nullptr);

// List .csv files in a directory (non-recursive).
std::vector<std::string> list_csv_files(const std::string& directory);

}   // namespace spectra
