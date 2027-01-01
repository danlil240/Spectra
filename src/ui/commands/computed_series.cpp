#include "ui/commands/computed_series.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string_view>
#include <utility>

#include "core/data_origin.hpp"
#include "core/figure_layout.hpp"
#include "ui/commands/series_combine.hpp"
#include "ui/data/time_align.hpp"
#include "ui/data/time_axis.hpp"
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

detail::SampleCopy result_samples(std::vector<double> y, bool exact, double& origin)
{
    origin               = detail::choose_data_origin(y);
    const auto too_large = [&origin](double v)
    {
        return std::isfinite(v)
               && std::abs(v - origin) > static_cast<double>(std::numeric_limits<float>::max());
    };
    if (!exact && std::ranges::none_of(y, too_large))
        return detail::SampleCopy(detail::to_float_offsets(y, origin));
    for (double& v : y)
        v -= origin;
    return detail::SampleCopy(std::move(y));
}

// ─── Computed again ─────────────────────────────────────────────────────────

namespace
{

// In the order of SeriesCombineOp.
constexpr std::array<std::string_view, 9> COMBINE_NAMES{"difference",
                                                        "reverse-difference",
                                                        "ratio",
                                                        "sum",
                                                        "mean",
                                                        "min",
                                                        "max",
                                                        "product",
                                                        "magnitude"};

std::optional<SeriesCombineOp> combine_op(std::string_view name)
{
    const auto at = std::ranges::find(COMBINE_NAMES, name);
    if (at == COMBINE_NAMES.end())
        return std::nullopt;
    return static_cast<SeriesCombineOp>(at - COMBINE_NAMES.begin());
}

// A formula reads the samples of these.
bool has_samples(const Series& series)
{
    return dynamic_cast<const LineSeries*>(&series) || dynamic_cast<const ScatterSeries*>(&series)
           || dynamic_cast<const StateSeries*>(&series);
}

ui::FormulaCurve curve_of_node(const Figure& figure, std::uint64_t node)
{
    for (const ui::FormulaCurve& curve : ui::formula_curves(figure))
        if (curve.series->node_id() == node && has_samples(*curve.series))
            return curve;
    return {};
}

double time_origin(const Axes& axes)
{
    return (axes.is_twin() ? *axes.twin_host() : axes).xaxis_time_origin();
}

// Whether one of the curves is on a date axis, which has Unix times in seconds, and the other
// one on a plot that has them in milliseconds.
bool in_other_units(const Series& a, const Axes& on_a, const Series& b, const Axes& on_b)
{
    const auto dates = [](const Axes& axes)
    { return (axes.is_twin() ? *axes.twin_host() : axes).xaxis_datetime(); };
    const auto unit = [](const Series& s) { return epoch_unit(align::first_x(s).value_or(0.0)); };
    return dates(on_a) != dates(on_b) && (unit(a) != 1.0 || unit(b) != 1.0);
}

// The curves of a formula at their places, called as they were when it was written.
std::vector<ExpressionSeriesData> at_places(const std::vector<ComputedFrom::Input>&  inputs,
                                            const std::vector<ExpressionSeriesData>& data)
{
    std::vector<ExpressionSeriesData> out;
    for (size_t i = 0; i < inputs.size(); ++i)
    {
        if (inputs[i].place >= out.size())
            out.resize(inputs[i].place + 1);
        out[inputs[i].place]       = data[i];
        out[inputs[i].place].label = inputs[i].name;
    }
    return out;
}

// @p series of @p axes with the curves it is computed from; nothing when it is no such curve
// or one of them is gone.
std::optional<ComputedCurve> computed_curve(std::span<Figure* const> figures,
                                            Figure&                  figure,
                                            Axes&                    axes,
                                            Series&                  series)
{
    auto from = parse_computed_from(series.computed_from());
    if (!from || (!dynamic_cast<LineSeries*>(&series) && !dynamic_cast<ScatterSeries*>(&series)))
        return std::nullopt;
    const Figure* in = &figure;
    if (from->figure != 0)
    {
        const auto at = std::ranges::find(figures,
                                          from->figure,
                                          [](const Figure* f) { return f ? f->instance_id() : 0; });
        if (from->process != ComputedFrom::session() || at == figures.end())
            return std::nullopt;
        in = *at;
    }
    ComputedCurve out{.figure = &figure, .axes = &axes, .series = &series};
    const auto    target = curve_of_node(*in, from->target);
    out.target_axes      = target.axes;
    out.target           = target.series;
    for (const ComputedFrom::Input& input : from->inputs)
        out.inputs.push_back(curve_of_node(*in, input.node).series);
    if (!out.target || std::ranges::find(out.inputs, nullptr) != out.inputs.end()
        || (!from->to_x && in_other_units(*out.target, *out.target_axes, series, axes)))
        return std::nullopt;
    out.from = std::move(*from);
    return out;
}

ComputedInputs::Curve copy_of(const Series& series)
{
    ComputedInputs::Curve          out;
    detail::StoredSamples::Columns samples;
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
        samples = detail::StoredSamples::columns(*line);
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
        samples = detail::StoredSamples::columns(*scatter);
    else if (const auto* states = dynamic_cast<const StateSeries*>(&series))
    {
        samples    = detail::StoredSamples::columns(*states);
        out.states = states->state_names();
    }
    out.x        = std::move(samples.first);
    out.y        = std::move(samples.second);
    out.x_offset = series.x_offset();
    out.y_offset = series.y_offset();
    return out;
}

}   // namespace

