#include "ui/data/csv_picker_model.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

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
    more_files_          = 0;
    kind_                = PlotKind::Line;
    x_order_col_         = -2;
    x_source_            = CsvXSource::Column;
    computed_.reset();
    x_formula_.clear();
    x_error_.clear();
    few_values_.clear();
    if (!data_)
        return;

    std::vector<int> plottable;
    std::vector<int> states;
    for (size_t c = 0; c < data_->num_cols; ++c)
    {
        if (data_->plottable(c))
            plottable.push_back(static_cast<int>(c));
        else if (data_->has_states(c))
            states.push_back(static_cast<int>(c));
    }
    // One numeric column: plot it against the row number, not against itself,
    // unless there are states to plot against it.
    if (plottable.size() >= 2 || (plottable.size() == 1 && !states.empty()))
    {
        x_col_ = plottable.front();
        plottable.erase(plottable.begin());
    }
    if (plottable.empty())
        plottable = states;
    if (plottable.size() <= PRESELECT_LIMIT)
        selected_ = plottable;
}

void CsvPickerModel::set_x_col(int column)
{
    x_col_    = column;
    x_source_ = CsvXSource::Column;
    computed_.reset();
    x_error_.clear();
    selected_.erase(std::remove(selected_.begin(), selected_.end(), column), selected_.end());
    if (z_col_ == column)
        z_col_ = -1;
    ranges_differ_valid_ = false;
}

void CsvPickerModel::compute_x()
{
    x_error_.clear();
    computed_.reset();
    if (!data_)
        return;
    computed_                       = std::make_unique<CsvFormula>(*data_, x_formula_);
    const std::vector<size_t> dates = ambiguous_x_dates();
    if (std::any_of(dates.begin(),
                    dates.end(),
                    [&](size_t c) { return data_->date_order(c) != data_->date_order(dates[0]); }))
    {
        data_     = std::make_shared<const CsvData>(csv_with_formula_dates(*data_, x_formula_));
        computed_ = std::make_unique<CsvFormula>(*data_, x_formula_);
    }
    x_error_ = computed_->error();
}

void CsvPickerModel::use_seconds_fraction()
{
    if (!has_two_numbers())
        return;
    if (const auto named = find_seconds_fraction(*data_))
    {
        set_seconds_fraction(*named);
        return;
    }
    // The column that is x now, and the one after it.
    const auto next = [&](int from)
    {
        const int n = static_cast<int>(data_->num_cols);
        for (int i = 0; i < n; ++i)
            if (const int c = (from + i) % n; data_->plottable(static_cast<size_t>(c)))
                return c;
        return 0;
    };
    CsvSecondsFraction columns;
    columns.seconds  = next(std::max(x_col_, 0));
    columns.fraction = next(columns.seconds + 1);
    columns.unit     = guess_fraction_unit(*data_, static_cast<size_t>(columns.fraction));
    set_seconds_fraction(columns);
}

void CsvPickerModel::set_seconds_fraction(const CsvSecondsFraction& columns)
{
    if (!data_)
        return;
    if (x_source_ == CsvXSource::Column)
        x_reads_.clear();
    x_source_         = CsvXSource::SecondsFraction;
    x_col_            = CSV_ROW_INDEX;
    seconds_fraction_ = columns;
    x_formula_        = seconds_fraction_formula(*data_, columns);
    compute_x();
    finish_x_formula();
}

void CsvPickerModel::use_x_formula()
{
    if (!data_ || x_source_ == CsvXSource::Formula)
        return;
    if (x_source_ == CsvXSource::Column)
    {
        x_reads_.clear();
        x_formula_.clear();
        if (const auto named = find_seconds_fraction(*data_))
            x_formula_ = seconds_fraction_formula(*data_, *named);
        else if (x_col_ >= 0)
            x_formula_ = csv_formula_names(*data_)[static_cast<size_t>(x_col_)];
    }
    x_source_ = CsvXSource::Formula;
    x_col_    = CSV_ROW_INDEX;
    compute_x();
    finish_x_formula();
}

void CsvPickerModel::edit_x_formula(std::string formula)
{
    if (x_source_ != CsvXSource::Formula || formula == x_formula_)
        return;
    x_formula_   = std::move(formula);
    x_in_order_  = true;   // not known before it is complete
    x_order_col_ = -2;
    compute_x();
}

void CsvPickerModel::finish_x_formula()
{
    if (!computed_ || !computed_->error().empty())
        return;
    for (const size_t c : computed_->columns())
    {
        if (std::find(x_reads_.begin(), x_reads_.end(), c) != x_reads_.end())
            continue;
        const int column = static_cast<int>(c);
        selected_.erase(std::remove(selected_.begin(), selected_.end(), column), selected_.end());
        if (z_col_ == column)
            z_col_ = -1;
    }
    x_reads_             = computed_->columns();
    ranges_differ_valid_ = false;

    const std::vector<double> x = computed_->values();
    x_in_order_                 = csv_values_increasing(x);
    x_order_col_                = -2;
    x_error_ = std::any_of(x.begin(), x.end(), [](double v) { return !std::isnan(v); })
                   ? ""
                   : "No row has a number in every column of X";
}

double CsvPickerModel::x_at(size_t row)
{
    return computed_ ? computed_->at(row) : std::nan("");
}

