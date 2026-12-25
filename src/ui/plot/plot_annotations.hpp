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

// True when `n` samples show the function as it is: all but a few of the points
// between them are within a hundredth of its height from the line.  Always true for
// a formula that reads i or n, whose values depend on the number of samples.
bool function_samples_suffice(ExpressionEngine& expr, double xmin, double xmax, int n);

// How many samples a line needs to show the function also when it is enlarged:
// 2000 or more, FUNCTION_SAMPLES_MAX at most.  200 for a formula that reads i or n.
inline constexpr int FUNCTION_SAMPLES_MAX = 100000;
int                  function_sample_count(ExpressionEngine& expr, double xmin, double xmax);

// The x range [lo, hi] of the visible line and scatter data of `ax` (x
// offsets included; reference lines and non-finite values skipped).  The
// default range of Plot > Plot Function (QA S2-41): the padded view range
// made the function run past the data and widened the axes.  False when
// there is no such data or it is a single x value.
bool data_x_range(const Axes& ax, double& lo, double& hi);

}   // namespace spectra::ui
