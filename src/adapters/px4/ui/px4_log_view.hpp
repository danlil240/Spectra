#pragma once

// Px4LogView — what the main app's log browser adds for an open PX4 ULog:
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
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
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
class Px4LogLease;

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
    // What the bindings of its lines call the log (DataBinding::file).
    void set_file(std::string file) { file_ = std::move(file); }

    // ─── Plotting ─────────────────────────────────────────────────────────

    struct FieldStyle
    {
        std::string label;   // default "topic.path"
        double      scale{1.0};
        // False: another log's flight modes are on the axes already.
        bool decorate{true};
        // The time on screen stays: that of the other log on these axes, or linked to them.
        bool keep_time{false};
        // Not `decorate`: the line of the other log that shows the same field, or null.
        const Series* pair{nullptr};
    };
    // Adds one field (or derived signal) to `ax`, decorates `ax`, and fits it: an axis the
    // user has zoomed keeps its range.  Null with `error` set when the field cannot be read.
    LineSeries* plot_field(Axes&              ax,
                           const std::string& topic,
                           const std::string& path,
                           uint8_t            multi_id,
                           std::string&       error,
                           const FieldStyle&  style);
    LineSeries* plot_field(Axes&              ax,
                           const std::string& topic,
                           const std::string& path,
                           uint8_t            multi_id,
                           std::string&       error)
    {
        return plot_field(ax, topic, path, multi_id, error, FieldStyle{});
    }

    using LiveSink = std::function<void(Axes&, const AutoPlotField&)>;
    // Draws a preset into the empty `figure` (see plot_px4_layout()) and
    // decorates its time subplots.  With `comparison` its fields are drawn
    // next to this log's.
    Px4PresetPlot plot_preset(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              Px4LogView*               comparison = nullptr,
                              const LiveSink&           live       = {});
    // The same in steps, when the samples are read on another thread (see Px4LayoutLoader).
    // First the empty subplots of `groups`, showing the whole log with its flight modes; then
    // add_group() for each.
    void                         expect(Figure&                          figure,
                                        const std::vector<Axes*>&        axes,
                                        const std::vector<SubplotGroup>& groups);
    Px4PresetPlot                add_group(Axes&               ax,
                                           const SubplotGroup& group,
                                           Px4GroupData        data,
                                           Px4LogView*         comparison);
    std::shared_ptr<Px4LogLease> lease() const { return lease_; }

    // The plots of `figure` with lines of `comparison` show the time of this log, which
    // may be far from that of the other one.
    void show_own_time(Figure& figure, const Px4LogView& comparison);

    // One group of a preset into `ax`, an empty subplot.
    Px4PresetPlot plot_group(Axes& ax, SubplotGroup group);

    // Computes the spectra or the trajectory on `ax` again, with those of `comparison` beside
    // them, or without any when it is null.
    void compare_group(Axes& ax, Px4LogView* comparison);

    // A series of this log plotted elsewhere (the data sidebar reads fields
    // through the generic reader): decorates `ax` and counts `s` as a field.  `origin`: the
    // time origin it is drawn with.
    void adopt(Axes&         ax,
               const Series& s,
               std::string   topic,
               std::string   path,
               uint8_t       multi_id,
               double        scale  = 1.0,
               double        origin = 0.0);
    // A layout filled `s` with a field of this log, or of another one (`mine` false): the next
    // update() of its figure adopts it, or takes the marks of this log off its plot.  The marks
    // are those of the first log on a plot.
    void filled(const Series& s, bool mine, std::string topic, std::string path, uint8_t multi_id);

    // What this view knows about the plots, without the log: taken from it when the log is
    // closed, and given to the view of the same log when that is undone.
    struct Plots;
    std::shared_ptr<Plots> take_plots();
    void                   give_plots(Plots& plots);

    // The field a series of this log shows, when `s` is one this view plotted.
    struct PlottedField
    {
        std::string topic;
        std::string path;
        uint8_t     multi_id{0};
        double      scale{1.0};
        double      origin{0.0};   // the time origin it is drawn with
        double      shift{0.0};    // the part of its Series::time_shift() that is the log's
        bool        decorates{false};
        // To know the line again when undo or redo made it anew: its first log time, and its
        // Series::node_id() in the figure it was last seen in (compared, never followed).
        double        first_t{0.0};
        std::uint64_t node{0};
        const Figure* figure{nullptr};
        std::string   binding{};   // Series::data_binding(), to see that it shows another log
    };
    const PlottedField* plotted_field(const Series* s) const;
    // The Spectrum, Spectrogram or Trajectory group `ax` shows, or null.
    const SubplotGroup* derived_group(const Axes& ax) const;

    // ─── Time origin ─────────────────────────────────────────────────────

    // Plotted X = log time - `origin` + time_shift(), on every plot of this log; `label`
    // is the X label that says so.  Applied to each figure by update(), which
    // keeps the part of the flight in view.
    // `time_of_day`: X is then seconds of the day, shown as hours, minutes and seconds.
    void set_time_origin(double origin, std::string label, bool time_of_day = false);
    // The log moved against the others on its plots: Series::time_shift() of all of its
    // lines.  update() takes over what one of them got otherwise (Shift in Time, undo, a
    // saved layout).
    void   set_time_shift(double shift);
    double time_shift() const { return shift_; }
    // Plotted X = log time - time_offset().
    double time_offset() const { return offset_; }

    // ─── Flight modes and events ─────────────────────────────────────────

    bool show_modes() const { return show_modes_; }
    bool show_events() const { return show_events_; }
    // Applied to each figure by update().
    void set_show_modes(bool on) { show_modes_ = on; }
    void set_show_events(bool on) { show_events_ = on; }

    // Puts this log's bands and event lines on `ax` (as the toggles say) and
    // keeps them there: update() refits and re-toggles them.
    void decorate(Axes& ax);
    // While on, decorate() is left to the next update(): an undo step made meanwhile holds
    // the plotted lines, not the marks, which come and go with the lines.
    void hold_marks(bool on) { hold_marks_ = on; }
    // Takes them off `figure`; update() puts them back on the plots that have lines then.
    void take_marks_off(Figure& figure);
    // True when `ax` carries this log's decorations.
    bool decorates(const Axes& ax) const;

    // Once per frame for the figure on screen: applies the toggles to its
    // decorated axes and fits the bands to their Y ranges.  Forgets axes whose
    // decorations are all gone (the user cleared the plot).
    void update(Figure& figure);

    // The flight modes drawn on `ax`, for their names; none when they are not shown there.
    struct ModeBand
    {
        const Px4ModeSpan* span{nullptr};
        const Series*      band{nullptr};
    };
    std::vector<ModeBand> mode_bands(const Axes& ax) const;

    // The dropouts and events drawn on `ax` (log time, seconds); none when they are not shown.
    struct EventMark
    {
        double        t0{0.0};
        double        t1{0.0};
        const Series* mark{nullptr};
    };
    std::vector<EventMark> event_marks(const Axes& ax) const;

    // The axes of `figure` this log decorates (its time axes).
    std::vector<Axes*> time_axes(Figure& figure) const;

    // Brings `t` (log time, seconds) into view on the time axes of `figure` and marks it
    // with a line (one of the events, so Events off hides it).  With `half_width`, shows that
    // many seconds on each side of it.  False when `figure` has none.
    bool center_on(Figure& figure, double t, double half_width = 0.0);
    // The marked time, while it is shown.
    std::optional<double> marked_time() const { return show_events_ ? mark_ : std::nullopt; }

    // Moves the time axes of `figure` just enough to show `t`: half a view on when it is not in
    // view.
    void follow(Figure& figure, double t);

    // ─── CSV ─────────────────────────────────────────────────────────────

    // A line of `figure` as a CSV column: "topic.field" (or "topic[N].field")
    // with the unit or factor of values that are not as logged ("... [deg]",
    // "... x100").
    struct CsvColumn
    {
        std::string  header;
        PlottedField field;
    };
    // The fields of this log plotted in `figure`, in plot order, without repeats.
    // The labels of the other lines (another log, live telemetry, a spectrum)
    // go to `skipped`.
    std::vector<CsvColumn> csv_columns(const Figure&             figure,
                                       std::vector<std::string>* skipped = nullptr) const;

    // Writes those fields to `path` as plotted (the time from the time origin,
    // the values with their scale), one row per logged timestamp.  False with
    // `error` set when there is nothing to write or the file cannot be written.
    bool export_csv(const Figure&             figure,
                    const std::string&        path,
                    std::string&              error,
                    Px4CsvExportStats*        stats   = nullptr,
                    std::vector<std::string>* skipped = nullptr) const;

    // ─── UI ──────────────────────────────────────────────────────────────

    // The ULog panel of this log, created on first use.
    ULogFilePanel& panel();

   private:
    struct AxesDecor
    {
        std::vector<std::uint64_t> series;         // Series::instance_id(), those not shown too
        std::vector<std::uint64_t> event_series;   // of these, the dropouts and events
        std::uint64_t              mark_series{0};
        bool                       modes{false};
        bool                       events{false};
        bool                       has_modes{false};   // made, shown or not
        bool                       has_events{false};
        double                     origin{0.0};
        double                     offset{0.0};
        std::optional<double>      mark;
        std::optional<std::string> xlabel;               // the time label as last set by the view
        bool                       time_of_day{false};   // the same
        bool                       had_lines{false};     // other series than these
    };
    struct Spectrogram
    {
        double t0{0.0}, t1{0.0}, f0{0.0}, f1{0.0};
        double origin{0.0};
        double offset{0.0};
    };
    struct Filled
    {
        bool        mine{false};
        std::string topic;
        std::string path;
        uint8_t     multi_id{0};
        double      origin{0.0};   // that it was moved to already
    };

    // Whether the binding of `s` names this log; nothing when it names none.
    std::optional<bool> is_named(const Series& s) const;
    // Whether the marks on `ax` are for another log to draw: the first one there.
    bool marks_of_other(const Axes& ax) const;
    // Makes the marks of `ax` anew.
    void redecorate(Axes& ax, AxesDecor& d);
    // Shows, hides and moves the marks that are there.  A flight has hundreds, and to make or
    // free their GPU buffers takes longer than many frames.
    void restyle(Axes& ax, AxesDecor& d);
    void put_time_mark(Axes& ax, AxesDecor& d);
    // Notes the lines of this log in `figure`, and finds those that undo or redo made anew.
    void track_lines(Figure& figure);
    void remember(const Series& line, PlottedField field);
    // Whether `ax` holds a line of this log.
    bool shows_line(const Axes& ax) const;
    // Takes the marks of this log off `ax` for good.
    void undecorate(Axes& ax);
    // Records what a preset drew from the log `log_id` as plots of this view.
    void take(const Px4PresetPlot& out, uint8_t log_id);
    // Moves the series of this log on `ax` to the time origin and the time shift.
    bool shift_series(Axes& ax);
    bool shift_line(Series& s, PlottedField& field) const;
    void label_image(Axes& ax);
    void apply_time_offset(Figure& figure);
    void label_time_axes(Figure& figure);
    // The time origin the spectrogram on `ax` is drawn with.
    double image_origin(const Axes& ax) const;

    const logs::ULogLogReader&                      index_;
    Px4LogFields                                    fields_;
    Px4Timeline                                     timeline_;
    std::shared_ptr<Px4LogLease>                    lease_;
    std::unordered_map<std::uint64_t, AxesDecor>    decor_;     // Axes::instance_id()
    std::unordered_map<std::uint64_t, PlottedField> plotted_;   // Series::instance_id()
    std::unordered_map<std::uint64_t, PlottedField> gone_;      // that show another log now
    std::unordered_map<std::uint64_t, Spectrogram>  images_;    // Series::instance_id()
    std::unordered_map<std::uint64_t, SubplotGroup> derived_;   // Axes::instance_id()
    std::unordered_map<std::uint64_t, Filled>       filled_;    // Series::instance_id()
    // The figure and the AxesBase::node_id() those were last seen with.
    std::unordered_map<std::uint64_t, std::pair<const Figure*, std::uint64_t>> derived_seen_;
    std::unordered_set<std::uint64_t> foreign_;    // seen, and not of this log
    std::unordered_set<std::uint64_t> unmarked_;   // to decorate: Axes::instance_id()
    bool                              hold_marks_{false};
    std::optional<double>             mark_;   // the time asked for last
    std::string                       file_;
    double                            origin_{0.0};
    double                            shift_{0.0};
    double                            offset_{0.0};   // origin_ - shift_
    std::string                       time_label_{"Time (s)"};
    bool                              time_of_day_{false};
    bool                              show_modes_{true};
    bool                              show_events_{true};
    std::unique_ptr<ULogFilePanel>    panel_;
};

// Fills `out` for a series fed from the vehicle; false for any other series.
using DescribeLiveFn = std::function<bool(const Series& s, AutoPlotField& out)>;

// The groups `figure` shows, one per subplot that holds fields of `log`, of
// `comparison` or live ones: what a preset or a session stores.  Any source may
// be null.
std::vector<SubplotGroup> capture_px4_layout(const Figure&         figure,
                                             const Px4LogView*     log,
                                             const Px4LogView*     comparison,
                                             const DescribeLiveFn& live = {});

}   // namespace spectra::px4
