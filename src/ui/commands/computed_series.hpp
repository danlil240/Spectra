#pragma once

// computed_series.hpp — curves that are computed from other curves: the formula of
// Transforms > Custom Formula and the operations of Transforms > Combine.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "data/column.hpp"
#include "data/sample_view.hpp"
#include "math/expression_engine.hpp"
#include "math/expression_points.hpp"

namespace spectra
{

enum class SeriesCombineOp : uint8_t;

// The curves a formula can read: its s0, s1, ...  x is as stored (with its offset), y is
// logical (Series::y_offset() added).
struct FormulaSeries
{
    std::vector<ExpressionSeriesData> refs;
    std::deque<data::Column>          storage;   // shifted or copied samples; refs point into it
};

// `copy`: with samples of its own, which outlive the series.
std::shared_ptr<const FormulaSeries> formula_series(std::span<const Series* const> series,
                                                    bool                           copy = false);
// Every series of the figure, in the order of ui::formula_curves(); none without one.
std::shared_ptr<const FormulaSeries> formula_series(const Figure* figure, bool copy = false);

CompileResult compile_formula(ExpressionEngine& engine, const std::string& formula);

// The compiled formula on the samples (x_in, y_in) of a series whose x offset
// is `x_origin` (none: x is taken as the time).  One unit of x is `seconds_per_x`
// seconds.  A formula of named series
// that does not read y gets the times of all of them instead.  Computes the
// first `limit` samples; returns how many there are.
size_t run_formula(ExpressionEngine&                 engine,
                   std::vector<ExpressionSeriesData> series,
                   bool                              to_x,
                   std::optional<double>             x_origin,
                   double                            seconds_per_x,
                   data::SampleView                  x_in,
                   data::SampleView                  y_in,
                   std::vector<double>&              x_out,
                   std::vector<double>&              y_out,
                   size_t                            limit = std::numeric_limits<size_t>::max());

// `op` on the values of `series` (y is logical) at the times of all of them, relative to
// `x_origin`; at those of `x_in` when they have no times to merge.
void run_combine(SeriesCombineOp                       op,
                 std::span<const ExpressionSeriesData> series,
                 double                                x_origin,
                 const data::SampleView&               x_in,
                 std::vector<double>&                  x_out,
                 std::vector<double>&                  y_out);

}   // namespace spectra
