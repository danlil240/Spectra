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

// The x range [lo, hi] of the visible line and scatter data of `ax` (x
// offsets included; reference lines and non-finite values skipped).  The
// default range of Plot > Plot Function (QA S2-41): the padded view range
// made the function run past the data and widened the axes.  False when
// there is no such data or it is a single x value.
bool data_x_range(const Axes& ax, double& lo, double& hi);

}   // namespace spectra::ui
