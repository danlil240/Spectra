#pragma once

// computed_series.hpp — curves that are computed from other curves: the formula of
// Transforms > Custom Formula and the operations of Transforms > Combine, and how such a
// curve is computed again when those curves get other data (Series::computed_from()).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "core/computed_from.hpp"
#include "core/stored_samples.hpp"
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

// How a result keeps its y: relative to `origin`, which it picks near them.  As floats
// unless `exact` or a value is too large for one.
detail::SampleCopy result_samples(std::vector<double> y, bool exact, double& origin);

// ─── Computed again ─────────────────────────────────────────────────────────

// Series::computed_from() of a result with the x of `target`: `from` says what it is,
// `inputs` which of `curves` the formula names.  "" when a curve has no node ID.
std::string computed_from_curves(ComputedFrom                   from,
                                 std::span<const Series* const> curves,
                                 std::span<const size_t>        inputs,
                                 const Series&                  target,
                                 double                         seconds_per_x);
// Of Combine: of all `curves`, the first one is the target.
std::string computed_from_combine(SeriesCombineOp                op,
                                  std::span<const Series* const> curves,
                                  double                         seconds_per_x);

// Series::computed_from() of a curve of figure `from` for its copy in figure `to`.
std::string computed_from_in(const std::string& text, const Figure& from, const Figure& to);

// Forgets how a curve was computed when one that it was computed from is not in @p figure.
void forget_lost_inputs(Figure& figure);

// A curve that can be computed from others: they are all there.
struct ComputedCurve
{
    Figure*                    figure = nullptr;
    Axes*                      axes   = nullptr;
    Series*                    series = nullptr;
    ComputedFrom               from{};
    const Axes*                target_axes = nullptr;
    const Series*              target      = nullptr;
    std::vector<const Series*> inputs{};   // as from.inputs

    bool reads(const std::set<const Series*>& curves) const;
};

// Those in `figures`, each after the ones it is computed from.
std::vector<ComputedCurve> computed_curves(std::span<Figure* const> figures);
// False when the formula does not fit the curves: a state that none of them has.
bool can_compute(const ComputedCurve& curve);
// Those of `curves` to compute again after a change of `changed`: they read one of them,
// or one that is computed again itself.
std::vector<ComputedCurve> curves_to_compute(const std::vector<ComputedCurve>& curves,
                                             std::set<const Series*>           changed);

// Copies of the samples a curve is computed from, which another thread may read.  They go
// where the series are, once that thread is done: see data::Column.
struct ComputedInputs
{
    struct Curve
    {
        data::Column             x{};
        data::Column             y{};
        double                   x_offset = 0.0;
        double                   y_offset = 0.0;
        std::vector<std::string> states{};
    };
    ComputedFrom       from{};
    Curve              target{};
    std::vector<Curve> curves{};           // as from.inputs
    double             x_offset   = 0.0;   // of the result
    double             time_shift = 0.0;   // part of it

    size_t most_samples() const;
};
ComputedInputs computed_inputs(const ComputedCurve& curve);

struct ComputedSamples
{
    detail::SampleCopy x{};
    detail::SampleCopy y{};
    double             y_offset = 0.0;
};
// On any thread.
ComputedSamples compute_samples(const ComputedInputs& inputs);
void set_computed(Series& series, const ComputedInputs& inputs, const ComputedSamples& samples);

}   // namespace spectra
