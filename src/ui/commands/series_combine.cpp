#include "series_combine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <utility>

#include "core/stored_samples.hpp"
#include "math/expression_points.hpp"

namespace spectra
{

namespace
{

bool takes_two(SeriesCombineOp op)
{
    return op == SeriesCombineOp::Difference || op == SeriesCombineOp::ReverseDifference
           || op == SeriesCombineOp::Ratio;
}

bool takes(SeriesCombineOp op, size_t count)
{
    return takes_two(op) ? count == 2 : count >= 2;
}

std::string series_name(const SeriesTransformTarget& t)
{
    if (!t.series->label().empty())
        return t.series->label();
    const auto& all = t.axes->series();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].get() == t.series)
            return "series " + std::to_string(i + 1);
    return "series";
}

// A name inside an expression: "(a + b) - c", not "a + b - c".
std::string operand(const std::string& name)
{
    for (const char* op : {" + ", " - ", " * ", " / "})
        if (name.find(op) != std::string::npos)
            return "(" + name + ")";
    return name;
}

std::string joined(const std::vector<std::string>& names, const char* separator, bool as_operands)
{
    std::string out;
    for (const auto& n : names)
        out += (out.empty() ? "" : separator) + (as_operands ? operand(n) : n);
    return out;
}

std::string result_name(const std::vector<std::string>& names, SeriesCombineOp op)
{
    // Three names still fit in a legend; more are counted.
    const auto call = [&](const char* fn)
    {
        return names.size() <= 3
                   ? std::string(fn) + "(" + joined(names, ", ", false) + ")"
                   : std::string(fn) + " of " + std::to_string(names.size()) + " series";
    };
    switch (op)
    {
        case SeriesCombineOp::Difference:
            return operand(names[0]) + " - " + operand(names[1]);
        case SeriesCombineOp::ReverseDifference:
            return operand(names[1]) + " - " + operand(names[0]);
        case SeriesCombineOp::Ratio:
            return operand(names[0]) + " / " + operand(names[1]);
        case SeriesCombineOp::Sum:
            return names.size() <= 3 ? joined(names, " + ", true) : call("sum");
        case SeriesCombineOp::Product:
            return names.size() <= 3 ? joined(names, " * ", true) : call("product");
        case SeriesCombineOp::Mean:
            return call("mean");
        case SeriesCombineOp::Min:
            return call("min");
        case SeriesCombineOp::Max:
            return call("max");
        case SeriesCombineOp::Magnitude:
            return call("magnitude");
    }
    return {};
}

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

ExpressionSeriesData data_of(const Series& s)
{
    return {detail::stored_x(s), detail::stored_y(s), s.x_offset()};
}

}   // namespace

std::vector<CombineMenuEntry> combine_menu_entries(
    const std::vector<SeriesTransformTarget>& targets)
{
    struct Known
    {
        SeriesCombineOp op;
        const char*     label;
        const char*     tooltip;
    };
    static constexpr Known KNOWN[] = {
        {SeriesCombineOp::Difference, "Difference A - B", "First selected minus second"},
        {SeriesCombineOp::ReverseDifference, "Difference B - A", "Second selected minus first"},
        {SeriesCombineOp::Ratio,
         "Ratio A / B",
         "First selected divided by second; gaps where the second is 0"},
        {SeriesCombineOp::Sum, "Sum", "Adds the selected series"},
        {SeriesCombineOp::Mean, "Mean", "Average of the selected series"},
        {SeriesCombineOp::Min, "Minimum", "Lowest of the selected series at each time"},
        {SeriesCombineOp::Max, "Maximum", "Highest of the selected series at each time"},
        {SeriesCombineOp::Product, "Product", "Multiplies the selected series"},
        {SeriesCombineOp::Magnitude,
         "Magnitude",
         "Square root of the sum of squares, such as the length of an x, y, z vector"},
    };

    std::vector<std::string> names;
    for (const auto& t : targets)
    {
        // Whole names would make the menu as wide as the longest one.
        std::string n = series_name(t);
        if (n.size() > 24)
        {
            size_t cut = 22;
            while (cut > 0 && (static_cast<unsigned char>(n[cut]) & 0xC0) == 0x80)
                --cut;   // not inside a UTF-8 character
            n = n.substr(0, cut) + "...";
        }
        names.push_back(std::move(n));
    }

    std::vector<CombineMenuEntry> out;
    for (const auto& k : KNOWN)
    {
        CombineMenuEntry e{k.op, k.label, k.tooltip, takes(k.op, targets.size())};
        if (!e.enabled)
            e.tooltip = takes_two(k.op) ? "Select exactly two series first"
                                        : "Select two or more series first";
        else if (takes_two(k.op))
            e.label = result_name(names, k.op);
        out.push_back(std::move(e));
    }
    return out;
}

bool make_combine_spec(const std::vector<SeriesTransformTarget>& targets,
                       SeriesCombineOp                           op,
                       SeriesTransformSpec&                      out)
{
    if (!takes(op, targets.size()))
        return false;
    std::vector<std::string>   names;
    std::vector<const Series*> sources;
    for (const auto& t : targets)
    {
        if (!t.axes || !t.series)
            return false;
        names.push_back(series_name(t));
        sources.push_back(t.series);
    }

    out               = {};
    out.series_name   = result_name(names, op);
    out.description   = "Combine: " + out.series_name;
    out.changes_units = op == SeriesCombineOp::Ratio || op == SeriesCombineOp::Product;
    out.fn_at         = [sources, op](double x_origin,
                              double,
                              const data::SampleView& x_in,
                              const data::SampleView&,
                              std::vector<double>& x_out,
                              std::vector<double>& y_out)
    {
        std::vector<ExpressionSeriesData> sampled;
        sampled.reserve(sources.size());
        for (const Series* s : sources)
            sampled.push_back(data_of(*s));
        // Curves with no time to merge: on the first one's samples.
        const auto   merged = merged_times(sampled, x_origin);
        data::Column column;
        if (merged)
            column.append(std::span<const double>(*merged));
        const data::SampleView times = merged ? data::SampleView(column) : x_in;
        x_out.resize(times.size());
        for (size_t i = 0; i < x_out.size(); ++i)
            x_out[i] = times[i];

        std::vector<std::vector<double>> columns;
        columns.reserve(sources.size());
        for (size_t k = 0; k < sources.size(); ++k)
        {
            columns.push_back(values_at_times(sampled[k], times, x_origin));
            for (double& v : columns.back())
                v += sources[k]->y_offset();
        }
        y_out.resize(x_out.size());
        std::vector<double> row(columns.size());
        for (size_t i = 0; i < x_out.size(); ++i)
        {
            for (size_t k = 0; k < columns.size(); ++k)
                row[k] = columns[k][i];
            y_out[i] = combine(row, op);
        }
    };
    return true;
}

}   // namespace spectra
