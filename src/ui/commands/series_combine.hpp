#pragma once

// series_combine.hpp — transforms that make one series from several
// (Transforms > Combine): their sum, difference, mean, ...
//
// Series are matched by time, as in a formula (math/expression_points.hpp):
// the result has a sample at every time any of them has one, and the others are
// interpolated there.  Where one has no value (before its first sample, after
// its last, in a long hole) the result has a gap.

#include <cstdint>
#include <string>
#include <vector>

#include "ui/commands/series_transform.hpp"

namespace spectra
{

// computed_series.cpp names them in this order.
enum class SeriesCombineOp : uint8_t
{
    Difference,          // first - second; exactly two series
    ReverseDifference,   // second - first; exactly two series
    Ratio,               // first / second; exactly two series
    Sum,
    Mean,
    Min,
    Max,
    Product,
    Magnitude,   // square root of the sum of squares
};

struct CombineMenuEntry
{
    SeriesCombineOp op;
    std::string     label;     // "speed - target", "Sum"
    std::string     tooltip;   // what it does, or why it is not enabled
    bool            enabled = false;
};

// The Combine group for the selected series (`targets` in selection order):
// every operation, in menu order.  Nothing is enabled with fewer than two.
std::vector<CombineMenuEntry> combine_menu_entries(
    const std::vector<SeriesTransformTarget>& targets);

// The transform that makes the result, for apply_series_transform() with the
// same targets.  It reads their data when it is applied: apply it before they
// change.  False when `op` does not take that many series.
bool make_combine_spec(const std::vector<SeriesTransformTarget>& targets,
                       SeriesCombineOp                           op,
                       SeriesTransformSpec&                      out);

}   // namespace spectra
