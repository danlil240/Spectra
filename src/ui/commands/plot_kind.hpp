#pragma once

// plot_kind.hpp — draw a series as a line, scatter, bar chart, histogram or states
// (S2-38): the model behind Plot > Scatter / Bar / Histogram, the series and
// Data-panel "Plot as" menus, the Inspector's type switch and the CSV
// picker's "Plot as" choice.  No drawing here, so it can be unit tested.
//
// Conventions (MATLAB / Excel / matplotlib):
//  - Line <-> Scatter <-> Bar keep the samples, label, colour, visibility,
//    opacity and axes.  A bar is one bar per sample, BAR_FILL_FRACTION of the
//    smallest gap between samples wide, growing from 0.
//  - A histogram bins the series' finite y values (NaN / inf skipped): values
//    on x, counts on y.  The bin count is Freedman-Diaconis, sqrt(n) when the
//    interquartile range is 0.
//  - States: every different value is a state, called as the number is written
//    (StateSeries).  Back to a line only when all the names are numbers.

#include <spectra/fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "data/sample_view.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/series_ops.hpp"

namespace spectra
{

namespace ui
{
struct SelectionContext;
}

enum class PlotKind : uint8_t
{
    Line,
    Scatter,
    Bar,
    Histogram,
    States,
};

inline constexpr PlotKind ALL_PLOT_KINDS[] = {PlotKind::Line,
                                              PlotKind::Scatter,
                                              PlotKind::Bar,
                                              PlotKind::Histogram,
                                              PlotKind::States};

// A bar per sample is unreadable (and slow) past this many samples.
inline constexpr size_t BAR_MAX_POINTS = 5000;
// Upper bound of the automatic and the typed bin count.
inline constexpr int HISTOGRAM_MAX_BINS = 1000;
// Bar width as a fraction of the smallest gap between samples.
inline constexpr float BAR_FILL_FRACTION = 0.8f;

// "Line", "Scatter", "Bar", "Histogram", "States".
const char* plot_kind_name(PlotKind kind);

// Command palette / Plot menu: "plot.as_scatter", "Plot as Scatter".
const char* plot_as_command_id(PlotKind kind);
const char* plot_as_command_label(PlotKind kind);

// The kind `s` is drawn as; nullopt for other series types and for
// reference lines (Y = 0 line, PX4 markers).
std::optional<PlotKind> plot_kind_of(const Series& s);

// Automatic bin count for the finite `values`: Freedman-Diaconis (bin width
// 2 * IQR * n^(-1/3)), sqrt(n) when the IQR is 0, and never fewer than
// Sturges' log2(n) + 1.  Clamped to [1, HISTOGRAM_MAX_BINS]; 1 for fewer than
// two values or a single distinct value.
int histogram_auto_bins(std::span<const float> values);

// The bins of all histograms on `ax` with the same edges: the automatic count
// for their values taken together, from the smallest to the largest.
struct HistogramBins
{
    int    count = 1;
    double lo    = 0.0;   // on the x axis
    double hi    = 0.0;
};
std::optional<HistogramBins> common_histogram_bins(const Axes& ax);   // nullopt: no values

// Gives several histograms on `ax` these bins, so that their bars can be
// compared, and drops an x label that names only one of them.
void align_histograms(Axes& ax);

// Finite y values of a line, scatter or bar series with its y offset applied,
// in sample order; a histogram's values.  Empty for other types.
std::vector<double> finite_values(const Series& s);
// !finite_values(s).empty(), without copying: stops at the first one.
bool has_finite_value(const Series& s);

// BAR_FILL_FRACTION of the smallest gap between distinct positions, 1 when
// there is none (one sample, or all at one x).
float bar_width_for(std::span<const float> positions);

// Why values cannot be drawn as states, "" when they can.
std::string states_blocked_reason(const data::SampleView& values);

// Why `s` cannot be drawn as `kind` ("A histogram has no x values"), "" when
// it can.  Drawing a series as the kind it already is counts as blocked.
std::string plot_as_blocked_reason(const Series& s, PlotKind kind);

// `s` drawn as `kind`: a snapshot to paste (SeriesClipboard::paste_to) with
// the same samples, label, colour, visibility, opacity and offsets.  nullopt
// when plot_as_blocked_reason() is not empty.
std::optional<SeriesSnapshot> snapshot_as(const Series& s, PlotKind kind);

// Where a histogram of a series on `near` goes: `near` itself when it shows
// nothing but histograms (and `ignore`, the series being replaced), else a
// new subplot below it when the figure has room for an unrelated one.  Null
// when it has none (3D axes, subplots sharing one x axis, or already
// HISTOGRAM_MAX_ROWS rows): the caller opens a new figure.
inline constexpr int HISTOGRAM_MAX_ROWS = 4;
bool                 histogram_fits_on(const Axes& ax, const Series* ignore = nullptr);
bool                 figure_has_room_for_subplot(const Figure& fig);
Axes*                histogram_axes(Figure& fig, Axes* near, const Series* ignore = nullptr);

// Make `ax` read as a histogram of `values_label`: plain (not date/time) x
// axis labelled with it, y labelled "Count", its histograms aligned.
void prepare_histogram_axes(Axes& ax, const std::string& values_label);

// Replace `s` (on `ax`) by itself drawn as `kind`, at once and without undo:
// for plotting paths that record the whole plot as one undo step (CSV
// picker, Data panel).  The data binding stays on a line, scatter or states.
// `change` sees the new series before it is made (may be empty).  Returns
// the new series; null (and `s` untouched) when blocked.
Series* convert_series_now(Axes&                                       ax,
                           Series&                                     s,
                           PlotKind                                    kind,
                           const std::function<void(SeriesSnapshot&)>& change = {});

// Replace the freshly plotted `s` on `ax` (of `fig`) by a histogram of its
// values, at once and without undo (CSV picker, Data panel).  It goes where
// histogram_axes() says, else on the axes `open_figure` returns (may be
// empty).  Returns the histogram; null (and `s` untouched) when blocked or
// when there is nowhere to put it.
Series* histogram_now(Figure&                       fig,
                      Axes&                         ax,
                      Series&                       s,
                      const std::function<Axes*()>& open_figure = {});

// Plot histograms (`snaps`) of series on `near` (an axes of figure `figure`)
// as one undo step named `description`: on `near` when it shows nothing but
// histograms, else in a new subplot below it (series_ops::fill_new_subplot),
// else, when the figure has no room, in a figure of its own that `open`
// opens.  Undo takes the subplot or figure away again, so Ctrl+Z puts the
// layout back; a figure is closed (`close`) only when nothing else was put
// in it.  Redo puts them back (a closed figure opens again as it was, with its
// FigureId, so the steps made on it later still find it).  Several
// histograms on one axes are drawn half transparent.  Returns the series
// made now; empty when blocked or when the figure is still being opened
// (`open` may call back later, as FigureManager::queue_create does).
using OpenFigureFn = std::function<void(std::function<void(FigureId)> on_created)>;
// Closes a figure and returns what opens it again (FigureManager::
// queue_close_for_undo).
using CloseFigureFn = std::function<std::function<void()>(FigureId)>;
enum class HistogramPlace : uint8_t
{
    None,
    SameAxes,
    NewSubplot,
    NewFigure,
};
struct HistogramPlotResult
{
    HistogramPlace       place = HistogramPlace::None;
    std::vector<Series*> made;
};
HistogramPlotResult plot_histograms(const series_ops::Host&     host,
                                    FigureId                    figure,
                                    Axes*                       near,
                                    std::vector<SeriesSnapshot> snaps,
                                    const std::string&          values_label,
                                    const OpenFigureFn&         open,
                                    const CloseFigureFn&        close,
                                    const std::string&          description);

// Run `plot`, which may add series, subplots and figures (the CSV picker's
// "Plot as Histogram"), as one undo step named `description`: undo removes
// the series and also takes away the subplots it added to figures that were
// open before and closes the figures it opened (`close`); redo puts the
// subplots back with their series and opens such a figure again as it was.
void plot_as_one_step(const series_ops::Host&      host,
                      const CloseFigureFn&         close,
                      const std::string&           description,
                      const std::function<void()>& plot);

// The series Plot > Scatter / Bar / Histogram acts on: the selected line,
// scatter and bar series of `figure`, else the visible ones of the current
// plot (selected axes, else `active`, else the first).  Reference lines and
// empty series are never targets.
struct PlotAsTarget
{
    Axes*   axes   = nullptr;
    Series* series = nullptr;
};
struct PlotAsTargets
{
    std::vector<PlotAsTarget> targets;
    bool                      from_selection = false;
    Axes*                     plot           = nullptr;
    // Nothing selected and several series in the plot: ask, do not guess.
    bool needs_selection() const { return !from_selection && targets.size() > 1; }
};
PlotAsTargets resolve_plot_as_targets(const ui::SelectionContext& sel,
                                      Figure*                     figure,
                                      Axes*                       active);
// "Applies to: ..." line at the top of the Plot menu's section.
std::string describe_plot_as_targets(const PlotAsTargets& t);

}   // namespace spectra
