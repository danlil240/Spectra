#pragma once

// Headless CSV export of ULog fields (spectra-px4 --export-csv).
//
// Reads the log through the src/io/logs reader; no window, no GPU, no ImGui.
//
// Layout: one time column ("time_s") followed by one column per requested
// field, named exactly as requested ("vehicle_attitude.q[0]").
//
//   Without resampling   the rows are the union of all the fields' timestamps.
//                        A field with no sample at a row's time has an empty
//                        cell there (fields of one topic share their rows).
//   With resampling      the rows are a uniform grid, `resample_hz` apart;
//                        each cell holds the field's latest sample at or before
//                        the row time (sample and hold) and stays empty until
//                        the field's first sample.
//
// Time is seconds since the log's first data timestamp, unless `boot_time` is
// set (then seconds since boot as logged).  `t0_s` / `t1_s` use the same time
// base and bound the rows inclusively.

#include "io/logs/log_reader.hpp"

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace spectra::px4
{

struct Px4CsvExportOptions
{
    // "topic.field" entries: "vehicle_attitude.q[0]", "sensor_gps[1].lat" (a
    // further instance of a multi-instance topic), "vehicle_local_position.x".
    // "topic/1.field" is accepted for instance 1 as well.
    std::vector<std::string> columns;
    std::optional<double>    t0_s;
    std::optional<double>    t1_s;
    double                   resample_hz{0.0};   // 0 = union of timestamps
    bool                     boot_time{false};
};

struct Px4CsvExportStats
{
    size_t rows{0};
    size_t columns{0};   // field columns, without the time column
};

// A column that has been read: its header, times in the time base of the file
// (seconds, ascending) and values.
struct Px4CsvColumn
{
    std::string         name;
    std::vector<double> t;
    std::vector<double> v;
};

// Most rows a resampled export may write; a larger request is refused.
constexpr size_t kPx4CsvMaxResampledRows = 50'000'000;

// Index of the field named by `spec` ("topic.field") in reader.fields().
// On failure returns nullopt and sets `error` (naming the topic's fields when
// the topic exists, and the closest topics otherwise).
std::optional<size_t> px4_resolve_csv_column(const logs::LogReader& reader,
                                             const std::string&     spec,
                                             std::string&           error);

// True when `spec` names a logged field or a derived signal (see
// px4_derived.hpp) whose inputs the log holds.  Sets `error` otherwise.
bool px4_csv_column_known(const logs::LogReader& reader,
                          const std::string&     spec,
                          std::string&           error);

// Reads the column `spec` names: times in seconds (boot time) and values.
bool px4_read_csv_column(const logs::LogReader& reader,
                         const std::string&     spec,
                         std::vector<double>&   t,
                         std::vector<double>&   v,
                         std::string&           error);

// Writes the CSV for `opts` to `out`.  `time_origin_s` is subtracted from the
// logged times (seconds, pass 0 for boot time).  False with `error` set when a
// column does not resolve, an option is invalid or nothing falls in the range.
bool px4_export_csv(const logs::LogReader&     reader,
                    const Px4CsvExportOptions& opts,
                    double                     time_origin_s,
                    std::ostream&              out,
                    Px4CsvExportStats&         stats,
                    std::string&               error);

// The same for columns that have been read; `opts.columns` and `opts.boot_time`
// do not matter.
bool px4_write_csv(std::vector<Px4CsvColumn>  columns,
                   const Px4CsvExportOptions& opts,
                   std::ostream&              out,
                   Px4CsvExportStats&         stats,
                   std::string&               error);

// Closes the CSV at `path`, which is `written` as far as the stream knows.  False with `error`
// set when it could not all be written (a full disk); then the file is removed.
bool px4_close_csv(std::ofstream& file, const std::string& path, bool written, std::string& error);

// Opens `ulog_path`, writes the CSV to `csv_path`, prints problems to `err`.
// Returns the process exit code: 0 on success, 1 otherwise.  The output file is
// removed again when the export fails.
int px4_export_csv_file(const std::string&         ulog_path,
                        const std::string&         csv_path,
                        const Px4CsvExportOptions& opts,
                        std::ostream&              err);

}   // namespace spectra::px4