std::string computed_from_curves(ComputedFrom                   from,
                                 std::span<const Series* const> curves,
                                 std::span<const size_t>        inputs,
                                 const Series&                  target,
                                 double                         seconds_per_x)
{
    from.target        = target.node_id();
    from.seconds_per_x = seconds_per_x;
    from.inputs.clear();
    for (const size_t k : inputs)
        from.inputs.push_back({k, curves[k]->node_id(), curves[k]->label()});
    const bool known =
        from.target != 0
        && std::ranges::none_of(from.inputs,
                                [](const ComputedFrom::Input& input) { return input.node == 0; });
    return known ? computed_from_text(from) : std::string();
}

std::string computed_from_combine(SeriesCombineOp                op,
                                  std::span<const Series* const> curves,
                                  double                         seconds_per_x)
{
    std::vector<size_t> all(curves.size());
    for (size_t k = 0; k < all.size(); ++k)
        all[k] = k;
    ComputedFrom from;
    from.combine = COMBINE_NAMES[static_cast<size_t>(op)];
    return computed_from_curves(std::move(from), curves, all, *curves.front(), seconds_per_x);
}

std::string computed_from_in(const std::string& text, const Figure& from, const Figure& to)
{
    auto how = parse_computed_from(text);
    if (!how)
        return {};
    if (how->figure == 0)
    {
        how->process = ComputedFrom::session();
        how->figure  = from.instance_id();
    }
    if (how->process == ComputedFrom::session() && how->figure == to.instance_id())
        how->process = how->figure = 0;
    return computed_from_text(*how);
}

void forget_lost_inputs(Figure& figure)
{
    const auto there = [&](std::uint64_t node)
    { return curve_of_node(figure, node).series != nullptr; };
    for (Axes* axes : axes_with_twins(figure))
        for (const auto& series : axes->series_mut())
        {
            if (!series || series->computed_from().empty())
                continue;
            const auto from = parse_computed_from(series->computed_from());
            if (!from
                || (from->figure == 0
                    && (!there(from->target)
                        || !std::ranges::all_of(from->inputs, there, &ComputedFrom::Input::node))))
                series->set_computed_from({});
        }
}

bool ComputedCurve::reads(const std::set<const Series*>& curves) const
{
    return curves.contains(target)
           || std::ranges::any_of(inputs, [&](const Series* s) { return curves.contains(s); });
}