std::string CsvPickerModel::x_name() const
{
    switch (x_source_)
    {
        case CsvXSource::SecondsFraction:
            return x_is_datetime() ? "Time" : "Time (s)";
        case CsvXSource::Formula:
            return x_formula_;
        case CsvXSource::Column:
            break;
    }
    return data_ && x_col_ >= 0 ? data_->header(static_cast<size_t>(x_col_)) : "the row number";
}

std::string CsvPickerModel::x_short_name() const
{
    return x_source_ == CsvXSource::Formula ? "X" : x_name();
}

std::shared_ptr<const CsvData> CsvPickerModel::plot_data() const
{
    if (!computed_ || !x_error_.empty())
        return data_;
    return std::make_shared<const CsvData>(csv_with_x_formula(*data_, x_formula_, x_name()));
}

int CsvPickerModel::plot_x_col() const
{
    return computed_ && x_error_.empty() ? static_cast<int>(data_->num_cols) : x_col_;
}

bool CsvPickerModel::x_in_order() const
{
    if (computed_)
        return !x_error_.empty() || x_in_order_;
    if (!data_ || x_col_ < 0)
        return true;
    if (x_order_col_ != x_col_)
    {
        x_in_order_  = csv_column_increasing(*data_, static_cast<size_t>(x_col_));
        x_order_col_ = x_col_;
    }
    return x_in_order_;
}

std::vector<size_t> CsvPickerModel::ambiguous_x_dates() const
{
    std::vector<size_t> out;
    if (computed_)
        out = computed_->columns();
    else if (x_col_ >= 0)
        out.push_back(static_cast<size_t>(x_col_));
    std::erase_if(out, [&](size_t c) { return !data_ || !data_->ambiguous_date(c); });
    return out;
}

int CsvPickerModel::x_date_column() const
{
    const std::vector<size_t> dates = ambiguous_x_dates();
    return dates.empty() ? -1 : static_cast<int>(dates.front());
}

CsvDateOrder CsvPickerModel::x_date_order() const
{
    if (const int c = x_date_column(); c >= 0)
        return data_->date_order(static_cast<size_t>(c));
    return data_ && x_col_ >= 0 ? data_->date_order(static_cast<size_t>(x_col_))
                                : CsvDateOrder::None;
}

void CsvPickerModel::set_x_date_order(CsvDateOrder order)
{
    if (!x_date_ambiguous() || order == x_date_order())
        return;
    CsvData data = *data_;
    for (const size_t c : ambiguous_x_dates())
        data = csv_with_date_order(std::move(data), c, order);
    data_        = std::make_shared<const CsvData>(std::move(data));
    x_order_col_ = -2;
    if (computed_)
    {
        compute_x();
        finish_x_formula();
    }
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

bool CsvPickerModel::can_select(int column) const
{
    if (!data_ || column < 0)
        return false;
    const auto c = static_cast<size_t>(column);
    return data_->plottable(c) || data_->has_states(c);
}

void CsvPickerModel::toggle(int column)
{
    if (!can_select(column) || column == x_col_)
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
    if (!can_select(column))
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
        if (can_select(c) && !is_selected(c))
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

// Why the selection cannot be drawn as kind(), "" when it can.
std::string CsvPickerModel::kind_blocked_reason() const
{
    const bool is_3d = z_col_ >= 0;
    for (const int column : selected_)
    {
        const auto c = static_cast<size_t>(column);
        if (data_->has_states(c))
        {
            if (is_3d || kind_ == PlotKind::Histogram)
                return data_->header(c) + " is a text column: "
                       + (is_3d ? "it cannot be plotted in 3D" : "a histogram needs numbers");
        }
        else if (!is_3d && kind_ == PlotKind::States)
        {
            few_values_.resize(data_->num_cols);
            if (!few_values_[c])
                few_values_[c] = states_blocked_reason(SampleChunk({}, data_->columns[c])).empty();
            if (!*few_values_[c])
                return data_->header(c) + ": "
                       + states_blocked_reason(SampleChunk({}, data_->columns[c]));
        }
    }
    if (kind_ == PlotKind::Bar && !is_3d && data_->num_rows > BAR_MAX_POINTS)
        return std::to_string(data_->num_rows) + " rows are too many for one bar each (at most "
               + std::to_string(BAR_MAX_POINTS) + "): plot as Histogram or Line";
    return {};
}

std::string CsvPickerModel::blocked_reason() const
{
    if (!data_)
        return "No file loaded";
    if (!data_->error.empty())
        return data_->error;
    if (data_->num_rows == 0)
        return "The file has no data rows";
    bool any = false;
    for (size_t c = 0; c < data_->num_cols && !any; ++c)
        any = can_select(static_cast<int>(c));
    if (!any)
        return "The file has no numeric columns";
    if (!x_error_.empty())
        return "The X axis has no values yet";
    if (selected_.empty())
        return "Select at least one column to plot";
    return kind_blocked_reason();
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
    if (more_files_ > 0)
        return selected_.size() >= 2 ? CsvPlotLayout::Subplots : CsvPlotLayout::SameAxes;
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
    r.data      = plot_data();
    r.x_col     = plot_x_col();
    r.y_cols    = selected_in_column_order();
    r.z_col     = z_col_;
    r.layout    = layout(figure_has_other_data);
    r.sort_by_x = sort_by_x_ && !x_in_order();
    r.kind      = z_col_ >= 0 ? PlotKind::Line : kind_;
    return r;
}

}   // namespace spectra
