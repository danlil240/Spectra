#include "ui/data/csv_picker_model.hpp"

#include <algorithm>
#include <cctype>

namespace spectra
{

namespace
{

std::string lower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(),
                   out.end(),
                   out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

}   // namespace

void CsvPickerModel::reset(std::shared_ptr<const CsvData> data)
{
    data_ = std::move(data);
    selected_.clear();
    filter_.clear();
    anchor_              = -1;
    z_col_               = -1;
    x_col_               = CSV_ROW_INDEX;
    layout_              = CsvPlotLayout::SameAxes;
    layout_chosen_       = false;
    ranges_differ_valid_ = false;
    sort_by_x_           = false;
    kind_                = PlotKind::Line;
    x_order_col_         = -2;
    if (!data_)
        return;

    std::vector<int> plottable;
    for (size_t c = 0; c < data_->num_cols; ++c)
    {
        if (data_->plottable(c))
            plottable.push_back(static_cast<int>(c));
    }
    // One numeric column: plot it against the row number, not against itself.
    if (plottable.size() >= 2)
    {
        x_col_ = plottable.front();
        plottable.erase(plottable.begin());
    }
    if (plottable.size() <= PRESELECT_LIMIT)
        selected_ = plottable;
}

void CsvPickerModel::set_x_col(int column)
{
    x_col_ = column;
    selected_.erase(std::remove(selected_.begin(), selected_.end(), column), selected_.end());
    if (z_col_ == column)
        z_col_ = -1;
    ranges_differ_valid_ = false;
}

bool CsvPickerModel::x_in_order() const
{
    if (!data_ || x_col_ < 0)
        return true;
    if (x_order_col_ != x_col_)
    {
        x_in_order_  = csv_column_increasing(*data_, static_cast<size_t>(x_col_));
        x_order_col_ = x_col_;
    }
    return x_in_order_;
}

bool CsvPickerModel::x_date_ambiguous() const
{
    return data_ && x_col_ >= 0 && data_->ambiguous_date(static_cast<size_t>(x_col_));
}

CsvDateOrder CsvPickerModel::x_date_order() const
{
    return data_ && x_col_ >= 0 ? data_->date_order(static_cast<size_t>(x_col_))
                                : CsvDateOrder::None;
}

void CsvPickerModel::set_x_date_order(CsvDateOrder order)
{
    if (!x_date_ambiguous() || order == x_date_order())
        return;
    data_ = std::make_shared<const CsvData>(
        csv_with_date_order(*data_, static_cast<size_t>(x_col_), order));
    x_order_col_ = -2;
}

void CsvPickerModel::set_z_col(int column)
{
    z_col_ = column;
    if (column >= 0)
        selected_.erase(std::remove(selected_.begin(), selected_.end(), column), selected_.end());
    ranges_differ_valid_ = false;
}

bool CsvPickerModel::is_selected(int column) const
{
    return std::find(selected_.begin(), selected_.end(), column) != selected_.end();
}

void CsvPickerModel::toggle(int column)
{
    if (!data_ || column < 0 || !data_->plottable(static_cast<size_t>(column)) || column == x_col_)
        return;
    const auto it = std::find(selected_.begin(), selected_.end(), column);
    if (it != selected_.end())
        selected_.erase(it);
    else
        selected_.push_back(column);
    ranges_differ_valid_ = false;
}

void CsvPickerModel::click(int column, bool range)
{
    if (!data_ || column < 0 || !data_->plottable(static_cast<size_t>(column)))
        return;
    const bool turn_on = !is_selected(column);
    if (range && anchor_ >= 0 && anchor_ != column)
    {
        const std::vector<int> rows = listed();
        const auto             a    = std::find(rows.begin(), rows.end(), anchor_);
        const auto             b    = std::find(rows.begin(), rows.end(), column);
        if (a != rows.end() && b != rows.end())
        {
            const auto [first, last] = std::minmax(a, b);
            for (auto it = first; it <= last; ++it)
            {
                if (is_selected(*it) != turn_on)
                    toggle(*it);
            }
            anchor_ = column;
            return;
        }
    }
    toggle(column);
    anchor_ = column;
}

void CsvPickerModel::select_all_listed()
{
    if (!data_)
        return;
    for (int c : listed())
    {
        if (data_->plottable(static_cast<size_t>(c)) && !is_selected(c))
            selected_.push_back(c);
    }
    ranges_differ_valid_ = false;
}

void CsvPickerModel::clear_selection()
{
    selected_.clear();
    anchor_              = -1;
    ranges_differ_valid_ = false;
}

std::vector<int> CsvPickerModel::selected_in_column_order() const
{
    std::vector<int> sorted = selected_;
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

void CsvPickerModel::set_filter(std::string filter)
{
    filter_ = std::move(filter);
}

std::vector<int> CsvPickerModel::listed() const
{
    std::vector<int> out;
    if (!data_)
        return out;
    const std::string needle = lower(filter_);
    for (size_t c = 0; c < data_->num_cols; ++c)
    {
        const int col = static_cast<int>(c);
        if (col == x_col_ || col == z_col_)
            continue;
        if (!needle.empty() && lower(data_->header(c)).find(needle) == std::string::npos)
            continue;
        out.push_back(col);
    }
    return out;
}

size_t CsvPickerModel::plottable_count() const
{
    size_t n = 0;
    if (data_)
    {
        for (size_t c = 0; c < data_->num_cols; ++c)
            n += data_->plottable(c) ? 1 : 0;
    }
    return n;
}

std::string CsvPickerModel::summary() const
{
    if (!data_ || selected_.empty())
        return "Nothing selected";
    static constexpr size_t NAMED = 4;
    const std::vector<int>  cols  = selected_in_column_order();
    std::string             out   = std::to_string(cols.size()) + " selected: ";
    for (size_t i = 0; i < cols.size() && i < NAMED; ++i)
    {
        if (i > 0)
            out += ", ";
        out += data_->header(static_cast<size_t>(cols[i]));
    }
    if (cols.size() > NAMED)
        out += ", +" + std::to_string(cols.size() - NAMED) + " more";
    return out;
}

std::string CsvPickerModel::blocked_reason() const
{
    if (!data_)
        return "No file loaded";
    if (!data_->error.empty())
        return data_->error;
    if (data_->num_rows == 0)
        return "The file has no data rows";
    if (plottable_count() == 0)
        return "The file has no numeric columns";
    if (selected_.empty())
        return "Select at least one column to plot";
    if (kind_ == PlotKind::Bar && z_col_ < 0 && data_->num_rows > BAR_MAX_POINTS)
        return std::to_string(data_->num_rows) + " rows are too many for one bar each (at most "
               + std::to_string(BAR_MAX_POINTS) + "): plot as Histogram or Line";
    return {};
}

void CsvPickerModel::choose_layout(CsvPlotLayout layout)
{
    layout_        = layout;
    layout_chosen_ = true;
}

CsvPlotLayout CsvPickerModel::suggested_layout(bool figure_has_other_data) const
{
    if (figure_has_other_data)
        return CsvPlotLayout::NewFigure;
    if (!ranges_differ_valid_)
    {
        ranges_differ_ = data_ && selected_.size() >= 2 && csv_ranges_differ(*data_, selected_);
        ranges_differ_valid_ = true;
    }
    return ranges_differ_ ? CsvPlotLayout::Subplots : CsvPlotLayout::SameAxes;
}

CsvPlotLayout CsvPickerModel::layout(bool figure_has_other_data) const
{
    return layout_chosen_ ? layout_ : suggested_layout(figure_has_other_data);
}

CsvPlotRequest CsvPickerModel::make_request(const std::string& path,
                                            bool               figure_has_other_data) const
{
    CsvPlotRequest r;
    r.path      = path;
    r.data      = data_;
    r.x_col     = x_col_;
    r.y_cols    = selected_in_column_order();
    r.z_col     = z_col_;
    r.layout    = layout(figure_has_other_data);
    r.sort_by_x = sort_by_x_ && !x_in_order();
    r.kind      = z_col_ >= 0 ? PlotKind::Line : kind_;
    return r;
}

}   // namespace spectra
