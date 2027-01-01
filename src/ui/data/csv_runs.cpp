#include "ui/data/csv_runs.hpp"

#include <utility>

#include "ui/data/csv_x_formula.hpp"

namespace spectra
{

std::vector<std::string> csv_file_columns(const std::string& path, const CsvOptions& options)
{
    CsvData head = parse_csv_head(path, options);
    return head.error.empty() ? std::move(head.headers) : std::vector<std::string>{};
}

std::shared_ptr<const CsvData> csv_with_x_like(const CsvData&                 first,
                                               int                            x_col,
                                               std::shared_ptr<const CsvData> data,
                                               std::string*                   error)
{
    if (x_col < 0)
        return data;
    const size_t       x     = static_cast<size_t>(x_col);
    const CsvDateOrder order = first.date_order(x);
    if (first.is_computed(x))
    {
        std::string why;
        CsvData     with = csv_with_x_formula(csv_with_formula_dates(*data, first.x_formula, order),
                                          first.x_formula,
                                          first.headers[x],
                                          &why,
                                          CsvNewWord::MayCome);
        // Without any x: is that for a word that this file does not have?
        double lo = 0.0;
        double hi = 0.0;
        if (why.empty() && !csv_column_range(with, with.num_cols - 1, lo, hi))
            why = CsvFormula(*data, first.x_formula).error();
        if (why.empty())
            return std::make_shared<const CsvData>(std::move(with));
        if (error)
            *error = why;
        return nullptr;
    }
    if (!data->plottable(x))
    {
        if (error)
            *error = data->header(x) + " is a text column";
        return nullptr;
    }
    if (data->ambiguous_date(x) && order != CsvDateOrder::None && data->date_order(x) != order)
        return std::make_shared<const CsvData>(csv_with_date_order(*data, x, order));
    return data;
}

std::string csv_run_problems(const CsvPlotRequest& request, const CsvPlotRun& run)
{
    const CsvData& data = *run.data;
    if (data.num_rows == 0)
        return "it has no rows";
    std::string out;
    const auto  add = [&out](const std::string& text) { out += (out.empty() ? "" : "; ") + text; };
    for (const int c : request.y_cols)
    {
        const size_t y = static_cast<size_t>(c);
        if (!same_kind_of_column(*request.data, data, y))
            add(data.header(y)
                + (request.data->has_states(y) ? " is not a text column" : " is a text column"));
    }
    if (request.x_col >= 0 && !request.sort_by_x
        && !csv_column_increasing(data, static_cast<size_t>(request.x_col))
        && csv_column_increasing(*request.data, static_cast<size_t>(request.x_col)))
        add(data.header(static_cast<size_t>(request.x_col)) + " is not in increasing order");
    if (const std::string cells = csv_problems(data); !cells.empty())
        add(cells);
    return out;
}

}   // namespace spectra
