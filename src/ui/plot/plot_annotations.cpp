#include "plot_annotations.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "math/expression_engine.hpp"
#include "math/expression_points.hpp"

namespace spectra::ui
{

LineSeries& add_horizontal_reference_line(Axes& ax, double y, std::string_view label)
{
    auto& line = ax.hline(y, "c--");
    line.color(Color(0.75f, 1.0f, 1.0f, 0.85f));
    line.width(0.7f);
    if (label.empty())
        line.label(std::format("y = {:.6g}", y));
    else
        line.label(std::string(label));
    return line;
}

LineSeries& add_vertical_reference_line(Axes& ax, double x, std::string_view label)
{
    auto& line = ax.vline(x, "c--");
    line.color(Color(0.75f, 1.0f, 1.0f, 0.85f));
    line.width(0.7f);
    if (label.empty())
        line.label(std::format("x = {:.6g}", x));
    else
        line.label(std::string(label));
    return line;
}

LineSeries& add_function_plot(Axes&             ax,
                              ExpressionEngine& expr,
                              double            xmin,
                              double            xmax,
                              int               n,
                              std::string_view  label,
                              std::string_view  fmt)
{
    n = std::clamp(n, 2, 100000);
    std::vector<double> xs(static_cast<size_t>(n));
    std::vector<double> ys(static_cast<size_t>(n));

    const double     dx = (xmax - xmin) / static_cast<double>(n - 1);
    ExpressionPoints points(expr);
    for (int i = 0; i < n; ++i)
    {
        const size_t k = static_cast<size_t>(i);
        const double x = xmin + dx * static_cast<double>(i);
        xs[k]          = x;
        ys[k]          = points.evaluate(x, 0.0, k, static_cast<size_t>(n));
    }

    auto& line = ax.plot(std::span<const double>(xs), std::span<const double>(ys), fmt);
    if (label.empty())
        line.label("f(x)");
    else
        line.label(std::string(label));
    return line;
}

}   // namespace spectra::ui
