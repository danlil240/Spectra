#pragma once

// Px4LogFileView — the PX4 add-on's view of a ULog in the main app's Log
// Browser (a ui::logs::LogFileView, see px4_plugin.hpp).  It shows
// the ULog panel (topics, metadata, info,
// parameters, logged messages), fields plotted with their derived signals,
// flight-mode bands and event lines on their plots, presets drawn into a new
// figure, and CSV export of the plotted fields (see Px4LogView).
//
// Its fields are dragged with the payload PX4_FIELD_DRAG_TYPE, whose source_id
// is the Log Browser's file id.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/ui/px4_layout_loader.hpp"
#include "adapters/px4/ui/px4_log_view.hpp"
#include "ui/logs/log_file_view.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
}   // namespace spectra

namespace spectra::logs
{
class ULogLogReader;
}

namespace spectra::ui::logs
{
class LogBrowserPanel;
}

namespace spectra::px4
{

class Px4LogFileView final : public ui::logs::LogFileView
{
   public:
    // Live fields of the window, for layouts that hold some.
    struct Live
    {
        DescribeLiveFn        describe;
        Px4LogView::LiveSink  plot;
        std::function<void()> wake;   // any thread: poll_layouts() has something to do
    };

    // `reader` and `panel` outlive the view.  `source`: ui::logs::log_source() of the file.
    // `presets_dir`: the folder of saved presets.
    Px4LogFileView(ui::logs::LogBrowserPanel& panel,
                   const logs::ULogLogReader& reader,
                   uint32_t                   file_id,
                   std::string                name,
                   std::string                source,
                   std::string                presets_dir,
                   Live                       live = {});
    ~Px4LogFileView() override;

    Px4LogView&       log() { return view_; }
    const Px4LogView& log() const { return view_; }
    uint32_t          file_id() const { return file_id_; }

    // Plots a ULog field (or derived signal) into `target` (or the panel's
    // AxesProvider's axes), with the log's flight modes and events.  Null with
    // the panel's status set on failure.
    LineSeries* plot_field(const std::string& topic,
                           const std::string& path,
                           uint8_t            multi_id,
                           Axes*              target = nullptr);
    // The same into a new subplot at the bottom of `figure` (null: a new figure).
    LineSeries* plot_field_in_new_subplot(const std::string& topic,
                                          const std::string& path,
                                          uint8_t            multi_id,
                                          Figure*            figure);
    // A field, or every field of a topic (empty `field`), dragged from the
    // ULog panel.  Returns how many series were added.
    size_t plot_payload(const Px4FieldDragPayload& payload, Axes* target = nullptr);
    // Runs `plot`, which adds lines or subplots, as one undo step (LogBrowserPanel::edit()).
    void edit(const Figure*                figure,
              const Axes*                  target,
              const std::string&           label,
              const std::function<void()>& plot);

    // Preset names: the built-in ones, then those saved in the presets folder.
    std::vector<std::string> preset_names() const;
    // Draws the preset `name` into a new figure (the panel's FigureFactory), or shows the
    // figure it drew before when that still has the same plots.  `into`: an empty figure to
    // use instead of a new one.
    bool               apply_preset(const std::string& name, Figure* into = nullptr);
    const std::string& presets_dir() const { return presets_dir_; }
    // Draws `groups` into a new figure titled `name`.  The subplots appear at once; the samples
    // of a log large enough to be read in the background are read in the background too, and
    // poll_layouts() adds them.
    bool draw_layout(const std::string&        name,
                     std::vector<SubplotGroup> groups,
                     Figure*                   into = nullptr);
    // Once per pass of the main loop: adds what has been read since.  True when it did.
    bool poll_layouts();
    bool loading_layouts() const { return !loading_.empty(); }
    // Says so on the subplots of `figure` that wait for their samples.  Within an ImGui frame.
    void draw_loading_notes(const Figure& figure) const;
    // The layout of `figure`, and saving it as a preset (replacing one of that
    // name).  Built-in presets cannot be renamed or deleted.
    std::vector<SubplotGroup> layout_of(const Figure& figure) const;
    bool                      save_preset(const std::string& name, const Figure& figure);
    bool                      rename_preset(const std::string& from, const std::string& to);
    bool                      delete_preset(const std::string& name);
    // Writes the preset deleted last again, unless its name was taken since.
    bool restore_preset();

