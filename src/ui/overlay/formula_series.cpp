#include "ui/overlay/formula_series.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include "core/stored_samples.hpp"
#include "math/expression_engine.hpp"

namespace spectra::ui
{

std::vector<FormulaCurve> formula_curves(const Figure& figure)
{
    std::vector<FormulaCurve> out;
    for (const auto& host : figure.axes())
    {
        if (!host)
            continue;
        for (const Axes* axes :
             {static_cast<const Axes*>(host.get()), static_cast<const Axes*>(host->twin())})
        {
            if (!axes)
                continue;
            for (const auto& series : axes->series())
                if (series)
                    out.push_back({axes, series.get()});
        }
    }
    return out;
}

ExpressionSeriesData formula_data(const Series& series)
{
    if (const auto* states = dynamic_cast<const StateSeries*>(&series))
        return {states->columns().x(),
                states->columns().y(),
                series.x_offset(),
                series.label(),
                states->state_names()};
    return {detail::stored_x(series), detail::stored_y(series), series.x_offset(), series.label()};
}

std::string formula_name(const std::vector<ExpressionSeriesData>& series, std::size_t k)
{
    std::string      by_number = "s" + std::to_string(k) + "_y";
    std::string      name      = series_formula_name(series[k].label);
    ExpressionEngine engine;
    if (name.empty() || !engine.compile(name, {.plain_names = true}).ok)
        return by_number;
    const ExpressionPoints points(engine, series);
    return points.series_read() == std::vector<std::size_t>{k} ? name : by_number;
}

}   // namespace spectra::ui
