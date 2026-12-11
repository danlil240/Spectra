#pragma once

#include <spectra/fwd.hpp>
#include <string>
#include <string_view>

namespace spectra
{
class ExpressionEngine;
}

namespace spectra::ui
{

// Add a dashed horizontal reference line spanning the axes.
LineSeries& add_horizontal_reference_line(Axes& ax, double y, std::string_view label = {});

// Add a dashed vertical reference line spanning the axes.
LineSeries& add_vertical_reference_line(Axes& ax, double x, std::string_view label = {});

// Sample y = f(x) from a compiled expression over [xmin, xmax].  The expression reads x
// (or t), i and n (see math/expression_points.hpp); compile it with
// CompileOptions::plain_names.
LineSeries& add_function_plot(Axes&             ax,
                              ExpressionEngine& expr,
                              double            xmin,
                              double            xmax,
                              int               n     = 200,
                              std::string_view  label = {},
                              std::string_view  fmt   = "g-");

}   // namespace spectra::ui
