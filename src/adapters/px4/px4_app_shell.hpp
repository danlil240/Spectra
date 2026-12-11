#pragma once

// Px4AppShell — application shell for spectra-px4 standalone executable.
//
// Owns and wires PX4 adapter backends + panels into a dockspace-driven UI.
// Supports both offline ULog analysis and real-time MAVLink inspection.

#include "px4_bridge.hpp"
#include "px4_csv_export.hpp"
#include "px4_plot_kinds.hpp"
#include "px4_plot_manager.hpp"
#include "px4_recent_files.hpp"
#include "px4_timeline.hpp"
#include "ulog_reader.hpp"

#include <spectra/figure_registry.hpp>
#include <spectra/fwd.hpp>

#include "ui/data/axis_link.hpp"
#include "ui/live_connection_panel.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/px4_panel_helpers.hpp"
#include "ui/ulog_file_panel.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/app_shell.hpp"
#endif

namespace spectra
{
class CommandRegistry;
class Figure;
class LayoutManager;
class ShortcutManager;
class WindowManager;
}   // namespace spectra

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// Px4AppConfig
// ---------------------------------------------------------------------------

struct Px4AppConfig
{
    std::string ulog_file;      // optional: open this ULog on launch
    std::string compare_file;   // optional (--compare): second log shown against ulog_file
    std::string host{"127.0.0.1"};
    uint16_t    port{14540};
    bool        port_from_cli{false};   // --port was given: goes before the session's link
    // Connection string of --link; without it the link listens for UDP on `port`.
    std::optional<MavlinkEndpoint> link;

    bool auto_connect{false};

    // What the live link may send (see Px4Bridge).  The *_from_cli flags keep
    // the session from changing them.
    bool     send_heartbeat{false};
    bool     rate_requests{true};
    bool     send_heartbeat_from_cli{false};
    bool     rate_requests_from_cli{false};
    double   time_window_s{60.0};
    uint32_t window_width{1400};
    uint32_t window_height{800};

    // When true, use ChunkedLineSeries for plotting (efficient for large
    // ULog files and long-running live sessions).  Default: false.
    bool use_chunked{false};

    // Memory budget (bytes) for chunked series.  0 = unlimited.
    size_t chunked_memory_budget{0};

    // Where File > Open Recent is persisted.  Empty keeps the list in memory
    // only; parse_px4_args() fills in Px4RecentFiles::default_path().
    std::string recent_files_path;

    // Where the session (groups, Link X, last log) is autosaved and restored:
    // px4_session.json beside px4_recent.json.  Empty turns the session off.
    std::string session_path;
    // Folder of layout presets (Plots > Save Layout as Preset).  Empty turns
    // presets off.
    std::string presets_dir;

    // True when --window-s was given: the session's history window then does
    // not override it.
    bool window_from_cli{false};

    // Prefix of the labels of comparison-log series, so two flights can be
    // told apart on one axes.
    std::string comparison_label_prefix{"B: "};

    // --export-csv OUT: write the fields of `export_csv` from `ulog_file` to
    // OUT and exit without opening a window.  Empty means the normal app.
    std::string         export_csv_path;
    Px4CsvExportOptions export_csv;
};

Px4AppConfig parse_px4_args(int argc, char** argv, std::string& error_out);

struct Px4Session;
class Px4UlogBindingProvider;

// ---------------------------------------------------------------------------
// SeriesKey — identity of a plotted field: log, topic, instance and field
// path.  "q" with array_idx 2 and "q[2]" with array_idx -1 are the same key.
// `log_id` is 0 for the primary log (and for live fields), 1 for the comparison
// log; the same field of the two logs has two keys.
// ---------------------------------------------------------------------------

struct SeriesKey
{
    std::string topic;
    std::string field;
    int         array_idx{-1};
    uint8_t     multi_id{0};
    uint8_t     log_id{0};

    std::string path() const
    {
        return array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
    }
    bool operator==(const SeriesKey& o) const
    {
        return log_id == o.log_id && multi_id == o.multi_id && topic == o.topic
               && path() == o.path();
    }
};

// ---------------------------------------------------------------------------
// AutoPlotField — one field within a subplot group.
// ---------------------------------------------------------------------------

// Another place a field may be read from: topics are renamed between PX4
// versions (vehicle_gps_position / sensor_gps).  See resolve_preset_fields().
struct FieldAlternative
{
    std::string topic;
    std::string field;
    uint8_t     multi_id{0};
    // The source named no instance: resolve_preset_fields() picks the best one.
    bool auto_instance{false};
};

