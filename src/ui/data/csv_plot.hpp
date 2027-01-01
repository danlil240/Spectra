#pragma once

// csv_plot.hpp — the one place that turns CsvData columns into series.
//
// The CSV Column Picker and the Data sidebar both plot through these helpers,
// so column base offsets, datetime axes, labels and layout bindings are
// applied the same way whichever route the user takes.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ui/commands/plot_kind.hpp"
#include "ui/data/csv_loader.hpp"

namespace spectra
{

class Axes;
class Figure;
class LineSeries;
class Series;

// X column value meaning "plot against the row number".
inline constexpr int CSV_ROW_INDEX = -1;

// Where the picker puts the selected columns.
enum class CsvPlotLayout : uint8_t
{
    SameAxes,      // every column on the target axes
    Subplots,      // one subplot per column, stacked, x shared and linked
    NewFigure,     // a fresh figure (subplots there when the ranges differ)
    MatchByName,   // each column on the plot that shows it already, of another file
};

// One more file with the columns of the picker's.
struct CsvPlotRun
{
    std::string                    path;
    std::shared_ptr<const CsvData> data;
};

// What the Column Picker hands to the host.
struct CsvPlotRequest
{
    std::string                    path;
    std::shared_ptr<const CsvData> data;
    int                            x_col = 0;     // CSV_ROW_INDEX for row numbers
    std::vector<int>               y_cols;        // in plot order
    int                            z_col  = -1;   // >= 0: 3D lines (x, y, z)
    CsvPlotLayout                  layout = CsvPlotLayout::SameAxes;
    // How each column is drawn (2D only): lines, an XY scatter against the x
    // column, one bar per row, or a histogram of the column's values.
    PlotKind kind = PlotKind::Line;
    // Sort the rows by the x column before plotting (for an x column that is
    // not in increasing order; otherwise the line joins the rows in file
    // order, which is right for a path but a scribble for a shuffled table).
    bool sort_by_x = false;
    // Where the file was dropped (window coordinates), when it was: a
    // SameAxes plot goes to the axes under that point.
    bool  has_drop_point = false;
    float drop_x         = 0.0f;
    float drop_y         = 0.0f;
    // Files plotted with this one, their columns at the same indices (and x made
    // the same way: csv_with_x_like()).
    std::vector<CsvPlotRun> more;
};

// For each of `columns`, the axes of `fig` with a curve of the column of that name
// against the same x (the formula `x_formula`, else `x_col`), whatever file it is
// from; null without one.  Transformed curves do not count.
std::vector<Axes*> csv_axes_with_columns(Figure&                 fig,
                                         const CsvData&          data,
                                         int                     x_col,
                                         const std::string&      x_formula,
                                         const std::vector<int>& columns);

std::vector<Axes*> csv_axes_with_columns(Figure& fig, const CsvPlotRequest& request);

// The curves of `fig` read from the CSV file or log that `series` is from, when it shows
// other files too; empty when not.  `name`: of that file, told apart from the
// others (csv_short_name()).
std::vector<Series*> csv_curves_of_file(const Figure& fig,
                                        const Series& series,
                                        std::string*  name = nullptr);

// The 2D axes of `fig` whose viewport holds (x, y); null when none does.
Axes* csv_axes_at(Figure& fig, float x, float y);

// Unit named in a header: "Voltage (V)" and "Time [ms]" give "V" and "ms",
// "" when there is none.
std::string csv_header_unit(std::string_view header);
// The unit of a column: from the row of units of the file, else the one in its header.
std::string csv_column_unit(const CsvData& data, size_t column);

// Lowest / highest absolute value of a column (NaN cells ignored).  False
// when it holds no finite value.
bool csv_column_range(const CsvData& data, size_t column, double& lo, double& hi);

// True when the column's values never decrease from one row to the next
// (empty cells skipped).  A line then reads left to right.
bool csv_column_increasing(const CsvData& data, size_t column);
bool csv_values_increasing(const std::vector<double>& values);

// A copy of `data` with its rows sorted by `column` (stable, empty cells
// last).  The preview rows are not reordered.
CsvData csv_sorted_by(const CsvData& data, size_t column);

// True when the value spans of the columns differ by more than 10x, so on one
// axes the widest would flatten the others.
bool csv_ranges_differ(const CsvData& data, const std::vector<int>& columns);

// Layout binding of column `y_col` plotted against `x_col` from the file at
// `path` (as plot_csv_column() records it): the x column is "" for the row
// number.  "" for a column that cannot be plotted, or is not in the file.
std::string csv_column_binding(const CsvData&     data,
                               const std::string& path,
                               int                x_col,
                               size_t             y_col);

// The file name of `source`, after as many of its folders as it takes to tell
// it from the other files of that name in `sources`: "run1/imu.csv".
std::string csv_short_name(std::string_view source, const std::vector<std::string>& sources);

// `name` with the file it is from, as short as tells it apart from the other files in
// `sources`: "alt (run1)".  Also for the fields of logs.
std::string file_label(const std::string&              name,
                       const std::string&              source,
                       const std::vector<std::string>& sources);
// True for a label that file_label() made, whatever the other files were.
bool is_file_label(std::string_view label, std::string_view name, std::string_view source);
// The name in a label that file_label() made for @p source, else the label.
std::string label_without_file(const std::string& label, std::string_view source);

// The label of a curve of column `column` that is read from the file `to` instead
// of `from`: another one when it names the file ("alt (run1)"), else `label`.
// `sources`: the files on its axes.
std::string csv_label_of_file(const std::string&              label,
                              const std::string&              column,
                              const std::string&              from,
                              const std::string&              to,
                              const std::vector<std::string>& sources);

// True when the view of `ax` is not the one auto_fit() gives: the user zoomed,
// panned or typed limits.  Adding data then keeps that view.
bool view_differs_from_fit(const Axes& ax);

// Whether column `column` of `other` can be plotted with that of `first`: both hold
// numbers, or both words.
bool same_kind_of_column(const CsvData& first, const CsvData& other, size_t column);

// Add column `y_col` against `x_col` (CSV_ROW_INDEX: row number) to `ax` as a
// line.  Applies both columns' base offsets, turns the datetime x axis on for
// a datetime x column, labels the series, sets the x label on an unlabelled
// axes, and records the layout binding.  Null (with `error`) when the column
// cannot be plotted (text column, no rows, bad index).  The axes is fitted to
// the new data unless the user zoomed it (view_differs_from_fit()).  `same_x`
// is a line just plotted from `data` against the same x column: its x samples
// are shared, not copied.
LineSeries* plot_csv_column(Axes&              ax,
                            const CsvData&     data,
                            const std::string& path,
                            int                x_col,
                            size_t             y_col,
                            std::string*       error  = nullptr,
                            const LineSeries*  same_x = nullptr);

// The same for any column: one of a few different words (CsvData::has_states())
// becomes a strip of states, any other one a line.
Series* plot_csv_signal(Axes&              ax,
                        const CsvData&     data,
                        const std::string& path,
                        int                x_col,
                        size_t             y_col,
                        std::string*       error  = nullptr,
                        const LineSeries*  same_x = nullptr);

// Plot a picker selection into `fig`.
//  - SameAxes: every column on `target` (the figure's first axes when null).
//  - Subplots: the figure becomes a column of subplots with a shared x axis,
//    one per selected column (existing subplots are kept above them).
//  - MatchByName: each column on its axes of csv_axes_with_columns(); nothing is
//    plotted when a column has none.
//  - z_col >= 0: 3D lines on a 3D axes of the figure (of the first file only).
//  - more: those files too.  Several columns get a subplot each, unless SameAxes
//    is asked for, with one line per file named after it.  A file has one colour
//    in all of them.
//  - kind: each column is plotted as a line, then drawn as a scatter / bar in
//    its place, or replaced by a histogram (histogram_now(): on the axes
//    when it shows nothing else, else in a new subplot; histogram subplots
//    do not share x).  Columns of words are states whatever the kind; a histogram
//    and 3D lines leave them out.
// Sets the y label when one column (or one common unit) goes on an axes.
// Returns the number of series added.
size_t plot_csv_selection(Figure& fig, Axes* target, const CsvPlotRequest& request);

// True when `fig` already shows series that do not come from the file at `path`.
bool figure_has_other_data(const Figure& fig, std::string_view path);

}   // namespace spectra
