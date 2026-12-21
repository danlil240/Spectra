#pragma once

// Px4LogView — what the main app's log browser adds for an open PX4 ULog, so
// that it shows what spectra-px4 shows for a log file:
//
//   * the ULog panel (topics with rates and a filter, metadata, info,
//     parameters, logged messages);
//   * fields plotted with their derived signals (see Px4LogFields);
//   * flight-mode bands and event lines on every axes that holds a field of
//     this log, kept fitted to the Y range and switched on and off together;
//   * presets (built-in and saved) drawn into a new figure;
//   * the plotted fields of a figure written to a CSV file;
//   * centring the plots on the time of a logged message.
//
// Axes and series are recognised by their instance IDs, never reused, and
// only compared with what a live figure holds, so a figure closed or a series
// removed by the user leaves no entry another axes or series can take for its
// own.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_plot_groups.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
class Series;
}   // namespace spectra

namespace spectra::logs
{
class ULogLogReader;
}

namespace spectra::px4
{

class ULogFilePanel;

class Px4LogView
{
   public:
    // `index` must outlive the view.
    explicit Px4LogView(const logs::ULogLogReader& index);
    ~Px4LogView();
    Px4LogView(const Px4LogView&)            = delete;
    Px4LogView& operator=(const Px4LogView&) = delete;

    const Px4LogFields& fields() const { return fields_; }
    const Px4Timeline&  timeline() const { return timeline_; }

    // ─── Plotting ─────────────────────────────────────────────────────────

    // Adds one field (or derived signal) to `ax`, decorates `ax`, and fits it.
    // Null with `error` set when the field cannot be read.
    LineSeries* plot_field(Axes&              ax,
                           const std::string& topic,
                           const std::string& path,
                           uint8_t            multi_id,
                           std::string&       error);

    // Draws a preset into the empty `figure` (see plot_px4_preset()) and
    // decorates its time subplots.
    Px4PresetPlot plot_preset(Figure& figure, std::vector<SubplotGroup> groups);

    // A series of this log plotted elsewhere (the data sidebar reads fields
    // through the generic reader): decorates `ax` and counts `s` as a field.
    void adopt(Axes& ax, const Series& s, std::string topic, std::string path, uint8_t multi_id);

    // The field a series of this log shows, when `s` is one this view plotted.
    struct PlottedField
    {
        std::string topic;
        std::string path;
        uint8_t     multi_id{0};
    };
    const PlottedField* plotted_field(const Series* s) const;

    // ─── Flight modes and events ─────────────────────────────────────────

    bool show_modes() const { return show_modes_; }
    bool show_events() const { return show_events_; }
    // Applied to each figure by update().
    void set_show_modes(bool on) { show_modes_ = on; }
    void set_show_events(bool on) { show_events_ = on; }

    // Puts this log's bands and event lines on `ax` (as the toggles say) and
    // keeps them there: update() refits and re-toggles them.
    void decorate(Axes& ax);
    // True when `ax` carries this log's decorations.
    bool decorates(const Axes& ax) const;

    // Once per frame for the figure on screen: applies the toggles to its
    // decorated axes and fits the bands to their Y ranges.  Forgets axes whose
    // decorations are all gone (the user cleared the plot).
    void update(Figure& figure);

    // The axes of `figure` this log decorates (its time axes).
    std::vector<Axes*> time_axes(Figure& figure) const;

    // Moves the time axes of `figure` so that `t` (log time, seconds) is in
    // the middle.  False when `figure` has none.
    bool center_on(Figure& figure, double t) const;

    // ─── CSV ─────────────────────────────────────────────────────────────

    // "topic.field" (or "topic[N].field") of each field of this log plotted in
    // `figure`, in plot order, without repeats.
    std::vector<std::string> csv_columns(const Figure& figure) const;

    // Writes those fields to `path` (time in seconds since boot, as plotted,
    // one row per logged timestamp).  False with `error` set when there is
    // nothing to write or the file cannot be written.
    bool export_csv(const Figure&      figure,
                    const std::string& path,
                    std::string&       error,
                    Px4CsvExportStats* stats = nullptr) const;

    // ─── UI ──────────────────────────────────────────────────────────────

    // The ULog panel of this log, created on first use.
    ULogFilePanel& panel();

   private:
    struct AxesDecor
    {
        std::vector<std::uint64_t> series;   // Series::instance_id()
        bool                       modes{false};
        bool                       events{false};
    };

    void redecorate(Axes& ax, AxesDecor& d);

    const logs::ULogLogReader&                      index_;
    Px4LogFields                                    fields_;
    Px4Timeline                                     timeline_;
    std::unordered_map<std::uint64_t, AxesDecor>    decor_;     // Axes::instance_id()
    std::unordered_map<std::uint64_t, PlottedField> plotted_;   // Series::instance_id()
    bool                                            show_modes_{true};
    bool                                            show_events_{true};
    std::unique_ptr<ULogFilePanel>                  panel_;
};

}   // namespace spectra::px4
