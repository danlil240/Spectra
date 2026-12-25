#pragma once

// csv_runs.hpp — several CSV files with the same columns (runs of one test),
// plotted together from one column picker.

#include <memory>
#include <string>
#include <vector>

#include "ui/data/csv_plot.hpp"

namespace spectra
{

// The column names of the file at `path`, read from its first rows with
// `options`.  Empty when it cannot be read.
std::vector<std::string> csv_file_columns(const std::string& path, const CsvOptions& options);

// `data`, a file with the columns of `first`, with the x column `x_col` made as
// there: by the same formula, and dates that read both ways in the same order.
// Null, with `error`, when it has no such x.
std::shared_ptr<const CsvData> csv_with_x_like(const CsvData&                 first,
                                               int                            x_col,
                                               std::shared_ptr<const CsvData> data,
                                               std::string*                   error);

// What of `run` is not plotted by `request`, or needs a look, for the user:
// "alt is a text column".  "" when all is well.
std::string csv_run_problems(const CsvPlotRequest& request, const CsvPlotRun& run);

}   // namespace spectra