struct AutoPlotField
{
    std::string topic;
    std::string field;
    int         array_idx{-1};
    uint8_t     multi_id{0};
    // `multi_id` was not given (a preset naming no instance): the first
    // resolve_preset_fields() replaces it with the best instance of the topic.
    // A session or saved preset always gives one, which is then honoured.
    bool        auto_instance{false};
    uint8_t     log_id{0};   // 0 primary log, 1 comparison log (see SeriesKey)
    std::string label;
    float       scale{1.0f};   // applied to the extracted values (unit conversion)
    bool        live{false};   // samples come from the plot manager's live feed
    // Drawn against the subplot's right (twin) Y axis.
    bool right_axis{false};
    // Only in a preset that has not met a log yet: the other sources of this
    // field; the first one the log holds is used and the list is then emptied.
    std::vector<FieldAlternative> alternatives;

    std::vector<double> times;
    std::vector<float>  values;

    SeriesKey key() const { return {topic, field, array_idx, multi_id, log_id}; }
};

// ---------------------------------------------------------------------------
// SubplotGroup — the fields shown in one subplot.  Auto Plot presets, fields
// added by double-click / drop and live fields are all groups; the shell
// draws exactly the groups it holds.
// ---------------------------------------------------------------------------

struct SubplotGroup
{
    // Identity of a group that was split while its live fields wait for a
    // bridge: the log part and the deferred live part share it, so the live
    // fields rejoin the same subplot.  0 = none.
    uint64_t                   id{0};
    std::string                title;
    std::string                ylabel;
    std::string                ylabel_right;   // label of the twin Y axis (right_axis fields)
    std::vector<AutoPlotField> fields;

    // What the subplot shows (see px4_plot_kinds.hpp).  The other kinds than Time draw data
    // derived from `fields`, without the flight-mode bands and event markers.  Spectrum and
    // Trajectory take no part in the shared time axis and the time origin; Spectrogram does.
    SubplotKind kind{SubplotKind::Time};
    // X axis label of a Trajectory group; empty = "East [m]".  Unused by the other kinds.
    std::string xlabel;

    // The lines of a Spectrum / Trajectory group, computed when the group is built or its
    // fields change (not every frame), and the series that show them.
    struct DerivedLine
    {
        std::string         label;
        std::vector<double> x;
        std::vector<float>  y;
    };
    std::vector<DerivedLine> derived;
    // Spectrogram: the image, and the time offset it was last drawn with.
    SpectrogramImage                    image;
    double                              image_offset{0.0};
    std::vector<const spectra::Series*> derived_series;
    const spectra::Axes*                derived_axes{nullptr};
    bool                                derived_dirty{true};
    // Trajectory: the box of the track, and the limits last set to show it to scale.
    spectra::AxisLimits track_x{}, track_y{};
    spectra::AxisLimits scaled_x{}, scaled_y{};

    // Title / labels / grid are applied when the group is created or its field
    // list changes (style_dirty), not every frame, so edits made to the axes
    // afterwards survive.
    bool                 style_dirty{true};
    const spectra::Axes* styled_axes{nullptr};
};

