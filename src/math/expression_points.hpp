#pragma once

// ExpressionPoints — the point-wise names of a plot formula, for ExpressionEngine.
//
// The main app's formulas (custom transforms, function overlays) are evaluated
// once per data point and read these names (compile them with
// CompileOptions::plain_names):
//   x, t    the point's x value (t is a synonym; it is also the time that
//           deriv / integ / lowpass use)
//   y       the point's y value
//   i, n    the point's index and the number of points
//   s<k>_x, s<k>_y   x and y of series k of `series` at index i (NaN past its end)
//   s<k>_n  the length of series k
// Any other name is NaN; unknown_names() lists them.
//
//   ExpressionEngine eng;
//   if (eng.compile("y * 2 + s0_y", {.plain_names = true}).ok)
//   {
//       ExpressionPoints points(eng, {{other_x, other_y}});
//       for (size_t i = 0; i < n; ++i)
//           out[i] = points.evaluate(x[i], y[i], i, n);
//   }
//
// The binding keeps a pointer to the engine and spans of the series: both must
// outlive it.  Call reset() (or make a new binding) before the next run of
// points, so deriv / integ / lowpass start over.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace spectra
{

class ExpressionEngine;

struct ExpressionSeriesData
{
    std::span<const float> x;
    std::span<const float> y;
};

class ExpressionPoints
{
   public:
    explicit ExpressionPoints(ExpressionEngine&                 engine,
                              std::vector<ExpressionSeriesData> series = {});

    // Names of the formula this binding cannot supply (each evaluates to NaN).
    const std::vector<std::string>& unknown_names() const { return unknown_; }

    // "Unknown name 'yy'. Use x, t, y, i, n, s0_y ... s2_y" or "" when every
    // name is known.
    std::string unknown_names_error() const;

    // The formula at one point.  NaN when the engine has no compiled formula.
    double evaluate(double x, double y, size_t i, size_t n);

    // Forget what deriv / integ / lowpass remember.
    void reset();

   private:
    enum class Source : uint8_t
    {
        X,
        Y,
        Index,
        Count,
        SeriesX,
        SeriesY,
        SeriesCount,
        Unknown,
    };
    struct Slot
    {
        Source source{Source::Unknown};
        size_t series{0};
    };

    ExpressionEngine*                 engine_;
    std::vector<ExpressionSeriesData> series_;
    std::vector<Slot>                 slots_;
    std::vector<double>               values_;
    std::vector<std::string>          unknown_;
};

}   // namespace spectra
