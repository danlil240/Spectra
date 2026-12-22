#pragma once

// RosCsvExport — export ROS2-plotted data to CSV with dual ROS timestamps.
//
// Exports one or more series the caller collected.
// Each exported row contains:
//   timestamp_sec  — integer seconds component of the ROS2 message stamp
//   timestamp_nsec — nanoseconds remainder (0–999999999)
//   wall_clock     — wall-clock timestamp in seconds (float, may differ from stamp)
//   <field columns> — one column per exported series, named "<topic>/<field_path>"
//
// Export modes:
//   Full  — all data currently stored in each LineSeries
//   Range — only rows whose X value (timestamp_s) falls within [x_min, x_max]
//
// Alignment policy (multi-series):
//   With several series, the union of all distinct X timestamps is
//   used as the row set.  Missing values for a given series at a timestamp are
//   written as the configured missing_value string (default "").
//
// Usage:
//   RosCsvExport exporter;
//   exporter.config().separator = ',';
//   auto result = exporter.export_series(columns);
//   result.save_to_file("/tmp/imu_x.csv");
//
// Thread-safety: copy_samples() reads a LineSeries, so call it from the thread
// that appends to it.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace spectra
{
class LineSeries;
}

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// CsvExportConfig — controls formatting of all CSV output.
// ---------------------------------------------------------------------------

struct CsvExportConfig
{
    // Column separator character.  Default ','.
    char separator = ',';

    // Decimal precision for value columns.  Default 9.
    int precision = 9;

    // Decimal precision for the wall_clock column.  Default 9.
    int wall_clock_precision = 9;

    // String written when a series has no data point at a given timestamp row.
    // Default "".
    std::string missing_value;

    // If true, write a header row.  Default true.
    bool write_header = true;

    // Line ending.  Default "\n".
    std::string line_ending = "\n";

    // Seconds added to every plot X value before it is split into
    // timestamp_sec / timestamp_nsec / wall_clock.  Plots keep X relative to a
    // time origin (float); set this to the origin to write absolute stamps.
    double time_origin_s = 0.0;
    // The same origin in ns: exact timestamp_sec / timestamp_nsec.  0 = not set.
    int64_t time_origin_ns = 0;
};

// ---------------------------------------------------------------------------
// CsvExportResult — the result of one export operation.
// ---------------------------------------------------------------------------

struct CsvExportResult
{
    // True if export succeeded and at least one row was written.
    bool ok{false};

    // Human-readable error message (empty on success).
    std::string error;

    // Number of data rows written (not counting the header).
    size_t row_count{0};

    // Number of columns (including timestamp columns).
    size_t column_count{0};

    // The column headers (in order).
    std::vector<std::string> headers;

    // All rows: each row is a vector of string-encoded values aligned to headers.
    // row_data[i][j] is row i, column j.
    std::vector<std::vector<std::string>> row_data;

    // Serialize to a CSV string using the separator/line_ending that produced this result.
    std::string to_string() const;

    // Write to a file.  Returns true on success.
    bool save_to_file(const std::string& path) const;

    // Internal fields set by the exporter to support to_string() / save_to_file().
    char        separator_{','};
    std::string line_ending_{"\n"};
    bool        write_header_{true};
};

// ---------------------------------------------------------------------------
// RosCsvExport — main export class.
// ---------------------------------------------------------------------------

class RosCsvExport
{
   public:
    // Export mode.
    enum class RangeMode
    {
        Full,      // Export all data in the series
        Visible,   // Export only samples in [x_min, x_max]
    };

    RosCsvExport() = default;

    // Non-copyable.
    RosCsvExport(const RosCsvExport&)            = delete;
    RosCsvExport& operator=(const RosCsvExport&) = delete;
    RosCsvExport(RosCsvExport&&)                 = default;
    RosCsvExport& operator=(RosCsvExport&&)      = delete;

    // ---------- configuration --------------------------------------------

    CsvExportConfig&       config() { return config_; }
    const CsvExportConfig& config() const { return config_; }

    // Convenience setters.
    void set_separator(char sep) { config_.separator = sep; }
    void set_precision(int prec) { config_.precision = prec; }
    void set_missing_value(const std::string& v) { config_.missing_value = v; }

    // ---------- export ---------------------------------------------------

    // One exported series: a column name and its samples (X sorted ascending).
    struct SeriesData
    {
        std::string          column_name;
        std::vector<double>  x;    // timestamp_s
        std::vector<double>  y;    // value
        std::vector<int64_t> ns;   // timestamp_ns per sample (may be empty)
    };

    // Copy the samples of `series` as logical values, its x / y offsets included.
    static void copy_samples(const spectra::LineSeries& series, SeriesData& out);

    // Rows are the union of the X values of all series.
    CsvExportResult export_series(const std::vector<SeriesData>& series,
                                  RangeMode                      mode  = RangeMode::Full,
                                  double                         x_min = 0.0,
                                  double                         x_max = 0.0) const
    {
        return build_result(series, mode, x_min, x_max);
    }

    // ---------- low-level helpers (public for testing) -------------------

    // Convert a timestamp_s (seconds, as stored in LineSeries X) and the
    // corresponding timestamp_ns (nanoseconds, as stored in FieldSample) to
    // separate sec / nsec columns.
    //
    // When timestamp_ns == 0 the function falls back to deriving sec/nsec
    // from timestamp_s directly (treating it as a raw float seconds value).
    static void split_timestamp(double   timestamp_s,
                                int64_t  timestamp_ns,
                                int64_t& out_sec,
                                int64_t& out_nsec);

    // Format a double value with the given precision into a string.
    static std::string format_value(double v, int precision);

    // Format an int64 as a decimal string.
    static std::string format_int64(int64_t v);

    // Build a column header name from topic + field_path.
    // e.g. "/imu" + "linear_acceleration.x" → "/imu/linear_acceleration.x"
    static std::string make_column_name(const std::string& topic, const std::string& field_path);

    // Build the fixed timestamp columns header: timestamp_sec, timestamp_nsec,
    // wall_clock (always three columns regardless of value columns).
    static std::vector<std::string> timestamp_headers();

    // Populate timestamp string cells from a timestamp_s value.
    // timestamp_s is the X value from LineSeries (seconds as float).
    // Returns {sec_str, nsec_str, wall_clock_str}.
    std::vector<std::string> format_timestamp_cells(double timestamp_s, int64_t timestamp_ns) const;

   private:
    // Internal helper: build result from a set of (label, x[], y[], ns[]) tuples.
    // ns_data may be empty (timestamp_ns = 0 used as fallback).
    CsvExportResult build_result(const std::vector<SeriesData>& series,
                                 RangeMode                      mode,
                                 double                         x_min,
                                 double                         x_max) const;

    CsvExportConfig config_;
};

}   // namespace spectra::adapters::ros2
