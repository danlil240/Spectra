#pragma once

// Px4AppShell — application shell for spectra-px4 standalone executable.
//
// Owns and wires PX4 adapter backends + panels into a dockspace-driven UI.
// Supports both offline ULog analysis and real-time MAVLink inspection.

#include "px4_bridge.hpp"
#include "px4_plot_manager.hpp"
#include "px4_recent_files.hpp"
#include "ulog_reader.hpp"

#include <spectra/figure_registry.hpp>
#include <spectra/fwd.hpp>

#include "ui/data/axis_link.hpp"
#include "ui/live_connection_panel.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/px4_panel_helpers.hpp"
#include "ui/ulog_file_panel.hpp"

#include <atomic>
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
    std::string ulog_file;   // optional: open this ULog on launch
    std::string host{"127.0.0.1"};
    uint16_t    port{14540};
    bool        auto_connect{false};
    double      time_window_s{60.0};
    uint32_t    window_width{1400};
    uint32_t    window_height{800};

    // When true, use ChunkedLineSeries for plotting (efficient for large
    // ULog files and long-running live sessions).  Default: false.
    bool use_chunked{false};

    // Memory budget (bytes) for chunked series.  0 = unlimited.
    size_t chunked_memory_budget{0};

    // Where File > Open Recent is persisted.  Empty keeps the list in memory
    // only; parse_px4_args() fills in Px4RecentFiles::default_path().
    std::string recent_files_path;
};

Px4AppConfig parse_px4_args(int argc, char** argv, std::string& error_out);

// ---------------------------------------------------------------------------
// SeriesKey — identity of a plotted field: topic, instance and field path.
// "q" with array_idx 2 and "q[2]" with array_idx -1 are the same key.
// ---------------------------------------------------------------------------

struct SeriesKey
{
    std::string topic;
    std::string field;
    int         array_idx{-1};
    uint8_t     multi_id{0};

    std::string path() const
    {
        return array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
    }
    bool operator==(const SeriesKey& o) const
    {
        return multi_id == o.multi_id && topic == o.topic && path() == o.path();
    }
};

// ---------------------------------------------------------------------------
// AutoPlotField — one field within a subplot group.
// ---------------------------------------------------------------------------

struct AutoPlotField
{
    std::string topic;
    std::string field;
    int         array_idx{-1};
    uint8_t     multi_id{0};
    std::string label;
    float       scale{1.0f};   // applied to the extracted values (unit conversion)
    bool        live{false};   // samples come from the plot manager's live feed

    std::vector<double> times;
    std::vector<float>  values;

    SeriesKey key() const { return {topic, field, array_idx, multi_id}; }
};

// ---------------------------------------------------------------------------
// SubplotGroup — the fields shown in one subplot.  Auto Plot presets, fields
// added by double-click / drop and live fields are all groups; the shell
// draws exactly the groups it holds.
// ---------------------------------------------------------------------------

struct SubplotGroup
{
    std::string                title;
    std::string                ylabel;
    std::vector<AutoPlotField> fields;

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
    // connect_live() records the port in the config, restarts the bridge and
    // attaches it to every plot manager; disconnect_live() stops the bridge.
    void connect_live(uint16_t port);
    void disconnect_live();

    // Accessors.
    ULogReader& reader() { return reader_; }
    Px4Bridge&  bridge() { return bridge_; }
    // Null before init().
    LiveConnectionPanel* live_panel() { return live_panel_.get(); }
    // Plot manager of the target figure (see set_figure_source()).
    Px4PlotManager&     plot_manager() { return active_plots().mgr; }
    const Px4AppConfig& config() const { return cfg_; }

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
    };

    // The plots shown in one figure: its subplot groups and the manager that
    // feeds them.
    struct FigurePlots
    {
        spectra::FigureId                   id{spectra::INVALID_FIGURE_ID};
        spectra::Figure*                    figure{nullptr};
        bool                                primary{false};   // the canvas figure
        Px4PlotManager                      mgr;
        std::vector<SubplotGroup>           groups;
        std::vector<OwnedSeries>            owned;
        bool                                placeholder_styled{false};
        std::optional<spectra::LinkGroupId> link_group;   // X link of the auto-plot axes
        uint64_t                            last_revision{static_cast<uint64_t>(-1)};

        // X range last set on the live axes by the follow-live logic; a
        // different range on one of them means the user moved the view.
        bool   follow_valid{false};
        double follow_lo{0.0};
        double follow_hi{0.0};
    };

    FigurePlots&                 active_plots() { return *plots_[active_plots_]; }
    const FigurePlots&           active_plots() const { return *plots_[active_plots_]; }
    std::unique_ptr<FigurePlots> make_figure_plots(spectra::Figure* fig, spectra::FigureId id);
    // Resolve figure ids, drop closed figures and pick the active plot set.
    void refresh_figure_targets();
    // Plot set of `fig`, created for a figure the registry knows; else null.
    FigurePlots* plots_for(spectra::Figure* fig);
    void         draw_field_drop_target();

    // A ULog being parsed on a worker thread.  The worker touches only
    // `reader`, `bytes_parsed` (through the reader's hooks), `cancel`, `ok`,
    // `error` and `done`; `ok` and `error` are read after `done` is observed.
    struct LoadJob
    {
        std::string           path;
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
    void sync_canvas_figure(bool force = false);
    void sync_figure(FigurePlots& fp, bool force);
    void sync_groups(FigurePlots& fp, bool force);
    void reload_groups(FigurePlots& fp);
    // Fields added straight to the plot manager (live panel, tests) become
    // groups of their own.
    void        adopt_manager_fields(FigurePlots& fp);
    bool        is_live_field(const PlotField& pf) const;
    static bool has_key(const FigurePlots& fp, const SeriesKey& key);
    void        rebuild_figure_axes(FigurePlots& fp, int rows, int cols);
    void        unlink_axes(FigurePlots& fp);
    void        apply_axis_links(FigurePlots& fp);
    void        refresh_recent_menu();
    void        sync_layout_chrome();

    void draw_ulog_file(bool* p_open = nullptr);
    void draw_live_connection(bool* p_open = nullptr);
    void draw_canvas_empty_state(const spectra::Rect& region);

    friend class Px4CanvasHost;

    Px4AppConfig cfg_;

    ULogReader reader_;
    Px4Bridge  bridge_;

    // One plot set per figure; [0] is the canvas figure's and always exists.
    std::vector<std::unique_ptr<FigurePlots>>      plots_;
    size_t                                         active_plots_{0};
    spectra::FigureRegistry*                       figure_registry_{nullptr};
    std::function<spectra::FigureId()>             active_figure_fn_;
    std::function<spectra::FigureId(float, float)> figure_at_fn_;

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
