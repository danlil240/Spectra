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
//   s<k>_x, s<k>_y   x and y of series k of `series` at the point's time
//   s<k>_n  the length of series k
//   <name>  y of the series whose label is <name> after series_formula_name()
//           ("Temp [degC]" -> Temp_degC, "temp_c" -> temp_c), the same as its
//           s<k>_y; also $<label> when the label is a valid $variable
//           ("$vehicle/xyz[0]").  The first series wins when two labels give
//           the same name; the built-in names above always win.
// Any other name is NaN; unknown_names() lists them.
//
// Series are combined by time, not by index: s<k>_y is series k linearly
// interpolated at the point's x (NaN outside series k's x range), and s<k>_x
// is that time.  The time of point i is set_target()'s x[i] (plus its offset)
// when a target is set, else the x passed to evaluate().  A series whose x is
// the target's x (same values and offset) is read at index i directly, and so
// is one whose x does not increase (an x-y curve has no time to match).
//
//   ExpressionEngine eng;
//   if (eng.compile("y * 2 + s0_y", {.plain_names = true}).ok)
//   {
//       ExpressionPoints points(eng, {{other_x, other_y}});
//       points.set_target(x);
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
#include <string_view>
#include <vector>

namespace spectra
{

class ExpressionEngine;

struct ExpressionSeriesData
{
    std::span<const float> x;
    std::span<const float> y;
    double                 x_offset = 0.0;   // time of sample k = x_offset + x[k]
    std::string            label{};          // the series' name (may be empty)
};

// The name a formula uses for a series labelled `label`: every run of
// characters other than letters, digits and '_' becomes one '_', with none at
// either end, and a leading digit gets a '_' in front.  "" for an empty label.
std::string series_formula_name(std::string_view label);

// `series`' y at the times x_offset + x[i], matched as a formula's s<k>_y is:
// interpolated, NaN outside the series' range.
std::vector<double> values_at_times(const ExpressionSeriesData& series,
                                    std::span<const float>      x,
                                    double                      x_offset);

class ExpressionPoints
{
   public:
    explicit ExpressionPoints(ExpressionEngine&                 engine,
                              std::vector<ExpressionSeriesData> series = {});

    // Names of the formula this binding cannot supply (each evaluates to NaN).
    const std::vector<std::string>& unknown_names() const { return unknown_; }

    // True when the formula reads the point's own y.
    bool reads_target_y() const;

    // The series the formula reads (s<k>_x / _y / _n or a name), each once, in
    // the order the formula names them.
    std::vector<size_t> series_read() const;

    // "Unknown name 'yy'. Use x, t, y, i, n, s0_y ... s2_y" or "" when every
    // name is known.
    std::string unknown_names_error() const;

    // The points evaluate() will be called with: point i is at time
    // x_offset + x[i].  The spans must outlive the binding.
    void set_target(std::span<const float> x, double x_offset = 0.0);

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
    // How series k is matched to the target's points, worked out on first use.
    enum class Match : uint8_t
    {
        Unknown,
        ByIndex,   // same x as the target, or an x that does not increase
        ByTime,
    };

    Match match(size_t k);
    // Series k's sample at `time` (interpolated), or NaN outside its range.
    double at_time(size_t k, std::span<const float> values, double time);

    ExpressionEngine*                 engine_;
    std::vector<ExpressionSeriesData> series_;
    std::vector<Match>                match_;
    std::vector<size_t>               cursor_;   // last interval found, per series
    std::span<const float>            target_x_;
    double                            target_offset_ = 0.0;
    bool                              has_target_    = false;
    std::vector<Slot>                 slots_;
    std::vector<double>               values_;
    std::vector<std::string>          unknown_;
};

}   // namespace spectra
