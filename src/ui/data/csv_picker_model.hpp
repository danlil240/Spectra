#pragma once

// csv_picker_model.hpp — state and rules of the CSV Column Picker, without
// any drawing, so the selection behaviour can be unit tested.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_x_formula.hpp"

namespace spectra
{

// What the picker makes x from.
enum class CsvXSource : uint8_t
{
    Column,   // one column, or the row number
    SecondsFraction,
    Formula,
};

class CsvPickerModel
{
   public:
    // Above this many plottable columns nothing is preselected.
    static constexpr size_t PRESELECT_LIMIT = 8;

    // Load a file's data and apply the defaults: x is the first numeric
    // column (the row index for a one-column file), every other numeric
    // column is selected when there are at most PRESELECT_LIMIT of them.  Text
    // columns are selected only when there is no numeric one.
    void reset(std::shared_ptr<const CsvData> data);

    const CsvData*                        data() const { return data_.get(); }
    const std::shared_ptr<const CsvData>& shared_data() const { return data_; }

    int  x_col() const { return x_col_; }   // CSV_ROW_INDEX for the row number
    void set_x_col(int column);             // also deselects it as y

    // x can also be made from several columns: the seconds in one and their
    // fraction in another, or any formula (csv_x_formula.hpp).  x_col() is
    // CSV_ROW_INDEX then.  The first starts with the columns whose names tell,
    // the second with what x was before.  Columns that x is made from are
    // deselected as y; the user can select them again.
    CsvXSource                x_source() const { return x_source_; }
    bool                      has_two_numbers() const { return plottable_count() >= 2; }
    void                      use_seconds_fraction();
    const CsvSecondsFraction& seconds_fraction() const { return seconds_fraction_; }
    void                      set_seconds_fraction(const CsvSecondsFraction& columns);
    void                      use_x_formula();
    const std::string&        x_formula() const { return x_formula_; }
    // The text while it is typed, and when it is complete.
    void edit_x_formula(std::string formula);
    void finish_x_formula();
    // Why there is no x, "" when there is.
    const std::string& x_error() const { return x_error_; }
    // The computed x in one row.
    double x_at(size_t row);
    bool   x_is_datetime() const { return computed_ && computed_->is_datetime(); }
    // As the axis is called: "Time (s)", the formula, or the column.
    std::string x_name() const;
    std::string x_short_name() const;   // "X" for a formula
    // The file's data with the computed x, when there is one, as its last column,
    // and the index of the x column in it.
    std::shared_ptr<const CsvData> plot_data() const;
    int                            plot_x_col() const;

    // False when the x column is not in increasing order: the picker then
    // offers to sort the rows by x (sort_by_x()).
    bool x_in_order() const;
    bool sort_by_x() const { return sort_by_x_; }
    void set_sort_by_x(bool on) { sort_by_x_ = on; }
    // The x column holds dates that can be read day first or month first
    // (03/04/2024): the picker shows which one it took and lets the user
    // change it.  Changing it gives shared_data() the new times.
    bool         x_date_ambiguous() const { return x_date_column() >= 0; }
    int          x_date_column() const;   // the column with those dates, or -1
    CsvDateOrder x_date_order() const;
    void         set_x_date_order(CsvDateOrder order);
    int          z_col() const { return z_col_; }   // -1: 2D
    void         set_z_col(int column);

    // Y selection, in the order the user picked the columns.
    const std::vector<int>& selected() const { return selected_; }
    // A column of numbers, or one of words that can be plotted as states.
    bool can_select(int column) const;
    bool is_selected(int column) const;
    void toggle(int column);
    // Click on a row.  With `range` (Shift) every listed column between the
    // previously clicked one and this one takes the clicked row's new state.
    void click(int column, bool range);
    void select_all_listed();
    void clear_selection();
    // Selection in column order (what "Plot" sends).
    std::vector<int> selected_in_column_order() const;

    // Case-insensitive substring filter on the header.
    void               set_filter(std::string filter);
    const std::string& filter() const { return filter_; }
    // Columns shown in the Y list: all but the X and Z columns that match the
    // filter (columns that cannot be plotted included; they are drawn disabled).
    std::vector<int> listed() const;
    size_t           plottable_count() const;

    // "3 selected: ch05, ch23, ch41" (long lists end in "+N more").
    std::string summary() const;
    // Why "Plot" is disabled, "" when it can plot.
    std::string blocked_reason() const;
    bool        can_plot() const { return blocked_reason().empty(); }

    // "Plot as" (S2-38): Line (default), Scatter (an XY scatter of each
    // column against the x column), Bar (one bar per row, at most
    // BAR_MAX_POINTS rows), Histogram (of each column's values) or States (a
    // band per value).  Text columns are always states.
    PlotKind kind() const { return kind_; }
    void     set_kind(PlotKind kind) { kind_ = kind; }

    // Layout: follows suggested_layout() until the user picks one.
    void          choose_layout(CsvPlotLayout layout);
    bool          layout_chosen() const { return layout_chosen_; }
    CsvPlotLayout layout(bool figure_has_other_data) const;
    // New figure when the target already shows other data; subplots when the
    // selected columns' ranges differ by more than 10x, or for several columns of
    // several files; else the same axes.
    CsvPlotLayout suggested_layout(bool figure_has_other_data) const;

    // How many other files are plotted with this one.
    void   set_more_files(size_t count) { more_files_ = count; }
    size_t more_files() const { return more_files_; }

    CsvPlotRequest make_request(const std::string& path, bool figure_has_other_data) const;

   private:
    std::string         kind_blocked_reason() const;
    void                compute_x();
    std::vector<size_t> ambiguous_x_dates() const;   // the columns of x that read both ways

    std::shared_ptr<const CsvData> data_;
    int                            x_col_    = 0;
    CsvXSource                     x_source_ = CsvXSource::Column;
    CsvSecondsFraction             seconds_fraction_;
    std::string                    x_formula_;
    std::string                    x_error_;
    std::unique_ptr<CsvFormula>    computed_;   // x_formula_ over data_
    std::vector<size_t>            x_reads_;    // its columns when it was last complete
    int                            z_col_ = -1;
    std::vector<int>               selected_;
    std::string                    filter_;
    int                            anchor_        = -1;
    CsvPlotLayout                  layout_        = CsvPlotLayout::SameAxes;
    bool                           layout_chosen_ = false;
    // suggested_layout() scans the selected columns: cached per selection.
    mutable bool ranges_differ_       = false;
    mutable bool ranges_differ_valid_ = false;
    bool         sort_by_x_           = false;
    size_t       more_files_          = 0;
    PlotKind     kind_                = PlotKind::Line;
    // x_in_order() scans the x column: cached per column.  A computed x is
    // scanned when its formula is complete.
    mutable int x_order_col_ = -2;
    // Whether a column has few enough values to be states, per column once asked.
    mutable std::vector<std::optional<bool>> few_values_;
    mutable bool                             x_in_order_ = true;
};

}   // namespace spectra
