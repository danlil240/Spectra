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
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_plot_groups.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
class Series;
}   // namespace spectra

namespace spectra::px4
{

// ─── Timeline decorations ────────────────────────────────────────────────

inline constexpr float kModeBandOpacity  = 0.14f;
inline constexpr float kEventLineOpacity = 0.75f;

// Marks `s` as a decoration: theme colour slot, label, no autoscale, no legend.
void style_timeline_decor(Series& s, int color_slot, const std::string& label);

// A full-height band from t0 to t1 (seconds on the axes' X clock).
Series* add_mode_band(Axes&              ax,
                      double             t0,
                      double             t1,
                      int                color_slot,
                      const std::string& label,
                      float              opacity = kModeBandOpacity);

// A dashed vertical line at t.
Series* add_event_line(Axes& ax, double t, int color_slot, const std::string& label);

// Adds the bands (`modes`) and event lines (`events`) of `timeline` to `ax`,
// `offset` seconds earlier than logged (a time origin).  Returns the series added.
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
                           float               scale = 1.0f);

// Rows and columns for `n` subplots: one column up to three, then two up to six,
// then three.
std::pair<int, int> px4_auto_plot_grid(int n);

// ─── Presets ─────────────────────────────────────────────────────────────

struct Px4PresetPlot
{
    // One per field series drawn on a time axis (Time subplots), for the
    // decorations and for CSV export.
    struct Field
    {
        Series*     series{nullptr};
        std::string topic;
        std::string path;
        uint8_t     multi_id{0};
    };
    std::vector<Field>       fields;
    std::vector<Axes*>       time_axes;    // the subplots on the log's time axis
    size_t                   groups{0};    // subplots drawn
    size_t                   missing{0};   // preset fields this log does not hold
    std::vector<std::string> warnings;     // e.g. a field too short for a spectrum
};

// Draws `groups` (a preset, see px4_presets.hpp) into the empty `figure`: the
// fields are resolved against `log` (missing ones are dropped and counted, an
// unnamed instance reads the best one), then one subplot per group that kept a
// field.  Time subplots show the fields (right_axis ones on the twin axis);
// Spectrum, Spectrogram and Trajectory subplots show what is derived from them.
// The time subplots share their X axis.
Px4PresetPlot plot_px4_preset(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              const Px4LogFields&       log);

// ─── Navigation ──────────────────────────────────────────────────────────

// Moves each axes' X range so that `t` is in its middle, keeping its width.
void center_axes_on(std::span<Axes* const> axes, double t);

}   // namespace spectra::px4

namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