    // ─── Time origin ─────────────────────────────────────────────────────

    // What X = 0 is on the plots of this log.  False (status set) when the log
    // has no such time.
    bool       set_time_origin(TimeOrigin origin);
    TimeOrigin time_origin() const { return origin_; }
    bool       has_time_origin(TimeOrigin origin) const;
    // Moves this log's plots `seconds` further to the left: Px4LogView::set_time_shift().
    void   set_manual_offset(double seconds);
    double manual_offset() const { return 0.0 - view_.time_shift(); }

    // ─── Comparison ──────────────────────────────────────────────────────

    // Shows another open ULog against this one: its topics below this log's,
    // its fields next to this log's in presets, and in the plots of `figure`
    // (null: none yet).  0 ends it and takes them off `figure`.
    bool            set_comparison(uint32_t file_id, Figure* figure);
    Px4LogFileView* comparison() const;
    // Both logs start at their first arming.
    bool align_at_arming();

    // Writes the flight modes' names along the top of the first time plot of a
    // figure on screen.  Within an ImGui frame.
    void draw_mode_names(const Figure& figure) const;
    // The Timeline's playhead, a line at log time `t` over every time axis of `figure`.
    void draw_playhead(Figure& figure, double t) const;
    // The time of the message clicked last, over the line that marks it, in the accent colour.
    void draw_time_mark(Figure& figure) const;

    // ─── Derived plots ───────────────────────────────────────────────────

    // Plots an expression over logged fields ("topic.field * 2") in a new
    // subplot of `figure` (null: a new figure).  False with `error` set.
    bool add_formula(const std::string& label,
                     const std::string& expression,
                     Figure*            figure,
                     std::string&       error);
    // North over East, in a new subplot; once per figure.
    bool add_trajectory(Figure* figure);

    // Writes the fields of this log plotted in `figure` to `path` as CSV.
    bool export_csv(const Figure& figure, const std::string& path);

    // Brings `t` into view on the time axes of `figure` that show this log, or shows `half_width`
    // seconds on each side of it.
    bool center_on(Figure& figure, double t, double half_width = 0.0);

    // ─── LogFileView ─────────────────────────────────────────────────────

    void draw(Figure* figure) override;
    void field_plotted(Axes& ax, LineSeries& line, const spectra::logs::LogField& field) override;
    void update_figure(Figure& figure) override;
    // Not when it is only drawn against another log there.
    bool shows(const Figure& figure) const override;
    bool shows_computed(const Figure& figure) const override;
    void take_place_of(LogFileView& old) override;
    void before_undo(Figure& figure) override { view_.take_marks_off(figure); }
    std::unique_ptr<PlotState> take_plot_state() override;
    void                       give_plot_state(std::unique_ptr<PlotState> state) override;

   private:
    // A layout whose samples are being read.
    struct LoadingLayout
    {
        std::string                      name;
        std::unique_ptr<Px4LayoutLoader> loader;
        std::vector<SubplotGroup>        groups;
        std::vector<std::uint64_t>       axes;     // Axes::instance_id() per group
        std::vector<bool>                drawn;    // per group
        std::vector<size_t>              places;   // of the loader's groups, in `groups`
        uint32_t                         compare_id = 0;
        AxisLimits                       span{};   // the X range shown meanwhile, in log time
        Px4PresetPlot                    out;
    };
    // The figure a preset was drawn into, to find it again.
    struct DrawnPreset
    {
        const Figure* figure = nullptr;   // only compared with those that exist
        std::string   request;            // the preset
        std::string   layout;             // of the figure once drawn; empty: still loading
        uint32_t      compare_id = 0;
    };
    bool reads_in_background(const Px4LogFileView* other) const;
    void start_layout(const std::string&        name,
                      Figure&                   figure,
                      std::vector<SubplotGroup> groups,
                      Px4LogFileView*           other);
    void start_reading(LoadingLayout& l, Px4LogFileView* other);
    // Adds the groups that are ready to `figure`, one of them only unless `all`.
    bool                 draw_ready(LoadingLayout& l, Figure& figure, bool all);
    void                 finish_layout(LoadingLayout& l, Figure& figure);
    Figure*              figure_of(const LoadingLayout& l) const;
    const LoadingLayout* loading_in(const Figure& figure) const;
    bool                 has_plots_in(const Figure& figure) const;
    // Waits for the layout `figure` is waiting for, if any.
    void finish_loading(const Figure& figure);
    void report_layout(const std::string& name, const Px4PresetPlot& out);
    // Chooses the columns of a new preset figure once it is on screen.
    void fit_columns(Figure& figure);
    bool show_drawn(const std::string& name, const std::string& request);