// ---------------------------------------------------------------------------
// Px4AppShell
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI
class Px4AppShell : public spectra::ui::shell::AppShell
#else
class Px4AppShell
#endif
{
   public:
    explicit Px4AppShell(const Px4AppConfig& cfg);
    ~Px4AppShell();

    Px4AppShell(const Px4AppShell&)            = delete;
    Px4AppShell& operator=(const Px4AppShell&) = delete;
    Px4AppShell(Px4AppShell&&)                 = delete;
    Px4AppShell& operator=(Px4AppShell&&)      = delete;

    // Bind to the Spectra render figure.  It holds the auto-plot and fields
    // until set_figure_source() lets other figures hold their own.
    void set_canvas_figure(spectra::Figure* fig);

    // Multi-figure support (new figures, split panes).  `registry` resolves
    // figure ids (a closed figure drops its plots); `active_figure` names the
    // figure the user is looking at, which receives new fields, Auto Plot and
    // Close All Plots.  Without it every plot goes to the canvas figure.
    void set_figure_source(spectra::FigureRegistry*           registry,
                           std::function<spectra::FigureId()> active_figure);
    // The figure new plots go to (the canvas figure in single-figure mode).
    spectra::Figure* target_figure() const;
    // Which figure is drawn at a screen point (split panes); without it drops
    // go to the active figure.
    void set_figure_hit_test(std::function<spectra::FigureId(float, float)> figure_at);

    // Plot a topic / field dragged from the ULog or Live panel into `figure`
    // (the active figure when null).  `axes_index` is the subplot under the
    // cursor: an auto-plot subplot gets the field added to its group.  A
    // payload with no field adds every field of the topic.  Returns false
    // when nothing could be plotted.
    bool drop_field(const Px4FieldDragPayload& payload,
                    spectra::Figure*           figure     = nullptr,
                    int                        axes_index = -1);

    // The subplot a double-clicked field joins: the one last clicked in the
    // plot area.  `axes_index` < 0 clears it.
    void select_subplot(spectra::Figure* figure, int axes_index);
    // Selected subplot of the active figure, -1 when none (or it is gone).
    int selected_subplot();
    // A field double-clicked in the ULog / Live browser: it joins the selected
    // subplot of the active figure; with none selected, or with `new_subplot`
    // (Shift+double-click), it gets a subplot of its own.
    bool activate_field(const Px4FieldDragPayload& payload, bool new_subplot = false);

    // Plots a user formula over the open log in a new subplot of the active
    // figure.  `expression` combines logged fields written topic.field with
    // arithmetic and the evaluator's functions (see px4_derived.hpp); `label`
    // names the series (the expression when empty).  False with `error` set
    // when nothing was added.
    bool add_formula(const std::string& label, const std::string& expression, std::string& error);

    // Adds a Spectrum subplot (Welch PSD in dB against frequency) for the plotted field that
    // `s` shows, titled "<label> spectrum".  False (with a toast) when `s` is not a plotted
    // log field or has too few samples.  Live (MAVLink) fields are not supported.
    bool show_spectrum_for_series(const spectra::Series* s);
    // Same, for a field with samples (as held by a group).
    bool add_spectrum(const AutoPlotField& field);
    // The same for a Spectrogram subplot (PSD in dB over time and frequency).
    bool show_spectrogram_for_series(const spectra::Series* s);
    bool add_spectrogram(const AutoPlotField& field);

    // Adds a Trajectory subplot of the local position (East on X, North on Y), with the
    // setpoint track when the log has vehicle_local_position_setpoint.  False when the log
    // has no vehicle_local_position.
    bool add_trajectory_xy();
    // True when the open log holds vehicle_local_position (enables the menu entry).
    bool can_add_trajectory_xy() const;

    // True for a series the shell created for a plotted field (any figure); false for
    // timeline bands and event lines and for series it did not create.  The series
    // context menu (Hide, Rename, Remove) is offered for these only.
    bool is_field_series(const spectra::Series* s) const;

    // Figures with their own px4 plot set (for tests / status display).
    size_t plotted_figure_count() const { return plots_.size(); }

    // Wire WindowManager for OS-level panel tearoff.
    void set_window_manager(spectra::WindowManager* wm);

    void set_layout_manager(spectra::LayoutManager* lm);

    bool panel_visible(const char* id) const;
    void set_panel_visible(const char* id, bool v);

    bool nav_rail_visible() const;
    bool nav_rail_expanded() const;
    void set_nav_rail_visible(bool v);
    void set_nav_rail_expanded(bool v);

    // Initialise components.
    bool init();

    // Shut down all components.
    void shutdown();

    // Per-frame update (call from render loop).
    void poll();

    // Draw ImGui UI (call from ImGui frame).
    void draw();

    // Process deferred panel create/destroy — call AFTER app.step().
    void process_pending_panels();

    // Request graceful shutdown.
    void request_shutdown() { shutdown_requested_.store(true, std::memory_order_relaxed); }
    bool shutdown_requested() const { return shutdown_requested_.load(std::memory_order_relaxed); }

    // Open a ULog file (offline analysis) on a worker thread.  Returns true
    // when the load was started (false for an empty path).  The log that is
    // open stays loaded and visible until poll() sees the new one finish; a
    // failed load keeps it and queues an error toast.  Starting another open
    // cancels the one in flight.  The worker only touches its own reader.
    bool open_ulog(const std::string& path);
    // open_ulog() then wait and apply the result (for tests and for the CLI
    // path that needs the log before the first frame).  Returns true when the
    // log loaded.
    bool open_ulog_blocking(const std::string& path);
    // True while a load is in flight.
    bool loading() const { return load_job_ != nullptr; }
    // Fraction (0..1) of the in-flight load's file parsed; 0 when idle.
    double load_progress() const;
    // "Loading name.ulg 42 %" while a load is in flight, else empty.
    std::string load_status_text() const;

    // OS drag-and-drop: a dropped .ulg/.ulog file is queued and opened on the
    // next poll() (outside the windowing backend's event callback).  Returns
    // false, and leaves the open log untouched, for any other file type.
    // set_window_manager() routes the window manager's file drops here.
    bool handle_file_drop(const std::string& path);
    // Opens the queued dropped file, if any.  Called by poll().
    bool process_pending_file_drop();
    // True for paths with a ULog extension (.ulg / .ulog, any case).
    static bool is_ulog_path(const std::string& path);

    // Toasts (open results, rejected drops) go to `queue`, normally the
    // window's; null falls back to the shell's own queue.
    void                     set_toast_queue(spectra::ui::ToastQueue* queue);
    spectra::ui::ToastQueue& toasts() { return *toasts_; }

    // Axis links of the auto-plot subplots go through `mgr`, normally the
    // window's; null falls back to the shell's own manager.
    void                      set_axis_link_manager(spectra::AxisLinkManager* mgr);
    spectra::AxisLinkManager& axis_link_manager() { return *link_mgr_; }

    // Plots > Link X Axes: auto-plot subplots share one X range (default on).
    bool link_x() const { return link_x_; }
    void set_link_x(bool on);

    // Plots > Follow Live Data: live plots keep the newest sample at the right
    // edge.  Turns itself off when the user pans or zooms a live plot; turning
    // it on again snaps the live plots back to the newest data.
    bool follow_live() const { return follow_live_; }
    void set_follow_live(bool on);

    // Plots > Show Flight Modes / Show Events: the open log's mode spans are
    // drawn as bands and its events (arming, failsafe, parameter changes,
    // dropouts, warnings) as vertical lines on every subplot the shell owns.
    // Both default on.  Toggling re-applies them at once.
    bool show_flight_modes() const { return show_modes_; }
    void set_show_flight_modes(bool on);
    bool show_events() const { return show_events_; }
    void set_show_events(bool on);
    // The timeline of the open log (empty without a log), built when it loaded.
    const Px4Timeline& timeline() const { return timeline_; }

    // Centre every subplot on time `t` (log seconds since boot, whatever the
    // time origin), keeping its X span.  Returns false when there is no subplot
    // to move.  A click on a row of the Log tab calls it.
    bool center_plots_on(double t);

    // Plots > Time Origin: what X = 0 means on the plots of the open log.  The
    // log series, the flight-mode bands, the event lines and the Log tab times
    // are all shifted by origin_offset(); live series are not.  Plotted X is
    // boot seconds minus origin_offset().
    TimeOrigin time_origin() const { return time_origin_; }
    double     origin_offset() const { return origin_offset_; }
    // The offset `origin` would have for the open log; nothing when the log
    // cannot provide it.
    std::optional<double> origin_offset_for(TimeOrigin origin) const;
    // Why `origin` is not available ("" when it is); the menu tooltip.
    std::string time_origin_unavailable_reason(TimeOrigin origin) const;
    // Switches the origin, keeping the data in view: every log subplot's X
    // range moves by the same amount as the data.  False (with a warning toast)
    // when the open log cannot provide it; nothing changes then.
    bool set_time_origin(TimeOrigin origin);

    // ---- Comparison log -------------------------------------------------
    // A second flight shown beside the primary log (File > Open Comparison
    // Log).  Fields of it are identified by SeriesKey::log_id == 1, labelled
    // with config().comparison_label_prefix and drawn dashed.  It keeps its
    // own time origin; flight-mode bands and events are the primary log's only.
    //
    // Loads on the worker thread like open_ulog() (and, like it, cancels an
    // open in flight).  Opening a new primary log keeps the comparison log;
    // close_ulog() closes both.
    bool open_comparison_ulog(const std::string& path);
    bool open_comparison_ulog_blocking(const std::string& path);
    // Closes the comparison log and removes its series; the primary log and
    // its series stay.
    void close_comparison_ulog();
    // Closes the primary log and the comparison log, and removes every logged
    // series (live series stay).
    void               close_ulog();
    bool               comparison_open() const { return comparison_reader_.is_open(); }
    const std::string& comparison_file() const { return comparison_file_; }
    // Reader of log `log_id` (0 primary, 1 comparison); null when not open.
    // This is the handle a `ulog://` resolver reads signals through.
    const ULogReader* log_reader(uint8_t log_id) const;
    // X = 0 of the comparison log's series (see time_origin()).
    TimeOrigin comparison_time_origin() const { return comparison_origin_; }
    double     comparison_origin_offset() const { return comparison_offset_; }
    // Sets the comparison log's own origin; false (warning toast, nothing
    // changed) when it cannot provide it.
    bool set_comparison_time_origin(TimeOrigin origin);
    // Plots > Align Logs at Arming: both logs get the Arming origin.  When
    // either log has no arming event a toast says so and nothing changes.
    bool align_logs_at_arming();
    // Why align_logs_at_arming() would refuse ("" when it can run).
    std::string align_logs_unavailable_reason() const;

    // Message for the last failed open / rejected drop (empty after a success).
    const std::string& last_open_error() const { return last_open_error_; }

    // Append the flight-review style preset groups for the loaded ULog to the
    // active figure, skipping fields that are already plotted.  Existing
    // groups (including manual ones) are never removed.  Opening a log runs
    // it only when the figure has no groups yet.
    void auto_plot_ulog();

    // Remove every group (auto-generated and manually added) from the active
    // figure.  Series the shell did not create are left alone.
    void close_all_plots();

    // ---- Session and layout presets -------------------------------------
    // The groups of the active figure (and Link X, history window, open log)
    // as a session; keys and labels only, never samples.
    Px4Session capture_session() const;

    // How a saved layout fared against the open log.
    struct LayoutResult
    {
        size_t applied{0};   // log fields plotted
        size_t missing{0};   // log fields the open log does not have
        size_t total{0};     // applied + missing (live fields are not counted)
    };
    // Replace the active figure's groups with `groups`, resolving every field
    // by key against the open log: fields it lacks are dropped.  Live fields
    // are added once a bridge is connected (now, or on a later poll()).
    LayoutResult apply_groups(const std::vector<SubplotGroup>& groups);
    // Result of the last layout (session restore or preset) that was applied.
    const LayoutResult& last_layout_result() const { return last_layout_; }

    // Write the session to config().session_path.  False when sessions are
    // off or the write failed (last_session_error() says why).
    bool save_session();
    // True while a restored layout waits for the log to finish loading.
    bool session_restore_pending() const { return pending_layout_.has_value(); }
    // Why the last session load / save failed (empty after a success).
    const std::string& last_session_error() const { return last_session_error_; }
    // Minimum seconds between two autosaves while the groups change (default 2).
    void set_session_autosave_interval(double seconds) { autosave_interval_s_ = seconds; }

    // Presets are files in config().presets_dir named <name>.json.
    // Names are reduced to letters, digits, space, '-', '_' and '.'.
    static std::string       sanitize_preset_name(const std::string& name);
    bool                     save_preset(const std::string& name);
    bool                     apply_preset(const std::string& name);
    std::vector<std::string> list_presets() const;
    // Built-in presets (px4_presets.hpp) are applied by name; a name that is
    // not built in, or a log with none of the preset's signals, plots nothing
    // and says so with one toast.
    bool apply_builtin_preset(const std::string& name);

    // Subplot grid {rows, cols} used for `num_groups` auto-plot groups.  Four
    // or more groups are tiled into columns so every plot fits the canvas.
    static std::pair<int, int> auto_plot_grid(int num_groups);

    // Most-recently-opened ULog files (newest first).
    const Px4RecentFiles& recent_files() const { return recent_; }
    // Open a recent entry; a file that no longer exists is dropped from the list.
    bool open_recent(const std::string& path);
    void clear_recent_files();

    // File picker used by "Open ULog..." (default: native dialog).  Returns the
    // chosen path, or empty when cancelled.
    void set_file_chooser(std::function<std::string()> chooser);

#ifdef SPECTRA_USE_IMGUI
    // Register the px4 commands (open ULog, quit) with the app's command
    // registry and bind their keyboard shortcuts (Ctrl+O).  Both must
    // outlive the shell, or call unregister_commands() before they go away.
    void register_commands(spectra::CommandRegistry& registry, spectra::ShortcutManager& shortcuts);
    void unregister_commands();
    // Drop the registry / shortcut pointers without touching them: for when
    // the window that owned them is already destroyed (closing it frees both).
    void forget_commands()
    {
        cmd_registry_ = nullptr;
        shortcut_mgr_ = nullptr;
    }
    // Run a command from the app's registry (no-op before register_commands()).
    void run_command(const char* id);
#endif

    // True when there is nothing to plot (no ULog open, no MAVLink link, no
    // fields): the canvas shows an "Open ULog" empty state instead of an
    // empty 0-1 axes, and the canvas figure has no axes.
    bool empty_state_visible() const;

    // The only entry points for the MAVLink link (menus, panel, --connect).
    // connect_live() records the link in the config, restarts the bridge and
    // attaches it to every plot manager; disconnect_live() stops the bridge.
    void connect_live(const MavlinkEndpoint& link);
    void connect_live(uint16_t port);                    // listen for UDP on this port
    void connect_live() { connect_live(live_link()); }   // the configured link
    void disconnect_live();

    // The link in use, or the one Connect would open.
    MavlinkEndpoint live_link() const;

    // Accessors.
    ULogReader& reader() { return reader_; }
    Px4Bridge&  bridge() { return bridge_; }
    // Null before init().
    LiveConnectionPanel* live_panel() { return live_panel_.get(); }
    // Plot manager of the target figure (see set_figure_source()).
    Px4PlotManager&     plot_manager() { return active_plots().mgr; }
    const Px4AppConfig& config() const { return cfg_; }
    // Resolves `ulog://` layout bindings against the primary log.  Register it
    // with the window's LayoutSession (main.cpp) and clear it before the shell
    // goes away.
    Px4UlogBindingProvider& ulog_binding_provider();

#ifdef SPECTRA_USE_IMGUI
   protected:
    void on_register_panels() override;
    void on_populate_menus(spectra::ui::shell::MenuBar& bar) override;
    void on_populate_nav_rail(spectra::ui::shell::NavRail& rail) override;
    void on_default_layout(unsigned int dockspace_id) override;
    void on_build_status_bar(spectra::ui::shell::StatusBar& bar) override;
    std::unique_ptr<spectra::ui::shell::CanvasHost> create_canvas_host() override;
#endif

   private:
    // A series the shell created, so only it is updated or removed.
    struct OwnedSeries
    {
        SeriesKey        key;
        spectra::Series* series{nullptr};
        // Label the field and the series last agreed on.  A series label that
        // differs from it was renamed by the user; a field label that differs
        // came from a newly applied layout.
        std::string label;
    };

    // The plots shown in one figure: its subplot groups and the manager that
    // feeds them.
    struct FigurePlots
    {
        spectra::FigureId         id{spectra::INVALID_FIGURE_ID};
        spectra::Figure*          figure{nullptr};
        bool                      primary{false};   // the canvas figure
        Px4PlotManager            mgr;
        std::vector<SubplotGroup> groups;
        std::vector<OwnedSeries>  owned;
        // Spectrum / trajectory lines on the figure.  Kept here as well as in their group: a
        // preset replaces the groups, and the lines of the old ones must still be removed.
        std::vector<const spectra::Series*> derived_drawn;
        bool                                placeholder_styled{false};
        std::optional<spectra::LinkGroupId> link_group;   // X link of the auto-plot axes
        uint64_t                            last_revision{static_cast<uint64_t>(-1)};

        // X range last set on the live axes by the follow-live logic; a
        // different range on one of them means the user moved the view.
        bool   follow_valid{false};
        double follow_lo{0.0};
        double follow_hi{0.0};

        // Timeline bands / lines the shell added to one subplot: they are
        // stripped and re-added when the timeline or a toggle changes
        // (generation) or the subplot's series list changed.
        struct Decor
        {
            spectra::Axes*                axes{nullptr};
            std::vector<spectra::Series*> series;
            uint64_t                      generation{0};
            size_t                        series_count{0};   // axes series incl. these
        };
        std::vector<Decor> decor;
    };

    FigurePlots&                 active_plots() { return *plots_[active_plots_]; }
    const FigurePlots&           active_plots() const { return *plots_[active_plots_]; }
    std::unique_ptr<FigurePlots> make_figure_plots(spectra::Figure* fig, spectra::FigureId id);
    // Resolve figure ids, drop closed figures and pick the active plot set.
    void refresh_figure_targets();
    // Plot set of `fig`, created for a figure the registry knows; else null.
    FigurePlots* plots_for(spectra::Figure* fig);
    void         draw_field_drop_target();
    // Remembers the subplot a left click in the plot area lands on.
    void track_subplot_click();
    // Names the flight modes in a strip along the top of each figure's first
    // time subplot (the bands themselves are kept out of the legend).
    void draw_mode_strip();

    // A ULog being parsed on a worker thread.  The worker touches only
    // `reader`, `bytes_parsed` (through the reader's hooks), `cancel`, `ok`,
    // `error` and `done`; `ok` and `error` are read after `done` is observed.
    struct LoadJob
    {
        std::string           path;
        uint8_t               log_id{0};   // 0 primary, 1 comparison
        ULogReader            reader;
        std::atomic<uint64_t> bytes_parsed{0};
        std::atomic<uint64_t> bytes_total{0};
        std::atomic<bool>     cancel{false};
        std::atomic<bool>     done{false};
        bool                  ok{false};
        std::string           error;
        std::thread           thread;
    };

    // Cancel and join the in-flight load, discarding its result.
    void cancel_load();
    // Apply the finished load, if any (called by poll()).
    void poll_load_job();
    void finish_load(LoadJob& job);

    bool open_ulog_with_dialog();
    bool open_comparison_with_dialog();
    void sync_canvas_figure(bool force = false);
    void sync_figure(FigurePlots& fp, bool force);
    void sync_groups(FigurePlots& fp, bool force);
    // Re-extracts the fields read from log `log_id`; fields of the other log
    // are left as they are.
    void reload_groups(FigurePlots& fp, uint8_t log_id = 0);
    // Samples of a logged field from its log.
    bool extract_group_field(const FigurePlots&   fp,
                             const AutoPlotField& f,
                             std::vector<double>& times,
                             std::vector<float>&  values) const;
    // Plotted X is boot seconds minus this (the origin of the field's log).
    double offset_for_log(uint8_t log_id) const;
    // The origin offset the X view of a subplot with these fields follows.
    double view_offset_for(const std::vector<AutoPlotField>& fields) const;
    // Applies new origins to both logs, moving the data and the views.
    void apply_origins(TimeOrigin primary,
                       double     primary_offset,
                       TimeOrigin comparison,
                       double     comparison_offset);
    void finish_comparison_load(LoadJob& job);
    // The restored layout (or the automatic auto-plot) once the logs it needs are in.
    void apply_pending_layout();
    // Removes the fields of `log_id` from every figure's groups.
    void remove_log_fields(uint8_t log_id);
    bool start_load(const std::string& path, uint8_t log_id);
    // Fields added straight to the plot manager (live panel, tests) become
    // groups of their own.
    void        adopt_manager_fields(FigurePlots& fp);
    bool        is_live_field(const PlotField& pf) const;
    static bool has_key(const FigurePlots& fp, const SeriesKey& key);
    void        rebuild_figure_axes(FigurePlots& fp, int rows, int cols);
    // Draw (or remove) the timeline on the subplots of `fp`'s groups.
    void apply_timeline(FigurePlots& fp);
    // The X axis label of a subplot group under the current time origin.
    std::string x_label_for(const SubplotGroup& group) const;
    // Y axis label of a subplot group (a Spectrum group defaults to "PSD [dB]").
    static std::string y_label_for(const SubplotGroup& group);
    // Builds the lines or the image of a Spectrum / Trajectory / Spectrogram group.
    void compute_derived(SubplotGroup& group);
    // Draws such a group on `ax` (recomputed when `rebuild` or when the group is new on this
    // axes).  True when it was drawn anew, and the axes fitted to it.
    bool sync_derived_group(FigurePlots& fp, SubplotGroup& group, spectra::Axes& ax, bool rebuild);
    // Adds a subplot of `kind` made from one plotted log field; false (with a toast) when the
    // field cannot supply it.
    bool add_frequency_view(const AutoPlotField& field, SubplotKind kind);
    // The logged field that the plotted series `s` shows, or null.
    const AutoPlotField* field_of_series(const spectra::Series* s) const;
    // Re-evaluates the origin against the log that just loaded.
    void   refresh_time_origin();
    size_t decor_series_on(const FigurePlots& fp, const spectra::Axes& ax) const;
    // Re-fits the flight-mode bands to the visible Y range of their axes (every poll).
    void update_timeline_bands();
    void unlink_axes(FigurePlots& fp);
    void apply_axis_links(FigurePlots& fp);
    void refresh_recent_menu();
    void sync_layout_chrome();

    // Session / presets.
    bool restore_session();
    void restore_pending_live();
    void autosave_session();
    void report_layout(const LayoutResult& r);
    // "Does the open log hold topic / multi_id / field path?" over `fp`'s manager.
    std::function<bool(const std::string&, uint8_t, const std::string&)> log_field_lookup(
        const Px4PlotManager& mgr) const;
    // The groups of built-in preset `name`, settled against the open log.
    bool        resolve_builtin(FigurePlots&               fp,
                                const std::string&         name,
                                std::vector<SubplotGroup>& groups) const;
    std::string session_signature() const;
    void        refresh_presets_menu();
    void        draw_preset_popup();
    void        draw_formula_popup();

    void draw_ulog_file(bool* p_open = nullptr);
    void draw_live_connection(bool* p_open = nullptr);
    void draw_canvas_empty_state(const spectra::Rect& region);

    friend class Px4CanvasHost;

    Px4AppConfig cfg_;

    ULogReader reader_;
    Px4Bridge  bridge_;

    // The comparison log.  `comparison_mgr_` only extracts samples and lists
    // topics for it (it holds no plotted fields).
    ULogReader     comparison_reader_;
    Px4PlotManager comparison_mgr_;
    Px4Timeline    comparison_timeline_;
    TimeOrigin     comparison_origin_{TimeOrigin::Boot};
    double         comparison_offset_{0.0};
    std::string    comparison_file_;
    // From a restored session: opened once the primary log is in.
    std::string pending_comparison_path_;
    TimeOrigin  pending_comparison_origin_{TimeOrigin::Boot};
    // A restored comparison file that was not there; reported once when its
    // series are skipped.
    std::string missing_comparison_path_;

    // One plot set per figure; [0] is the canvas figure's and always exists.
    std::vector<std::unique_ptr<FigurePlots>>      plots_;
    std::unique_ptr<Px4UlogBindingProvider>        ulog_binding_;
    size_t                                         active_plots_{0};
    spectra::FigureRegistry*                       figure_registry_{nullptr};
    std::function<spectra::FigureId()>             active_figure_fn_;
    std::function<spectra::FigureId(float, float)> figure_at_fn_;
    spectra::Figure*                               selected_figure_{nullptr};
    int                                            selected_axes_{-1};

    std::unique_ptr<ULogFilePanel>       file_panel_;
    std::unique_ptr<LiveConnectionPanel> live_panel_;

    std::atomic<bool> shutdown_requested_{false};

    std::string last_open_error_;
    std::string pending_drop_path_;

    std::unique_ptr<LoadJob> load_job_;
    bool                     last_load_ok_{false};
    std::string              last_load_error_;

    spectra::ui::ToastQueue   own_toasts_;
    spectra::ui::ToastQueue*  toasts_{&own_toasts_};
    spectra::AxisLinkManager  own_link_mgr_;
    spectra::AxisLinkManager* link_mgr_{&own_link_mgr_};
    bool                      link_x_{true};
    bool                      follow_live_{true};
    bool                      show_modes_{true};
    bool                      show_events_{true};
    Px4Timeline               timeline_;
    TimeOrigin                time_origin_{TimeOrigin::Boot};
    double                    origin_offset_{0.0};   // boot seconds at the origin
    uint64_t decor_generation_{1};                   // bumped when the timeline or a toggle changes

    // Session state.  A restored layout waits in pending_layout_ for the log
    // (applied by finish_load, which then skips the automatic auto-plot);
    // live fields wait in pending_live_ for a connected bridge.
    std::optional<std::vector<SubplotGroup>> pending_layout_;
    std::vector<SubplotGroup>                pending_live_;
    uint64_t                                 next_group_id_{1};
    LayoutResult                             last_layout_;
    std::string                              last_session_error_;
    std::string                              last_file_;     // the log open now, for the session
    std::string                              session_sig_;   // of the groups last seen
    bool                                     session_dirty_{false};
    bool                                     session_exit_saved_{false};
    double                                   autosave_interval_s_{2.0};
    std::chrono::steady_clock::time_point    last_autosave_{std::chrono::steady_clock::now()};
    bool                                     presets_menu_dirty_{true};
    bool                                     preset_popup_requested_{false};
    char                                     preset_name_buf_[64]{};
    bool                                     formula_popup_requested_{false};
    char                                     formula_name_buf_[64]{};
    char                                     formula_expr_buf_[256]{};
    std::string                              formula_error_;

    Px4RecentFiles               recent_;
    bool                         recent_menu_dirty_{true};
    std::function<std::string()> file_chooser_;
    spectra::CommandRegistry*    cmd_registry_{nullptr};
    spectra::ShortcutManager*    shortcut_mgr_{nullptr};

#ifdef SPECTRA_USE_IMGUI
    std::map<std::string, bool> pending_panel_visibility_;
#endif
};

}   // namespace spectra::adapters::px4
