#pragma once

// csv_picker_model.hpp — state and rules of the CSV Column Picker, without
// any drawing, so the selection behaviour can be unit tested.

#include <memory>
#include <string>
#include <vector>

#include "ui/data/csv_plot.hpp"

namespace spectra
{

class CsvPickerModel
{
   public:
    // Above this many plottable columns nothing is preselected.
    static constexpr size_t PRESELECT_LIMIT = 8;

    // Load a file's data and apply the defaults: x is the first numeric
    // column (the row index for a one-column file), every other numeric
    // column is selected when there are at most PRESELECT_LIMIT of them.
    void reset(std::shared_ptr<const CsvData> data);

    const CsvData*                        data() const { return data_.get(); }
    const std::shared_ptr<const CsvData>& shared_data() const { return data_; }

    int  x_col() const { return x_col_; }   // CSV_ROW_INDEX for the row number
    void set_x_col(int column);             // also deselects it as y
    // False when the x column is not in increasing order: the picker then
    // offers to sort the rows by x (sort_by_x()).
    bool x_in_order() const;
    bool sort_by_x() const { return sort_by_x_; }
    void set_sort_by_x(bool on) { sort_by_x_ = on; }
    // The x column holds dates that can be read day first or month first
    // (03/04/2024): the picker shows which one it took and lets the user
    // change it.  Changing it gives shared_data() the new times.
    bool         x_date_ambiguous() const;
    CsvDateOrder x_date_order() const;
    void         set_x_date_order(CsvDateOrder order);
    int          z_col() const { return z_col_; }   // -1: 2D
    void         set_z_col(int column);

    // Y selection, in the order the user picked the columns.
    const std::vector<int>& selected() const { return selected_; }
    bool                    is_selected(int column) const;
    void                    toggle(int column);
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
    // filter (text columns included; they are drawn disabled).
    std::vector<int> listed() const;
    size_t           plottable_count() const;

    // "3 selected: ch05, ch23, ch41" (long lists end in "+N more").
    std::string summary() const;
    // Why "Plot" is disabled, "" when it can plot.
    std::string blocked_reason() const;
    bool        can_plot() const { return blocked_reason().empty(); }

    // "Plot as" (S2-38): Line (default), Scatter (an XY scatter of each
    // column against the x column), Bar (one bar per row, at most
    // BAR_MAX_POINTS rows) or Histogram (of each column's values).
    PlotKind kind() const { return kind_; }
    void     set_kind(PlotKind kind) { kind_ = kind; }

    // Layout: follows suggested_layout() until the user picks one.
    void          choose_layout(CsvPlotLayout layout);
    bool          layout_chosen() const { return layout_chosen_; }
    CsvPlotLayout layout(bool figure_has_other_data) const;
    // New figure when the target already shows other data; subplots when the
    // selected columns' ranges differ by more than 10x; else the same axes.
    CsvPlotLayout suggested_layout(bool figure_has_other_data) const;

    CsvPlotRequest make_request(const std::string& path, bool figure_has_other_data) const;

   private:
    std::shared_ptr<const CsvData> data_;
    int                            x_col_ = 0;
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
    PlotKind     kind_                = PlotKind::Line;
    // x_in_order() scans the x column: cached per column.
    mutable int  x_order_col_ = -2;
    mutable bool x_in_order_  = true;
};

}   // namespace spectra
