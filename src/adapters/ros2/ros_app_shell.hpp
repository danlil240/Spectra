#pragma once

// RosAppShell — application shell for spectra-ros standalone executable (G1).
//
// Owns and wires ROS2 adapter backends + panels into a dockspace-driven UI
// with a customizable optional nav rail. The shell is render-thread driven:
// poll() once per frame, then draw() from inside an active ImGui frame.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "bag_display_sync.hpp"
#include "bag_player.hpp"
#include "bag_playhead.hpp"
#include "bag_series_loader.hpp"
#include "display/display_registry.hpp"
#include "message_introspector.hpp"
#include "expression_series.hpp"
#include "ros2_bridge.hpp"
#include "ros_plot_manager.hpp"
#include "ros_export_controller.hpp"
#include "ros_screenshot_export.hpp"
#include "ros_session.hpp"
#include "ros_time_clock.hpp"
#include "service_caller.hpp"
#include "mesh/mesh_library.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "scene/scene_manager.hpp"
#include "subplot_manager.hpp"
#include "topic_discovery.hpp"
#include "topic_monitor_policy.hpp"
#include "topic_subscription_hub.hpp"
#include "ui/expression_editor.hpp"

#include <ui/input/input.hpp>
#include "ui/bag_info_panel.hpp"
#include "ui/bag_playback_panel.hpp"
#include "ui/diagnostics_panel.hpp"
#include "ui/displays_panel.hpp"
#include "ui/field_drag_drop.hpp"
#include "ui/inspector_panel.hpp"
#include "ui/log_viewer_panel.hpp"
#include "ui/node_graph_panel.hpp"
#include "ui/param_editor_panel.hpp"
#include "ui/scene_viewport.hpp"
#include "ui/service_caller_panel.hpp"
#include "ui/tf_tree_panel.hpp"
#include "ui/topic_echo_panel.hpp"
#include "ui/topic_list_panel.hpp"
#include "ui/topic_stats_overlay.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/app_shell.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_manager.hpp"
#endif

namespace spectra
{
class Figure;
class LayoutManager;
class ImGuiIntegration;
}   // namespace spectra

namespace spectra::adapters::ros2
{

/// Severity of the transient toast in the bottom-right corner.
enum class StatusSeverity
{
    Info,
    Success,
    Warning,
    Error
};

enum class LayoutMode
{
    Default,    // monitor + plot + right stats/tools
    PlotOnly,   // central plot area only
    Monitor,    // monitor-focused panels, plot hidden
    RViz,       // scene viewport + displays panels
    RVizPlot,   // scene viewport + displays + plot area
};

LayoutMode  parse_layout_mode(const std::string& s);
const char* layout_mode_name(LayoutMode m);
bool        should_skip_debug_validation_for_ros_app(const char* no_validation_env,
                                                     const char* enable_validation_env);
bool        should_trim_vulkan_loader_environment_for_ros_app(const char* preserve_loader_env);

struct RosAppConfig
{
    std::string node_name = "spectra_ros";
    std::string node_ns   = "";

    // "topic" or "topic:field_path"
    std::vector<std::string> initial_topics;

    std::string bag_file;

    // Path to a .spectra-ros-session preset loaded at startup (before dock layout).
    std::string session_file;

    // Start empty instead of restoring the autosave (`--no-restore`).  A
    // `--session` file or `--topics` list also skips the autosave.
    bool no_restore{false};

    // Autosave file; empty = ros_autosave.session.json in the config directory.
    std::string autosave_file;

    LayoutMode layout = LayoutMode::Default;

    double time_window_s = 30.0;

    // Run the node on simulated time (/clock), as `--ros-args -p use_sim_time:=true`.
    bool use_sim_time{false};

    // Bag playback (used with --bag and bag_replay.launch.py).
    double bag_rate{1.0};
    bool   bag_loop{false};

    int subplot_rows = 1;
    int subplot_cols = 1;

