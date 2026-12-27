#pragma once

// ExpressionPoints — the point-wise names of a plot formula, for ExpressionEngine.
//
// The main app's formulas (custom transforms, function overlays) are evaluated
// once per data point and read these names (compile them with
// CompileOptions::plain_names):
//   x, t    the point's x value (t is a synonym).  deriv, mean and the others
//           that look back take it as their time, in seconds after set_seconds_per_x().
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
// A series of states (ExpressionSeriesData::states) is only compared with the names
// it has: state == "FAULT" (compile with CompileOptions::state_names).  Between two
// samples it holds the state of the first one.  errors() says what does not fit.
//
// Series are combined by time, not by index: s<k>_y is series k linearly
// interpolated at the point's x (NaN outside series k's x range, and in a hole
// more than 10 times as wide as the usual (median) spacing of series k: it has
// no data there), and s<k>_x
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
// outlive it.  Make a new binding before the next run of points, so that functions
// that look back (deriv, mean ...) start over.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "data/sample_view.hpp"

namespace spectra
{

class ExpressionEngine;

struct ExpressionSeriesData
{
    data::SampleView x;
    data::SampleView y;
    double           x_offset = 0.0;   // time of sample k = x_offset + x[k]
    std::string      label{};          // the series' name (may be empty)
    // A series of states: their names.  y is an index into them, NaN for none.
    std::vector<std::string> states{};
};

// The name a formula uses for a series labelled `label`: every run of
// characters other than letters, digits and '_' becomes one '_', with none at
// either end, and a leading digit gets a '_' in front.  "" for an empty label.
std::string series_formula_name(std::string_view label);

// `series`' y at the times x_offset + x[i], matched as a formula's s<k>_y is:
// interpolated, NaN outside the series' range and in its holes.
std::vector<double> values_at_times(const ExpressionSeriesData& series,
                                    const data::SampleView&     x,
                                    double                      x_offset);

// The median distance between the samples of a time axis; repeated times do not
// count.  0 when there is none.
double usual_spacing(const data::SampleView& x);

// The times of every series in one list, each once: where a result made from
// all of them has its samples.  Relative to `x_offset`; increasing.  Times of
// two series that are closer than their samples are exact (a float's steps, for
// a series of floats) are one.  A shared x is returned as it
// is.  Nothing when there are no samples, or a series' x is not a time (it
// decreases, or holds NaN) and differs from the others'.
std::optional<std::vector<double>> merged_times(std::span<const ExpressionSeriesData> series,
                                                double                                x_offset);

// Tells `engine` which numbers the names in quotes of its formula are: their places
// among the states that `states_of(v)` gives for variables()[v], null for a variable
// with numbers.  Returns what does not fit, "" when all does.
std::string bind_states(ExpressionEngine&                                               engine,
                        const std::function<const std::vector<std::string>*(size_t v)>& states_of);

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
    // unknown_names_error(), or what is wrong with a comparison with a state:
    // "state is never FAULTY. It has OK, WARN, FAULT".
    std::string errors() const;

    // The points evaluate() will be called with: point i is at time
    // x_offset + x[i].  The samples must outlive the binding.
    void set_target(const data::SampleView& x, double x_offset = 0.0);

    // How many seconds one unit of x is (1e-3 for milliseconds).  Default 1.
    void set_seconds_per_x(double seconds) { seconds_per_x_ = seconds; }

    // The formula at one point.  NaN when the engine has no compiled formula.
    // With a target, `x` is relative to its x offset, as x[i] is; the formula
    // reads the whole value.
    double evaluate(double x, double y, size_t i, size_t n);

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
    // Series k's sample at `rel`, a time relative to its x offset
    // (interpolated), or NaN outside its range and in a hole.  `rel` is known
    // to within `resolution`.
    double at_time(size_t k, const data::SampleView& values, double rel, double resolution);

    ExpressionEngine*                 engine_;
    std::vector<ExpressionSeriesData> series_;
    std::vector<Match>                match_;
    std::vector<size_t>               cursor_;   // last interval found, per series
    std::vector<double>               hole_;     // a wider interval is a hole, per series (0: none)
    data::SampleView                  target_x_;
    double                            target_offset_ = 0.0;
    bool                              has_target_    = false;
    double                            seconds_per_x_ = 1.0;
    std::vector<Slot>                 slots_;
    std::vector<double>               values_;
    std::vector<std::string>          unknown_;
    std::string                       state_error_;
};

}   // namespace spectra