std::vector<ComputedCurve> computed_curves(std::span<Figure* const> figures)
{
    std::vector<ComputedCurve> found;
    for (Figure* figure : figures)
        for (Axes* axes : figure ? axes_with_twins(*figure) : std::vector<Axes*>{})
            for (const auto& series : axes->series_mut())
                if (series && !series->computed_from().empty())
                    if (auto curve = computed_curve(figures, *figure, *axes, *series))
                        found.push_back(std::move(*curve));

    // Those that read none of the others first.  A circle never gets its turn.
    std::set<const Series*> waiting;
    for (const ComputedCurve& curve : found)
        waiting.insert(curve.series);
    std::vector<ComputedCurve> out;
    for (bool more = true; more;)
    {
        more = false;
        for (ComputedCurve& curve : found)
        {
            if (!curve.series || curve.reads(waiting))
                continue;
            waiting.erase(curve.series);
            out.push_back(std::move(curve));
            curve.series = nullptr;
            more         = true;
        }
    }
    return out;
}

bool can_compute(const ComputedCurve& curve)
{
    if (!curve.from.combine.empty())
        return combine_op(curve.from.combine).has_value() && !curve.inputs.empty();
    ExpressionEngine engine;
    if (!compile_formula(engine, curve.from.formula).ok)
        return false;
    std::vector<ExpressionSeriesData> data;
    for (const Series* input : curve.inputs)
        data.push_back(ui::formula_data(*input));
    return ExpressionPoints(engine, at_places(curve.from.inputs, data)).errors().empty();
}

std::vector<ComputedCurve> curves_to_compute(const std::vector<ComputedCurve>& curves,
                                             std::set<const Series*>           changed)
{
    std::vector<ComputedCurve> out;
    for (const ComputedCurve& curve : curves)
        if (curve.reads(changed) && can_compute(curve))
        {
            changed.insert(curve.series);
            out.push_back(curve);
        }
    return out;
}

size_t ComputedInputs::most_samples() const
{
    size_t most = target.x.size();
    for (const Curve& curve : curves)
        most = std::max(most, curve.x.size());
    return most;
}

ComputedInputs computed_inputs(const ComputedCurve& curve)
{
    ComputedInputs out{.from = curve.from, .target = copy_of(*curve.target)};
    for (const Series* input : curve.inputs)
        out.curves.push_back(copy_of(*input));
    out.x_offset   = curve.target->x_offset();
    out.time_shift = curve.target->time_shift();
    // Plots that count the time from another moment.
    if (!curve.from.to_x)
        out.x_offset += time_origin(*curve.target_axes) - time_origin(*curve.axes);
    return out;
}

ComputedSamples compute_samples(const ComputedInputs& inputs)
{
    std::deque<data::Column> shifted;
    bool                     exact   = false;
    const auto               data_of = [&](const ComputedInputs::Curve& curve)
    {
        exact = exact || curve.x.has_doubles() || curve.y.has_doubles();
        ExpressionSeriesData out{curve.x, curve.y, curve.x_offset, {}, curve.states};
        if (curve.y_offset != 0.0)
            out.y = shifted.emplace_back(detail::column_of(curve.y, curve.y_offset));
        return out;
    };
    const ExpressionSeriesData        target = data_of(inputs.target);
    std::vector<ExpressionSeriesData> curves;
    for (const ComputedInputs::Curve& curve : inputs.curves)
        curves.push_back(data_of(curve));

    std::vector<double> x;
    std::vector<double> y;
    if (const auto op = combine_op(inputs.from.combine))
        run_combine(*op, curves, target.x_offset, target.x, x, y);
    else
    {
        ExpressionEngine engine;
        compile_formula(engine, inputs.from.formula);
        run_formula(engine,
                    at_places(inputs.from.inputs, curves),
                    inputs.from.to_x,
                    target.x_offset,
                    inputs.from.seconds_per_x,
                    target.x,
                    target.y,
                    x,
                    y);
    }
    ComputedSamples out;
    out.y = result_samples(std::move(y), exact, out.y_offset);
    out.x = detail::SampleCopy(std::move(x));
    return out;
}

void set_computed(Series& series, const ComputedInputs& inputs, const ComputedSamples& samples)
{
    if (auto* line = dynamic_cast<LineSeries*>(&series))
        detail::StoredSamples::set(*line, samples.x.values(), samples.y.values());
    else if (auto* scatter = dynamic_cast<ScatterSeries*>(&series))
        detail::StoredSamples::set(*scatter, samples.x.values(), samples.y.values());
    series.time_shift(inputs.time_shift).x_offset(inputs.x_offset);
    series.y_offset(samples.y_offset);
}

}   // namespace spectra
