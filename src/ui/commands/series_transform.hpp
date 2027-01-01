#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "data/sample_view.hpp"
#include "ui/figures/spectrum_figure.hpp"

namespace spectra
{

class UndoManager;

namespace ui
{
struct SelectionContext;
}

// ─── Series transform application ───────────────────────────────────────────
//
// Shared by the Transforms menu and the Custom Formula dialog: decides which
// series a transform applies to, applies it in place (overwrite), as a new
// series next to the source (copy) or in a new subplot below the source's
// plot, and records one undoable action.

enum class SeriesTransformMode : uint8_t
{
    Copy,         // add "<name> · <suffix>" next to the source, source untouched
    Overwrite,    // replace the source data and append the suffix to its name
    NewSubplot,   // the copies go in one new subplot below the first source's plot
};

struct SeriesTransformTarget
{
    Axes*   axes   = nullptr;
    Series* series = nullptr;   // a LineSeries or ScatterSeries owned by `axes`
};

struct SeriesTransformTargets
{
    std::vector<SeriesTransformTarget> targets;
    bool                               from_selection = false;
    Axes*                              plot           = nullptr;   // current plot (no selection)

    // Nothing is selected and the current plot has several series: the
    // Transforms menu does not guess which (S2-08) and asks for a selection.
    bool needs_selection() const;
};

// Target rule: the selected line/scatter series of `figure` (inspector or
// legend selection, hidden ones included) when the selection holds any;
// otherwise every visible line/scatter series of the current plot.  The
// current plot is the selected axes, else `active` when it belongs to
// `figure`, else the figure's first 2D axes.  Reference lines (hline /
// vline, PX4 flight-mode and event markers) and empty series are never
// targets.
SeriesTransformTargets resolve_transform_targets(const ui::SelectionContext& sel,
                                                 Figure*                     figure,
                                                 Axes*                       active);

// Menu caption, e.g. "Applies to: 2 selected series",
// "Applies to: the only series in current plot (Pressure)" (plot title when
// set) or "Applies to: nothing selected - click a series first".
std::string describe_transform_targets(const SeriesTransformTargets& targets);

struct SeriesTransformSpec
{
    // Computes the output from x (as stored, relative to Series::x_offset())
    // and logical y (Series::y_offset() added).  Output y is logical; output x
    // is relative to the source's x offset unless `x_absolute` is set.  x_in is
    // in seconds when `x_in_seconds` is set.
    using Fn = std::function<void(std::span<const double> x_in,
                                  std::span<const double> y_in,
                                  std::vector<double>&    x_out,
                                  std::vector<double>&    y_out)>;
    Fn fn;
    // When set, called instead of `fn` with the source's x offset as
    // `x_origin`: the absolute time of stored x == 0, and how many seconds one
    // unit of x is (1e-3 for milliseconds).  For transforms that
    // match other series by time (formula presets reading s<k>_y).  Gets the
    // samples as they are stored, not rounded to float.
    using FnAt = std::function<void(double                  x_origin,
                                    double                  seconds_per_x,
                                    const data::SampleView& x_in,
                                    const data::SampleView& y_in,
                                    std::vector<double>&    x_out,
                                    std::vector<double>&    y_out)>;
    FnAt fn_at;
    // Empty, or false once the function has failed (a plugin's that threw):
    // nothing is applied then.
    std::function<bool()> available{};

