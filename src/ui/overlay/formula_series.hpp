#pragma once

// formula_series.hpp — the curves of a figure by the names that formulas and conditions
// use for them: s0_y, s1_y, ... and "current_a".

#include <cstddef>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "math/expression_points.hpp"

namespace spectra::ui
{

struct FormulaCurve
{
    const Axes*   axes   = nullptr;   // the plot, or its right Y axis
    const Series* series = nullptr;
};

/// Every series of the 2D plots of @p figure in the order s0, s1, ...: those on the
/// right Y axis of a plot come after its others.
std::vector<FormulaCurve> formula_curves(const Figure& figure);

/// The samples and the name of @p series, and the names of its states.  The samples are
/// borrowed; Series::y_offset() is not in y.
ExpressionSeriesData formula_data(const Series& series);

/// What to write for series @p k: its name when a formula reads it by that (not "x",
/// "pi" or a name that an earlier series has too), else "s<k>_y".
std::string formula_name(const std::vector<ExpressionSeriesData>& series, std::size_t k);

}   // namespace spectra::ui
