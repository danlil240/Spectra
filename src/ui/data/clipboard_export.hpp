#pragma once

#include <functional>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "data/sample_view.hpp"

namespace spectra
{

class TimeZone;

// Convert series data to tab-separated values (TSV) suitable for pasting
// into spreadsheets, text editors, etc.
//
// Output format:
//   <label1>_x\t<label1>_y\t<label2>_x\t<label2>_y\t...
//   1.0\t2.0\t1.0\t3.0\t...
//   ...
//
// Missing values (when series have different lengths) are left empty.
// How the values of a column, stored relative to `offset`, are written: the
// shortest text that reads back to the same value, or for floats with an offset
// as many digits as their precision is worth.  CSV, Copy Data and the HTML table
// all write values this way.
struct ExportColumnFormat
{
    double offset    = 0.0;
    int    digits    = 0;       // significant digits, 0 = shortest
    bool   doubles   = false;   // some values are not floats
    double date_step = 0.0;     // > 0: dates (Unix seconds), written to this many seconds
    // The clock of the dates (nullptr: UTC), and whether each one ends with its offset.
    const TimeZone* zone        = nullptr;
    bool            with_offset = false;
};
ExportColumnFormat export_format_for_column(double offset, const data::SampleView& stored);
std::string        format_export_value(double stored, const ExportColumnFormat& format);

std::string series_to_tsv(const std::vector<const Series*>& series);

// Same table with @p sep between cells; with ',' (File > Export > CSV Data)
// header cells holding a comma, quote or newline are quoted (RFC 4180).
std::string series_to_delimited(const std::vector<const Series*>& series, char sep);

// ─── Table options (CSV export dialog, Copy Data) ───────────────────────────

struct SeriesTableOptions
{
    char sep = '\t';
    // Series with the same x values (e.g. columns of one CSV file) get one x
    // column, followed by one y column per series.  Off: every series gets its
    // own <label>_x / <label>_y pair.
    bool shared_x = false;
    // Header of the first shared x column ("" = "x"); further ones, for series
    // with other x values, are called <label of their first series>_x.
    std::string x_header;
    // Whether the x of the series are dates (unset = no): written as such.
    std::function<bool(const Series&)> x_is_date;
    // The clock those dates are written in (unset or nullptr = UTC).  Where it is not
    // UTC, times between commas end with their offset ("2026-10-25 02:30:00+02:00"), so
    // that they read back as the same times; between tabs the header names it.
    std::function<const TimeZone*(const Series&)> x_zone;
    // Keep only the rows whose x lies in the range this returns for the
    // series (false / unset = all rows).
    std::function<bool(const Series&, double& x_min, double& x_max)> x_range;
};

struct SeriesTableStats
{
    size_t series  = 0;   // series written
    size_t rows    = 0;   // data rows (the longest series)
    size_t columns = 0;   // x and y columns
};

// One cell of a table: quoted as CSV needs it (RFC 4180); as it is between tabs.
std::string delimited_cell(const std::string& text, char sep);

std::string series_to_table(const std::vector<const Series*>& series,
                            const SeriesTableOptions&         options,
                            SeriesTableStats*                 stats = nullptr);

struct CsvExportOptions
{
    // Only the rows inside each axes' current x range (what is on screen).
    bool visible_range_only = false;
    // One x column, named after the data's x column, for the series that share it.
    bool shared_x = true;
    // Non-empty: export only these series (the selection).
    std::vector<const Series*> only_series;
    // Non-empty: only the series of these axes (the ROI tool's subplot).
    std::vector<const Axes*> only_axes;
    // Only the rows with x in [x_min, x_max] (the ROI); wins over
    // visible_range_only.
    bool   x_range_set = false;
    double x_min       = 0.0;
    double x_max       = 0.0;
};

// True when any 2D axes of @p figure shows less than the x extent of its
// line / scatter data (the user zoomed or panned in): the CSV dialog then
// defaults to the visible range.
bool figure_is_x_zoomed(const Figure& figure);

// The table File > Export > CSV Data writes and Copy Data copies.  Empty when
// the figure has no 2D line / scatter series (or none of only_series).
std::string figure_series_table(const Figure&           figure,
                                const CsvExportOptions& options,
                                char                    sep,
                                SeriesTableStats*       stats = nullptr);

// What that table holds, without writing its text.
SeriesTableStats figure_table_stats(const Figure& figure, const CsvExportOptions& options);

// The file name to propose for the table: "<stem>.csv", but never the name of a
// CSV file that @p figure shows ("<stem>_export.csv" then).
std::string csv_export_name(const Figure& figure, const std::string& stem);

bool export_figure_csv(const Figure&           figure,
                       const std::string&      path,
                       const CsvExportOptions& options,
                       SeriesTableStats*       stats,
                       std::string*            error = nullptr);

// "6 series × 8,300 rows" for toasts.
std::string describe_table(const SeriesTableStats& stats);

// Writes every 2D line / scatter series of @p figure as CSV (File > Export >
// CSV Data).  False with a reason in @p error when there is nothing to export
// or the file cannot be written.
bool export_figure_csv(const Figure& figure, const std::string& path, std::string* error = nullptr);

}   // namespace spectra