    std::string suffix;        // appended to series names: "<name> · <suffix>"
    std::string formula;       // of y, such as "y * -3": see transformed_series_name()
    std::string description;   // undo/redo menu text
    // The transform as text (transform_steps.hpp), added to the data binding of
    // the result, so that a layout applies it again.  Empty: it cannot be, and
    // the result has no binding.
    std::string step;
    // When set, called instead with the seconds one unit of the source's x is.
    std::function<std::string(double seconds_per_x)> step_at{};
    // Series::computed_from() of the result for `source`, which has its node ID by then.
    std::function<std::string(const Series& source, double seconds_per_x)> computed_from{};
    // Output is in different units (derivative, FFT, log): in overwrite mode,
    // when every series of an axes was transformed, the axes' y label gets the
    // suffix too.  Copy mode never touches labels (the source keeps its units).
    bool changes_units = false;
    // Output x is a new absolute domain (FFT frequencies): x offset is cleared.
    bool x_absolute = false;
    // Output x is computed (x * 1000), so a new subplot is not linked in x with the source,
    // unless it came out the same.
    bool changes_x = false;
    // `fn` works with time (the FFT): its x_in is the stored x in seconds.
    bool x_in_seconds = false;
    // The unit of x, see x_time_unit(); Auto: what each source's x axis tells.
    SpectrumTimeUnit x_unit = SpectrumTimeUnit::Auto;
    // Not empty: the transform makes one series of its own from several (A - B),
    // with this whole name.  The function is called once, for the first target
    // (whose x offset the result has), and may return any number of samples;
    // the other targets are not transformed.  It is added after the plot's series, and
    // never replaces one (Overwrite acts as Copy).
    std::string series_name;
    // Axis labels of a new subplot; empty: taken from the source's plot (the
    // y label gets the suffix, or is left out for a named result, when
    // `changes_units` is set).
    std::string x_label;
    std::string y_label;
    // SeriesTransformMode::Copy: another plot of the sources' figure for the
    // results, on its left Y axis.  Null: each goes beside its source, as do those
    // of the sources that are in this plot.  Its x must count the time as theirs do.
    Axes* put_in = nullptr;
};

// Spec for a TransformRegistry entry (built-in or registered by name).
// Returns false when `name` is not available.
bool make_registry_transform_spec(const std::string& name, SeriesTransformSpec& out);

// A TransformRegistry entry registered by the host that also has an
// origin-aware form (SeriesTransformSpec::fn_at): make_registry_transform_spec()
// uses it for `name`.  The registry's own callback has no x offset to give.
// `one_result`: it makes one series called `name` (SeriesTransformSpec::
// series_name) however many series it is applied to.  `changes_x`: see the spec.
void set_origin_transform(const std::string&        name,
                          SeriesTransformSpec::FnAt fn,
                          bool                      one_result = false,
                          bool                      changes_x  = false);
void clear_origin_transform(const std::string& name);

// Short suffix for a registry transform name ("Derivative" -> "d/dt").
std::string transform_suffix(const std::string& registry_name);

// The Transforms menu: registry transforms in groups (Math, Scale, Calculus,
// Signal, then Plugins for names it does not know), each with the label the
// menu shows ("Cumulative sum", "Scale..." for one that asks for a parameter)
// and a hover text saying what it does.  Identity is left out.
struct TransformMenuEntry
{
    std::string name;   // registry name, for make_registry_transform_spec()
    std::string label;
    std::string tooltip;
    bool        asks_parameters = false;
};
struct TransformMenuGroup
{
    std::string                     heading;
    std::vector<TransformMenuEntry> entries;
};
std::vector<TransformMenuGroup> transform_menu_groups(const std::vector<std::string>& names);

// Registry transforms that open a parameter dialog before they apply.
bool transform_asks_parameters(const std::string& registry_name);

// "<name> · <suffix>"; an unnamed series is called "series <index + 1>".  With
// a `formula` that has y once, the name takes its place: "a" and "y * -3" give
// "a * -3".  A name that several transforms have made too long for a legend
// keeps its source and the last one: "a · … · d/dt".
std::string transformed_series_name(const std::string& name,
                                    const std::string& suffix,
                                    size_t             series_index,
                                    const std::string& formula = {});

// A formula as a name: of more characters than `most` it ends in an ellipsis.
std::string short_formula_name(const std::string& formula, size_t most = 32);

struct SeriesTransformHooks
{
    // Removes a series created by a copy-mode transform (undo).  The app
    // defers this to a safe point in the frame; null removes it immediately.
    std::function<void(AxesBase*, Series*)> remove_series;
    // The open figure that owns @p axes, or null.  When it names the figure
    // of every target, the undo step is one edit_structure() step by node ID
    // (no pointers; undo of a copy removes it through the undo manager's
    // hook, which the app defers to the frame end).  Without it the step
    // holds the axes and series (and remove_series is used).
    // SeriesTransformMode::NewSubplot needs it.
    std::function<Figure*(Axes*)> figure_of;
};

struct SeriesTransformResult
{
    size_t               applied = 0;         // targets transformed
    std::vector<Series*> created;             // copies added (copy mode)
    std::vector<Axes*>   rescaled;            // axes whose view was changed
    std::vector<Axes*>   outside_view;        // axes whose view cuts off a part of the result
    std::vector<Axes*>   relabeled;           // axes whose y label got the suffix
    Axes*                subplot = nullptr;   // the new subplot (NewSubplot)
    // Samples that had a value and have none after the transform (Log10 of a
    // value <= 0, sqrt of a negative): left as gaps in the line.  `samples`
    // counts the samples of the series that kept their length.  For one named
    // result: all its samples, and those without a value.
    size_t gaps    = 0;
    size_t samples = 0;
};

// "1866 of 3999 samples (values <= 0) have no value and are left as gaps", or
// empty when the result has no new gaps.  `name` is the transform's registry
// name (it picks the reason in brackets) or a formula.
std::string transform_gaps_message(const SeriesTransformResult& result, const std::string& name);

// Applies `spec` to `targets` and pushes one action to `undo` (when non-null
// and something changed).  Undo restores data, offsets, names, bindings, labels
// and the previous view, or removes the created copies; redo re-applies.
//
// With SeriesTransformMode::NewSubplot nothing is applied when the figure is
// not known (SeriesTransformHooks::figure_of) or has 3D axes, whose layout
// takes no subplot; the source plots keep their view.
//
// Autoscale rule, for the plots that get results: a view that showed all data shows all data again.
// A view the user chose keeps its x range, and its y range too unless the result is above or below
// it, or fills less than a quarter of its height and less than the source did.  Then y is fitted to
// what the x range shows.
SeriesTransformResult apply_series_transform(const std::vector<SeriesTransformTarget>& targets,
                                             const SeriesTransformSpec&                spec,
                                             SeriesTransformMode                       mode,
                                             UndoManager*                              undo,
                                             const SeriesTransformHooks&               hooks = {});

}   // namespace spectra