    uint32_t window_width  = 1600;
    uint32_t window_height = 900;
};

RosAppConfig parse_args(int argc, char** argv, std::string& error_out);

// ---------------------------------------------------------------------------
// RosWorkspaceState — global selection context shared across all panels.
//
// Owned by RosAppShell and reset once per frame.  Panels read this struct
// to react to user selection changes without coupling to each other.
// ---------------------------------------------------------------------------

struct RosWorkspaceState
{
    // Currently selected topic / type / field.
    std::string selected_topic;
    std::string selected_type;
    std::string selected_field;   // fully-qualified field path within the topic

    // Index of the subplot slot that should receive new series (-1 = auto).
    int active_subplot_idx = -1;

    // Current TF fixed frame for scene-space displays.
    std::string fixed_frame;

    // Master clock — live wall time or bag playhead (Phase B temporal bus).
    RosTimeClock clock;

    // Per-frame event flags — set by shell actions, consumed during draw().
    bool selection_changed = false;   // topic or field changed this frame
    bool plot_requested    = false;   // user asked to add selected_field to plot

    // Select a topic; type is resolved by the shell via TopicDiscovery.
    // Marks selection_changed = true and resets selected_field.
    void select_topic(const std::string& topic, const std::string& type)
    {
        if (selected_topic == topic && selected_type == type)
            return;
        selected_topic    = topic;
        selected_type     = type;
        selected_field    = "";
        selection_changed = true;
    }

    void select_field(const std::string& field)
    {
        selected_field    = field;
        selection_changed = true;
    }

    void request_plot() { plot_requested = true; }

