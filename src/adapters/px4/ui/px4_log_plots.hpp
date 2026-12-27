#pragma once

// Plots of PX4 logs, without ImGui: what spectra-px4 and the main app's log
// browser both draw.
//
//   * Timeline decorations: a translucent band per flight-mode span and a
//     dashed line per event (arming, failsafe, parameter change, warning), on
//     a time axes.  They take no part in autoscale or the legend, and the
//     bands are refitted to the axes' Y range when it changes.
//   * Fields: one log field (logged, derived or a formula) as a line series,
//     times in double precision.
//   * Presets: a figure with one subplot per preset group (time, spectrum,
//     spectrogram or trajectory), resolved against one log.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_plot_groups.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"
#include "math/spectrum_view.hpp"

#include <spectra/axes.hpp>

namespace spectra
{
class Figure;
class ImageSeries;
class LineSeries;
class Series;
}   // namespace spectra

namespace spectra::px4
{

// ─── Timeline decorations ────────────────────────────────────────────────

inline constexpr float kModeBandOpacity    = 0.14f;
inline constexpr float kDropoutOpacity     = 0.30f;
inline constexpr float kEventLineOpacity   = 0.75f;
inline constexpr float kWarningLineOpacity = 0.35f;

// Samples of `log` into `line`, broken where the log has a gap and, with `full_turn`
// (one turn in the unit of the values), where an angle wraps.
void set_field_samples(LineSeries&         line,
                       const Px4LogFields& log,
                       std::vector<double> times,
                       std::vector<double> values,
                       double              full_turn = 0.0);

// Marks `s` as a decoration: theme colour slot, label, no autoscale, no legend.
void style_timeline_decor(Series& s, int color_slot, const std::string& label);

// A full-height band from t0 to t1 (seconds on the axes' X clock).
Series* add_mode_band(Axes&              ax,
                      double             t0,
                      double             t1,
                      int                color_slot,
                      const std::string& label,
                      float              opacity = kModeBandOpacity);

// A vertical line at t.
Series* add_event_line(Axes&              ax,
                       double             t,
                       int                color_slot,
                       const std::string& label,
                       const char*        style = "--");

// Adds the bands (`modes`), then the dropout bands and event lines (`events`) of
// `timeline` to `ax`, `offset` seconds earlier than logged (a time origin).
// Returns the series added.
std::vector<Series*> add_timeline(Axes&              ax,
                                  const Px4Timeline& timeline,
                                  bool               modes,
                                  bool               events,
                                  double             offset = 0.0);

// Removes from `ax` those of `series` it still holds, and clears the list.
void remove_series_from(Axes& ax, std::vector<Series*>& series);

// Refits the mode bands among `series` (those `ax` still holds) to the Y range of
// `ax` when it changed; see px4_band_needs_update().
void refit_mode_bands(Axes& ax, std::span<Series* const> series);

// True when `ax` holds `s` (or its twin, the right Y axis, does).
bool axes_hold(const Axes& ax, const Series* s);

// ─── Fields ──────────────────────────────────────────────────────────────

// Reads one field of `log` (see Px4LogFields::read(); `path` may be "q[2]") and
// adds it to `ax` as a line series labelled `label` (default "topic.path" or
// "topic[N].path"), its values multiplied by `scale`.  Null with `error` set
// when the field cannot be read.
LineSeries* plot_px4_field(Axes&               ax,
                           const Px4LogFields& log,
                           const std::string&  topic,
                           const std::string&  path,
                           uint8_t             multi_id,
                           std::string&        error,
                           const std::string&  label = {},
                           double              scale = 1.0);

// Whether a view is the automatic one, `fit` (Axes::fitted_limits()).
bool same_limits(const AxisLimits& view, const AxisLimits& fit);

// The look of a line of the second log: dashed, in the colour of `pair`, the line of the
// first log that shows the same field (may be null).
void draw_as_second_log(LineSeries& line, const Series* pair);

// Rows and columns for `n` subplots: one column up to three, then two.
std::pair<int, int> px4_auto_plot_grid(int n);
// Below this width of the canvas (unscaled pixels) the legends beside two columns of plots
// take as much room as the lines.
constexpr float kPx4TwoColumnsMinWidth = 1100.0f;
// Puts the subplots of a preset one below the other when the figure is shown `width` wide and
// that is too narrow for two columns.  True when it did.
bool fit_px4_columns(Figure& figure, float width);

// ─── Presets ─────────────────────────────────────────────────────────────

struct Px4PresetPlot
{
    // One per field series drawn on a time axis (Time subplots), for the
    // decorations, for CSV export and for saving the layout.
    struct Field
    {
        Series*     series{nullptr};
        std::string topic;
        std::string path;
        uint8_t     multi_id{0};
        uint8_t     log_id{0};   // 1: read from the comparison log
        double      scale{1.0};
    };
    // A Spectrogram's image; its X extent is log time.
    struct Spectrogram
    {
        ImageSeries* image{nullptr};
        double       t0{0.0}, t1{0.0}, f0{0.0}, f1{0.0};
        uint8_t      log_id{0};
    };
    // A subplot that shows something else than its fields over time.
    struct Derived
    {
        Axes*        axes{nullptr};
        SubplotGroup group;   // keys only
    };
    std::vector<Field>       fields;
    std::vector<Spectrogram> spectrograms;
    std::vector<Derived>     derived;
    std::vector<Axes*>       time_axes;   // the subplots on the log's time axis
    size_t                   groups{0};   // subplots drawn
    std::vector<std::string> missing;     // preset fields this log does not hold
    std::vector<std::string> no_values;   // "subplot: label" of lines without a value
    std::vector<std::string> warnings;    // e.g. a field too short for a spectrum
};

// Where the fields of a layout come from.  Any may be missing.
struct Px4PlotSources
{
    const Px4LogFields* log{nullptr};
    // A second log drawn against the first: fields with log_id 1 read it, and a
    // layout that names none gets each of its time fields once more from it.
    const Px4LogFields* comparison{nullptr};
    // Takes the live fields, each with the axes it goes on; without it they are
    // left out.
    std::function<void(Axes&, const AutoPlotField&)> live;
};

// Legend prefix of the fields of the comparison log.
inline constexpr const char* kComparisonPrefix = "B: ";

// Draws `groups` (a preset, see px4_presets.hpp) into the empty `figure`: the
// fields are resolved against `log` (missing ones are dropped and named, an
// unnamed instance reads the best one), then one subplot per group that kept a
// field.  Time subplots show the fields (right_axis ones on the twin axis);
// Spectrum, Spectrogram and Trajectory subplots show what is derived from them.
// The time subplots share their X axis.
Px4PresetPlot plot_px4_preset(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              const Px4LogFields&       log);
Px4PresetPlot plot_px4_layout(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              const Px4PlotSources&     sources);

// The steps of plot_px4_layout(), for a caller that reads the samples on another thread
// (see Px4LayoutLoader).

// The groups to draw: their fields settled to what the sources hold, those of the comparison
// log added.  `missing` gets the names of the others, `notes` what else there is to say.
std::vector<SubplotGroup> px4_plan_layout(std::vector<SubplotGroup> groups,
                                          const Px4PlotSources&     sources,
                                          std::vector<std::string>& missing,
                                          std::vector<std::string>* notes = nullptr);
// The subplots of `groups` with their titles and axis labels, without samples.  Those over time
// share their X axis.  One per group, in the same order.
std::vector<Axes*> make_px4_subplots(Figure& figure, const std::vector<SubplotGroup>& groups);

// What a group shows, read and computed.
struct Px4GroupData
{
    struct Line
    {
        size_t              field{0};   // index into the group's fields
        std::vector<double> x, y;
    };
    std::vector<Line>        lines;
    SpectrogramImage         image;
    size_t                   image_field{0};
    bool                     any{false};   // some field has samples
    std::vector<std::string> missing;      // fields that could not be read
    std::vector<std::string> no_values;    // "subplot: label" of lines without a value
    std::vector<std::string> warnings;
};
// Touches nothing but the logs: may run on any thread.  `stop` (optional) is asked before each
// field; true ends the reading.
Px4GroupData read_px4_group(const SubplotGroup&          group,
                            const Px4PlotSources&        sources,
                            const std::function<bool()>& stop = {});
// Adds the samples to the group's subplot `ax`, and to `out` what was drawn.
void draw_px4_group(Axes& ax, const SubplotGroup& group, Px4GroupData&& data, Px4PresetPlot& out);

// One group into `ax`, an empty subplot.  `out.groups` is 0 when it has no data.
Px4PresetPlot plot_px4_group(Axes& ax, SubplotGroup group, const Px4PlotSources& sources);

// The keys and the look of a field or a group, without samples.
AutoPlotField px4_field_key(const AutoPlotField& f);
SubplotGroup  px4_group_keys(const SubplotGroup& g);

// North over East of the local position, with its setpoint when it is logged.
SubplotGroup px4_trajectory_group(const Px4LogFields& log);

// A subplot of `figure` without data: one that is there, or a new one below the others.  Null
// when the figure takes no more.
Axes* empty_subplot(Figure& figure);
// Scrolls a page of plots so that the subplot with this Axes::instance_id() is in `area`, where the
// window shows `figure`.  False as long as it has no place yet.
bool scroll_to_subplot(Figure& figure, std::uint64_t axes_id, const Rect& area);

// Where a strip of height `strip_h` with the names of the flight modes goes on `figure`, which
// the window shows in `area`: above the title of the first of `axes` that has room for it in
// view, else along the top edge of the first one in view, over the data.
struct StripPlace
{
    const Axes* axes{nullptr};   // null: none is in view
    float       y{0.0f};
};
StripPlace place_mode_strip(const Figure&                figure,
                            std::span<const Axes* const> axes,
                            const Rect&                  area,
                            float                        strip_h);

// ─── Navigation ──────────────────────────────────────────────────────────

// The X range of the same width that shows `t`: around it, but not past the ends of the
// data.  Nothing when `view` shows it already.
std::optional<AxisLimits> view_showing(AxisLimits view, AxisLimits data, double t);
// Moves each axes to that range.
void show_time_on(std::span<Axes* const> axes, AxisLimits data, double t);

}   // namespace spectra::px4
