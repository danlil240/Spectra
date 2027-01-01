#include "ui/commands/computed_series.hpp"

#include <algorithm>
#include <cmath>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <utility>

#include "core/stored_samples.hpp"
#include "ui/commands/series_combine.hpp"
#include "ui/overlay/formula_series.hpp"

namespace spectra
{

namespace
{

double combine(std::span<const double> v, SeriesCombineOp op)
{
    // Not std::min / max / fmin over NaN: a missing value makes a gap.
    if (std::any_of(v.begin(), v.end(), [](double x) { return std::isnan(x); }))
        return std::numeric_limits<double>::quiet_NaN();
    double sum     = 0.0;
    double product = 1.0;
    double squares = 0.0;
    for (double x : v)
    {
        sum += x;
        product *= x;
        squares += x * x;
    }
    switch (op)
    {
        case SeriesCombineOp::Difference:
            return v[0] - v[1];
        case SeriesCombineOp::ReverseDifference:
            return v[1] - v[0];
        case SeriesCombineOp::Ratio:
            return v[1] == 0.0 ? std::numeric_limits<double>::quiet_NaN() : v[0] / v[1];
        case SeriesCombineOp::Sum:
            return sum;
        case SeriesCombineOp::Mean:
            return sum / static_cast<double>(v.size());
        case SeriesCombineOp::Min:
            return *std::min_element(v.begin(), v.end());
        case SeriesCombineOp::Max:
            return *std::max_element(v.begin(), v.end());
        case SeriesCombineOp::Product:
            return product;
        case SeriesCombineOp::Magnitude:
            return std::sqrt(squares);
    }
    return std::numeric_limits<double>::quiet_NaN();
}

}   // namespace

std::shared_ptr<const FormulaSeries> formula_series(std::span<const Series* const> series,
                                                    bool                           copy)
{
    auto out = std::make_shared<FormulaSeries>();
    for (const Series* s : series)
    {
        ExpressionSeriesData ref = ui::formula_data(*s);
        if (copy)
            ref.x = out->storage.emplace_back(detail::column_of(ref.x));
        if (copy || s->y_offset() != 0.0)
            ref.y = out->storage.emplace_back(detail::column_of(ref.y, s->y_offset()));
        out->refs.push_back(std::move(ref));
    }
    return out;
}

std::shared_ptr<const FormulaSeries> formula_series(const Figure* figure, bool copy)
{
    std::vector<const Series*> series;
    if (figure)
        for (const ui::FormulaCurve& curve : ui::formula_curves(*figure))
            series.push_back(curve.series);
    return formula_series(series, copy);
}

CompileResult compile_formula(ExpressionEngine& engine, const std::string& formula)
{
    CompileOptions options;
    options.plain_names = true;
    options.state_names = true;
    return engine.compile(formula, options);
}

size_t run_formula(ExpressionEngine&                 engine,
                   std::vector<ExpressionSeriesData> series,
                   bool                              to_x,
                   std::optional<double>             x_origin,
                   double                            seconds_per_x,
                   data::SampleView                  x_in,
                   data::SampleView                  y_in,
                   std::vector<double>&              x_out,
                   std::vector<double>&              y_out,
                   size_t                            limit)
{
    // A new binding per series: deriv / integ / lowpass start over.
    ExpressionPoints   points(engine, series);
    data::Column       times;
    std::vector<float> no_y;
    if (x_origin && !to_x && !points.reads_target_y())
    {
        std::vector<ExpressionSeriesData> read;
        for (const size_t k : points.series_read())
            read.push_back(series[k]);
        if (const auto merged = merged_times(read, *x_origin))
        {
            times.append(std::span<const double>(*merged));
            no_y.assign(merged->size(), std::numeric_limits<float>::quiet_NaN());
            x_in = times;
            y_in = no_y;
        }
    }
    const size_t n    = std::min(x_in.size(), y_in.size());
    const size_t used = std::min(n, limit);
    x_out.resize(used);
    y_out.resize(used);
    if (x_origin)
        points.set_target(x_in, *x_origin);
    points.set_seconds_per_x(seconds_per_x);
    for (size_t i = 0; i < used; ++i)
    {
        const double result = points.evaluate(x_in[i], y_in[i], i, n);
        x_out[i]            = to_x ? result - x_origin.value_or(0.0) : x_in[i];
        y_out[i]            = to_x ? y_in[i] : result;
    }
    return n;
}

void run_combine(SeriesCombineOp                       op,
                 std::span<const ExpressionSeriesData> series,
                 double                                x_origin,
                 const data::SampleView&               x_in,
                 std::vector<double>&                  x_out,
                 std::vector<double>&                  y_out)
{
    // Curves with no time to merge: on the first one's samples.
    const auto   merged = merged_times(series, x_origin);
    data::Column column;
    if (merged)
        column.append(std::span<const double>(*merged));
    const data::SampleView times = merged ? data::SampleView(column) : x_in;
    x_out.resize(times.size());
    for (size_t i = 0; i < x_out.size(); ++i)
        x_out[i] = times[i];

    std::vector<std::vector<double>> columns;
    columns.reserve(series.size());
    for (const ExpressionSeriesData& s : series)
        columns.push_back(values_at_times(s, times, x_origin));
    y_out.resize(x_out.size());
    std::vector<double> row(columns.size());
    for (size_t i = 0; i < x_out.size(); ++i)
    {
        for (size_t k = 0; k < columns.size(); ++k)
            row[k] = columns[k][i];
        y_out[i] = combine(row, op);
    }
}

}   // namespace spectra