    void reset_events()
    {
        selection_changed = false;
        plot_requested    = false;
    }
};

// The plots a plot command (Clear, Fit, Live, Pause) acts on: the selected plot
// when it is valid, otherwise every plot. Plot indices are 0-based (slot - 1).
std::vector<int> target_plots(std::optional<int> selected, int plot_count);

// How far a paused plot lags the clock: now minus the plot's right edge, both
// in seconds on the X-axis scale. 0 while the plot is live.
double plot_seconds_behind(bool paused, double now_rel_s, double right_edge_s);

#ifdef SPECTRA_USE_IMGUI
// Whether a key press may run a ROS command. Shortcuts with a modifier and
// Escape always may; other single keys only while the Plot Area is focused and
// no text input is active.
bool ros_shortcut_allowed(const spectra::Shortcut& shortcut,
                          bool                     text_input_active,
                          bool                     plot_area_focused);

// One line of the in-app shortcut list.
struct RosShortcutRow
{
    std::string category;
    std::string label;
    std::string shortcut;
};

// Rows for every bound ROS command plus the command palette, sorted by
// category, then label.
std::vector<RosShortcutRow> ros_shortcut_rows(const spectra::CommandRegistry& registry,
                                              const spectra::ShortcutManager& shortcuts);
#endif

#ifdef SPECTRA_USE_IMGUI
class RosAppShell : public spectra::ui::shell::AppShell
#else
class RosAppShell
#endif
{
   public:
    explicit RosAppShell(const RosAppConfig& cfg);
    ~RosAppShell();

    RosAppShell(const RosAppShell&)            = delete;
    RosAppShell& operator=(const RosAppShell&) = delete;
    RosAppShell(RosAppShell&&)                 = delete;
    RosAppShell& operator=(RosAppShell&&)      = delete;

    // Optional: bind SubplotManager to the application's render figure.
    // Must be called before init().
    void             set_canvas_figure(spectra::Figure* fig) { canvas_figure_ = fig; }
    spectra::Figure* canvas_figure() const { return canvas_figure_; }

    // Stop live plot subscriptions before the canvas Figure is destroyed.
    void detach_canvas_figure();

    // Optional: bind to the Spectra LayoutManager so we can override canvas_rect
    // to match the Plot Area docked panel's position.
    void set_layout_manager(spectra::LayoutManager* lm);

#ifdef SPECTRA_USE_IMGUI
    void bind_imgui(spectra::ImGuiIntegration* imgui);
#endif

    bool panel_visible(const char* id) const;
    /// True when the Plot Area window drew its content this frame (not closed, collapsed or
    /// hidden behind another dock tab). Gates all figure rendering.
    bool plot_area_on_screen() const { return plot_area_on_screen_; }
    /// Window position of the pointer while it is over the visible Plot Area, with no panel, menu
    /// or dialog on top of it. Drives the hover tooltip.
    const std::optional<std::pair<double, double>>& plot_pointer() const { return plot_pointer_; }
    void                                            set_panel_visible(const char* id, bool v);

    bool init(int argc, char** argv);
    void shutdown();

    void request_shutdown() { shutdown_requested_.store(true, std::memory_order_relaxed); }
    bool shutdown_requested() const { return shutdown_requested_.load(std::memory_order_relaxed); }

    void poll();

    void draw();

    void draw_topic_list(bool* p_open = nullptr);
    void draw_topic_echo(bool* p_open = nullptr);
    void draw_topic_stats(bool* p_open = nullptr);
    void draw_plot_area(bool* p_open = nullptr);
    void draw_subplot_legend(int slot);
    // Right-click menu of one legend row (inside an open popup).  Sets
    // `restructured` when the series was removed or moved away.
    void draw_legend_row_menu(int                slot,
                              int                series_idx,
                              const SeriesEntry& entry,
                              const std::string& base_label,
                              bool&              restructured);
    void draw_expression_editor(bool* p_open = nullptr);

#ifdef SPECTRA_USE_IMGUI
    // Register the ROS commands in the window's registry and bind their
    // shortcuts. Both objects must outlive the shell, or call
    // unregister_commands() / forget_commands() before they go away.
    void register_commands(spectra::CommandRegistry& registry, spectra::ShortcutManager& shortcuts);
    void unregister_commands();
    // Drop the pointers without touching objects that are already destroyed.
    void forget_commands()
    {
        cmd_registry_ = nullptr;
        shortcut_mgr_ = nullptr;
    }
#endif
    void draw_bag_info(bool* p_open = nullptr);
    void draw_bag_playback(bool* p_open = nullptr);
    void draw_log_viewer(bool* p_open = nullptr);
    void draw_diagnostics(bool* p_open = nullptr);
    void draw_displays_panel(bool* p_open = nullptr);
    void draw_node_graph(bool* p_open = nullptr);
    void draw_scene_viewport(bool* p_open = nullptr);
    void draw_inspector_panel(bool* p_open = nullptr);
    void draw_tf_tree(bool* p_open = nullptr);
    void draw_param_editor(bool* p_open = nullptr);
    void draw_service_caller(bool* p_open = nullptr);

    std::string window_title() const;

    bool  nav_rail_visible() const;
    bool  nav_rail_expanded() const;
    float nav_rail_width() const;
    void  set_nav_rail_visible(bool v);
    void  set_nav_rail_expanded(bool v);
    void  set_nav_rail_width(float px);

    Ros2Bridge&          bridge() { return *bridge_; }
    TopicDiscovery&      discovery() { return *discovery_; }
    MessageIntrospector& introspector() { return *intr_; }
    RosPlotManager&      plot_manager() { return *plot_mgr_; }
    SubplotManager&      subplot_manager() { return *subplot_mgr_; }

    // Automation / QA accessors. These expose non-owning pointers to shell-managed
    // components so external harnesses can verify end-to-end state without duplicating
    // the shell wiring. Callers must handle nullptr before init() / after shutdown().
    TopicListPanel*      topic_list_panel() const { return topic_list_.get(); }
    TopicEchoPanel*      topic_echo_panel() const { return topic_echo_.get(); }
    TopicStatsOverlay*   topic_stats_panel() const { return topic_stats_.get(); }
    BagInfoPanel*        bag_info_panel() const { return bag_info_.get(); }
    BagPlayer*           bag_player() const { return bag_player_.get(); }
    RosLogViewer*        log_viewer() const { return log_viewer_.get(); }
    DiagnosticsPanel*    diagnostics_panel() const { return diag_panel_.get(); }
    DisplaysPanel*       displays_panel() const { return displays_panel_.get(); }
    NodeGraphPanel*      node_graph_panel() const { return node_graph_panel_.get(); }
    SceneViewport*       scene_viewport() const { return scene_viewport_.get(); }
    InspectorPanel*      inspector_panel() const { return inspector_panel_.get(); }
    TfTreePanel*         tf_tree_panel() const { return tf_tree_panel_.get(); }
    ParamEditorPanel*    param_editor_panel() const { return param_editor_.get(); }
    ServiceCaller*       service_caller() const { return service_caller_.get(); }
    ServiceCallerPanel*  service_caller_panel() const { return service_caller_panel_.get(); }
    RosScreenshotExport* screenshot_export() const { return screenshot_export_.get(); }

    // CSV / TSV export of the plots and live bag recording (commands ros.export.*,
    // ros.record.*).  export_csv(path, scope) writes to an explicit path.
    RosExportController* export_controller() const { return export_ctl_.get(); }

    const RosAppConfig& config() const { return cfg_; }

    uint64_t total_messages() const { return total_messages_.load(std::memory_order_relaxed); }

    int active_plot_count() const;

    // ------------------------------------------------------------------
    // Bags: every entry point (File menu, recent list, --bag / positional path,
    // drag-drop, session restore) goes through open_bag() and close_bag().
    // ------------------------------------------------------------------

    // Open `path` (bag directory, .mcap or .db3), replacing any open bag.
    // Existing plots are kept and nothing is auto-plotted.  With `switch_layout`
    // and no plots on screen, the Bag Review layout preset is applied.
    // Returns false (and shows an error toast) when the bag cannot be opened.
    bool open_bag(const std::string& path, bool switch_layout = true);

    // Leave bag mode: stops playback, closes the player and the info panel,
    // clears the plotted data, puts the clock, the time origin and the displays
    // back to live, and runs on_bag_closed().  The plots themselves stay.
    // No-op when no bag is open.
    void close_bag();

    // True while a bag is open and no plot is on screen (the "Pick fields to
    // plot" state).
    bool bag_needs_fields() const;

    // Bag plots show whole series.  open_bag() puts the plots into bag mode and
    // loads every plotted field from the bag on a worker thread; a field added
    // while the bag is open loads just that one.  poll() calls poll_bag_series()
    // once per frame; it applies the series the worker has finished.
    void poll_bag_series();

    // The series loader; null until the first bag is opened.
    BagSeriesLoader* bag_series_loader() const { return bag_loader_.get(); }

    // Move the bag playhead (seconds from the bag start, clamped to the bag).
    // No-op when no bag is open.
    void seek_bag(double sec);

    // Show the time of a log message: scrolls the plots there and, with a bag
    // open, moves the playhead.  Returns false (with a status message) when the
    // bag or the plots have nothing at that time.
    bool show_log_time(int64_t stamp_ns);

    // Move the playhead by `steps` keyboard steps (negative = back); one step is
    // 1 % of the visible span of the reference plot.  No-op when no bag is open.
    void step_bag(int steps);

    // Rebuild File > Recent Bags from the stored list.
    void sync_recent_bags_menu();

    bool add_topic_plot(const std::string& topic_field, const std::string& type_hint = "");
    void clear_plots();

    RosSession capture_session() const;
    void       apply_session(const RosSession& session);
    SaveResult save_session(const std::string& path);
    LoadResult load_session(const std::string& path);

    // Autosave: the file written on clean exit and when the plot layout changes.
    // It is separate from any session file the user loaded or saved.
    const std::string& autosave_path() const { return autosave_path_; }
    // Write the current state to the autosave file.  False when it cannot be written.
    bool write_autosave();
    // Frame hook: after AUTOSAVE_INTERVAL_S seconds, writes the autosave if the
    // state differs from what was last written.
    void autosave_tick(double dt_s);

    static constexpr double AUTOSAVE_INTERVAL_S = 5.0;

    // Import plots/expressions from another session; keeps current layout.
    LoadResult merge_session(const std::string& path);

    // ------------------------------------------------------------------
    // Named layout presets
    // ------------------------------------------------------------------

    enum class LayoutPreset : uint8_t
    {
        Default   = 0,   // Topic List + Echo + Subplots + Stats
        Debug     = 1,   // Topic List + Echo + Log Viewer
        Monitor   = 2,   // 4x1 subplots + Diagnostics + Stats
        BagReview = 3,   // Bag Playback + Subplots
        RViz      = 4,   // Scene viewport + displays + TF tools
        RVizPlot  = 5,   // Scene viewport + displays + plots
    };

    // Apply a preset: adjusts panel visibility and calls setup_layout_visibility().
    // Resets dock layout so it rebuilds for the new panel set.
    void apply_layout_preset(LayoutPreset preset);

    LayoutPreset current_preset() const { return current_preset_; }

    static const char* layout_preset_name(LayoutPreset p);

    RosSessionManager&       session_manager() { return *session_mgr_; }
    const RosSessionManager& session_manager() const { return *session_mgr_; }

    // topic_hint allows callers (e.g. BagInfoPanel) to supply the ROS type
    // directly when discovery may not have it yet.  Empty = auto-discover.
    void on_topic_selected(const std::string& topic, const std::string& type_hint = "");
    void on_topic_plot(const std::string& topic);

    // Read-only access to the shared workspace selection context.
    const RosWorkspaceState& workspace() const { return workspace_state_; }
    const std::vector<std::unique_ptr<DisplayPlugin>>& displays() const { return displays_; }
    const std::string& fixed_frame() const { return workspace_state_.fixed_frame; }
    void set_fixed_frame(const std::string& frame_id) { workspace_state_.fixed_frame = frame_id; }
    SceneManager&    scene_manager() { return scene_manager_; }
    SceneImageStore& scene_images() { return scene_images_; }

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
    void sync_layout_chrome();
    void subscribe_initial_topics();

    // A plot request whose message type is not known yet.
    struct PendingPlotRequest
    {
        std::string                      topic;
        std::string                      field_path;      // may be empty
        std::optional<SubscriptionEntry> session_entry;   // set for session restores
    };
    void queue_pending_plot(PendingPlotRequest request);
    void retry_pending_plots(const std::string& topic, const std::string& type_name);
    void draw_pending_plot_notes() const;
    void wire_panel_callbacks();
    void on_bag_opened(const std::string& path);
    void on_bag_closed();
    // Puts back the layout that was active before open_bag() switched to Bag
    // Review, unless the user has picked another layout since.
    void restore_layout_after_bag();

    // Bag mode of the plots (see SubplotManager::set_bag_mode()): live
    // subscriptions off, every plotted field queued on the loader.
    void begin_bag_plots();
    // Every (topic, field, time source) the time-series plots show.
    std::vector<BagSeriesRequest> plotted_bag_series() const;
    void                          queue_bag_series(std::vector<BagSeriesRequest> requests);

    // The X mapping of a plot's axes (invalid when the slot has no axes).
    PlotXAxis plot_x_axis(int slot) const;
    // The plot the keyboard steps measure the visible span on.
    int bag_reference_slot();
    // Move the playhead to the bag time under pixel column `px` of `slot`.
    void seek_bag_to_pixel(int slot, float px);
    // The playhead line on every bag time-series plot (Plot Area window).
    void draw_bag_playhead();
    // Ask for a bag with the native dialog (a file, or a bag folder) and open it.
    // Does nothing but toast when native dialogs are disabled.
    void        open_bag_with_dialog(bool folder = false);
    void        apply_subscription_entry(const SubscriptionEntry& entry);
    std::string plot_layout_signature() const;
    void        restore_startup_session();
    void        sync_playhead_to_panels(double playhead_sec);
    void        wire_bag_time_clock();
    void        handle_plot_request(const FieldDragPayload& payload, PlotTarget target);

    /// Toast explaining why add_plot() refused a drop into `slot`.
    void notify_plot_rejected(int slot);

    /// Show a transient toast; colour follows the severity.
    void set_status(std::string msg, float seconds, StatusSeverity severity = StatusSeverity::Info)
    {
        session_status_msg_      = std::move(msg);
        session_status_timer_    = seconds;
        session_status_severity_ = severity;
    }
    void           setup_layout_visibility();
    void           register_builtin_displays();
    void           seed_default_rviz_displays_if_needed();
    DisplayContext display_context();
    void           refresh_scene_displays(float dt);
    void           draw_display_auxiliary_windows();
    void           draw_ros_shell_popups();

    void draw_session_save_dialog();
    void draw_session_load_dialog();
    void draw_session_merge_dialog();
    void draw_recent_sessions_menu();   // inline submenu items for "Recent"
    void draw_layout_preset_menu();     // inline submenu items for "Layout"
    // Run a command from the window's registry (no-op before register_commands()).
    void run_command(const char* id);
    void reset_plot_display(int slot = -1);
    void restore_plot_autofit(int slot = -1);
    void remember_active_subplot(int slot);

    // Plot selection. A click inside a plot selects it, Esc or a click on the
    // empty Plot Area clears it; hover never changes it. Slots are 1-based.
    void             select_plot_slot(int slot);
    void             clear_plot_selection();
    void             prune_plot_selection();   // drops a selection whose plot is gone
    int              selected_slot();          // -1 when nothing is selected
    std::vector<int> target_slots();           // slots the plot commands act on
    std::string      target_label();           // "all plots" / "plot 2"
    bool             slot_scrollable(int slot) const;
    double           slot_seconds_behind(int slot) const;

    // Pause / live on the target plots. Pausing the selected plot leaves the
    // others scrolling; with no selection every plot pauses.
    void begin_plot_drag(int slot);
    void set_target_live(bool live);
    void toggle_target_live();
    void clear_target_data();
    void autofit_target();

    // Selection ring and a "PAUSED" chip on every paused plot (Plot Area window).
    void draw_plot_selection_overlay();

    // `pan_gesture`: a left-button drag of the plot; its Y change counts only when the pointer
    // travelled vertically (see plot_y_autofit_rule.hpp).
    void begin_manual_y_tracking(int slot, bool pan_gesture = false);
    void finish_manual_y_tracking(int slot);

    // Bridge ImGui mouse/scroll events to the core InputHandler.
    // Handles ROS2-specific live-mode time-window scroll zoom.
    void bridge_imgui_to_input_handler();

    // Find which subplot slot the mouse cursor is over (1-based, -1 if none).
    int hit_test_subplot_slot(float mx, float my, bool include_y_gutter = false) const;

    // Expressions (computed series).
    void        wire_expression_editor();
    std::string apply_expression(const ExpressionEditor::ApplyRequest& request);
    std::optional<VariableBindingRequest> resolve_expression_variable_binding(
        const std::string& variable) const;
    std::vector<ExpressionEditor::FieldEntry> build_expression_field_entries() const;
    void restore_expression_entries(const std::vector<ExpressionEntry>& entries);
    void retry_pending_expressions();

    std::string detect_topic_type(const std::string& topic) const;
    std::string default_numeric_field(const std::string& topic, const std::string& type_hint) const;

    // Topics that appeared or left since the last poll (app thread).
    void drain_pending_topic_events();

    // Rates in the Topic Monitor.  The hub reports every message of every topic that is
    // subscribed, whoever asked for it; update_topic_monitors() subscribes the topics on
    // screen that nobody uses otherwise.
    void           wire_topic_statistics();
    void           update_topic_monitors(double now_s);
    TopicRateState topic_rate_state(const std::string& topic, const std::string& type) const;

    // Subscribe the echoed topic only while its messages are on screen (app thread).
    void update_echo_subscription(double now_s);

    RosAppConfig cfg_;

    std::unique_ptr<Ros2Bridge>          bridge_;
    std::unique_ptr<TopicDiscovery>      discovery_;
    std::unique_ptr<MessageIntrospector> intr_;

    std::unique_ptr<RosPlotManager> plot_mgr_;
    std::unique_ptr<SubplotManager> subplot_mgr_;

    std::unique_ptr<TopicListPanel>     topic_list_;
    std::unique_ptr<TopicEchoPanel>     topic_echo_;
    std::unique_ptr<TopicStatsOverlay>  topic_stats_;
    std::unique_ptr<BagInfoPanel>       bag_info_;
    std::unique_ptr<BagPlayer>          bag_player_;
    std::unique_ptr<BagSeriesLoader>    bag_loader_;
    std::unique_ptr<BagDisplaySync>     bag_display_sync_;
    std::unique_ptr<BagPlaybackPanel>   bag_playback_panel_;
    std::unique_ptr<RosLogViewer>       log_viewer_;
    std::unique_ptr<LogViewerPanel>     log_viewer_panel_;
    std::unique_ptr<DiagnosticsPanel>   diag_panel_;
    std::unique_ptr<DisplaysPanel>      displays_panel_;
    std::unique_ptr<NodeGraphPanel>     node_graph_panel_;
    std::unique_ptr<SceneViewport>      scene_viewport_;
    std::unique_ptr<InspectorPanel>     inspector_panel_;
    std::unique_ptr<TfTreePanel>        tf_tree_panel_;
    std::unique_ptr<ParamEditorPanel>   param_editor_;
    std::unique_ptr<ServiceCaller>      service_caller_;
    std::unique_ptr<ServiceCallerPanel> service_caller_panel_;
    std::unique_ptr<ExpressionEditor>   expression_editor_;
    // Short names for expression variables: "$ax" -> (topic, field, type).
    std::unordered_map<std::string, VariableBindingRequest> expression_aliases_;
    // Expressions from a loaded session whose topic types were not known yet.
    std::vector<ExpressionEntry> pending_expression_entries_;
    // What the completion list was last built from (topics and open bag).
    std::string expression_entries_signature_;

    std::unique_ptr<FieldDragDrop> drag_drop_;

    std::unique_ptr<RosScreenshotExport> screenshot_export_;
    std::unique_ptr<RosExportController> export_ctl_ = std::make_unique<RosExportController>();
    bool                                 show_record_dialog_ = false;

    std::unique_ptr<RosSessionManager> session_mgr_;
    std::string                        autosave_path_;
    bool                               autosave_enabled_{false};   // set by init()
    double                             autosave_elapsed_s_{0.0};
    std::string                        autosave_signature_;
    std::unordered_set<std::string>    favorite_topics_;
    bool                               show_session_save_dialog_  = false;
    bool                               show_session_load_dialog_  = false;
    bool                               show_session_merge_dialog_ = false;
    std::string                        session_save_path_buf_;
    std::string                        session_status_msg_;
    float                              session_status_timer_{0.0f};
    StatusSeverity                     session_status_severity_{StatusSeverity::Info};
    bool                               layout_unsaved_{false};
    bool                               layout_change_tracking_enabled_{false};
    int                                layout_settle_frames_{0};

    std::atomic<bool> shutdown_requested_{false};

    // Plot requests waiting for discovery (app thread only).
    std::vector<PendingPlotRequest> pending_plot_requests_;

    // MRU topics for quick-plot in empty states.
    std::vector<std::string> recent_topics_;
    static constexpr size_t  MAX_RECENT_TOPICS = 8;

    std::optional<std::pair<double, double>> plot_pointer_;

    bool  plot_area_on_screen_   = false;
    bool  plot_area_was_visible_ = true;   // tracks previous frame for close detection
    bool  plot_theme_applied_    = false;
    float nav_rail_width_        = 220.0f;

#ifdef SPECTRA_USE_IMGUI
    std::unordered_map<std::string, bool> pending_panel_visibility_;
    spectra::ImGuiIntegration*            imgui_ = nullptr;
#endif

    // Optional external render figure for subplot manager integration.
    spectra::Figure* canvas_figure_ = nullptr;

    std::mutex                              pending_topic_events_mutex_;
    std::vector<std::pair<TopicInfo, bool>> pending_topic_events_;   // (topic, added)

    // Subscriptions that only measure the rate of a topic on screen (app thread).
    TopicMonitorPolicy                             monitor_policy_;
    std::unordered_map<std::string, TopicConsumer> topic_monitors_;
    double                                         echo_last_shown_s_{-1.0};

    std::atomic<uint64_t> total_messages_{0};

    // Centralised selection context — reset each frame in draw().
    RosWorkspaceState workspace_state_;

    DisplayRegistry                             display_registry_;
    SceneManager                                scene_manager_;
    SceneImageStore                             scene_images_;
    MeshLibrary                                 scene_meshes_;
    std::vector<std::unique_ptr<DisplayPlugin>> displays_;
    std::unordered_map<DisplayPlugin*, bool>    display_activation_state_;

    int next_replace_slot_ = 1;

    // Core input handler — replaces reimplemented pan/zoom/scroll handlers.
    InputHandler input_handler_;

    // Tracks previous ImGui mouse button state for edge detection.
    bool prev_mouse_left_  = false;
    bool prev_mouse_right_ = false;

    // The selected plot (0-based index, see target_plots()); nullopt = all plots.
    std::optional<int> selected_plot_;

    // Text being typed into a legend row's Rename field.
    std::array<char, 128> legend_rename_buf_{};

    // The current left-button gesture: where it began and whether it has become
    // a drag. A press that never moves is a click and selects.
    float press_x_             = 0.0f;
    float press_y_             = 0.0f;
    int   press_slot_          = -1;
    bool  press_on_background_ = false;
    bool  press_is_drag_       = false;
    int   playhead_scrub_slot_ = -1;      // the press grabbed this plot's playhead line
    bool  plot_chip_hovered_   = false;   // the mouse is over a "PAUSED" chip
    float plot_canvas_top_     = 0.0f;
    float plot_canvas_bottom_  = 0.0f;

    // Track drag-start Y limits so manual zoom/pan disables live auto-fit only
    // when the user actually changed Y.
    int                 tracked_manual_y_slot_ = -1;
    spectra::AxisLimits tracked_manual_y_limits_{};
    bool                tracked_manual_y_valid_   = false;
    bool                tracked_manual_y_pan_     = false;   // a pan gesture, not a Y-axis drag
    float               tracked_manual_y_press_y_ = 0.0f;    // pointer y when the gesture began
    bool                tracked_manual_y_moved_   = false;   // the pointer travelled vertically

    // Plot slot layout, measured while the slots are drawn (see plot_slot_layout.hpp): the
    // tallest slot header seen last frame, which every header is padded to.
    float plot_header_target_h_ = 0.0f;

    // Active layout preset.
    LayoutPreset current_preset_ = LayoutPreset::Default;
    // Layout that was active when open_bag() switched to Bag Review.
    std::optional<LayoutPreset> layout_before_bag_;

    // For per-frame dt in poll()
    double last_poll_time_s_ = 0.0;

    // Layout persistence: cached ini updated each frame via WantSaveIniSettings;
    // pending ini is applied before the next DockSpace() call after a load.
    std::string cached_imgui_ini_;
    std::string pending_imgui_ini_;

#ifdef SPECTRA_USE_IMGUI
    spectra::ui::shell::CanvasHost* ros_canvas_host_ = nullptr;

    spectra::CommandRegistry* cmd_registry_           = nullptr;   // window-owned
    spectra::ShortcutManager* shortcut_mgr_           = nullptr;   // window-owned
    bool                      plot_area_focused_      = false;
    bool                      open_about_popup_       = false;
    bool                      open_shortcuts_popup_   = false;
    bool                      open_fixed_frame_popup_ = false;
#endif
};

}   // namespace spectra::adapters::ros2