    // An empty subplot of `figure`, or of a new figure titled `title`.
    Axes* new_subplot(Figure* figure, const std::string& title);
    // `what`, with the log's name when several are open.
    std::string           figure_title(const std::string& what) const;
    void                  apply_time_offset();
    std::optional<double> origin_offset(TimeOrigin origin) const;
    // Tells the ULog panel which log is compared, if any.
    void sync_comparison();
    void draw_preset_menu(Figure* figure);
    void draw_time_menu();
    void draw_compare_menu(Figure* figure);
    void draw_add_menu(Figure* figure);
    void draw_add_button(Figure* figure);
    void ask_csv_path();

    ui::logs::LogBrowserPanel&          browser_;
    Px4LogView                          view_;
    uint32_t                            file_id_ = 0;
    std::string                         name_;
    std::string                         presets_dir_;
    std::pair<std::string, std::string> deleted_preset_;   // name and text of the last one
    Live                                live_;
    std::vector<LoadingLayout>          loading_;
    // Stopped, but still reading their last field: waiting for it would hold the window.
    std::vector<std::unique_ptr<Px4LayoutLoader>>       stopped_;
    std::map<std::string, DrawnPreset>                  drawn_;
    TimeOrigin                                          origin_ = TimeOrigin::Boot;
    mutable std::map<TimeOrigin, std::optional<double>> origin_offsets_;
    uint32_t                                            compare_id_ = 0;   // Log Browser file id
    // A preset just drawn, until the width it is shown at is known: see fit_columns().
    struct NewPage
    {
        std::uint64_t axes   = 0;   // Axes::instance_id() of the first subplot
        float         width  = 0.0f;
        int           frames = 0;   // of that width
    };
    std::vector<NewPage>     new_pages_;
    std::uint64_t            new_subplot_   = 0;       // Axes::instance_id() of one to scroll to
    bool                     redraw_        = false;   // since the last poll_layouts()
    uint32_t                 shown_compare_ = 0;       // as the ULog panel was told
    std::vector<std::string> preset_menu_;             // read when the menu opens
    std::vector<std::string> saved_menu_;              // those in the presets folder
    std::string              rename_from_;
    char                     name_buf_[128]    = {};
    char                     formula_buf_[512] = {};
    char                     label_buf_[128]   = {};
    std::string              popup_error_;
    // Set by the save dialog, which may outlive this view; draw() writes the file.
    std::shared_ptr<std::string> csv_path_    = std::make_shared<std::string>();
    Figure*                      draw_figure_ = nullptr;   // draw()'s figure, only while it runs
};

// Makes a Px4LogFileView for each PX4 ULog the Log Browser opens.  An empty
// `presets_dir` means Px4Session::default_presets_dir().
ui::logs::LogFileViewFactory make_ulog_file_view_factory(std::string          presets_dir = {},
                                                         Px4LogFileView::Live live        = {});

// The PX4 view of `file_id`, or null (not open, or not a ULog).
Px4LogFileView* find_px4_file_view(const ui::logs::LogBrowserPanel& panel, uint32_t file_id);

// The ULog a window is about: the last one opened that is not the second one
// of a comparison.  0 without one.
uint32_t main_px4_file(const ui::logs::LogBrowserPanel& panel);

}   // namespace spectra::px4
