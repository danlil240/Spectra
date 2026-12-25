#pragma once

// RosSession — save/load of spectra-ros session state (G3).
//
// A "session" captures everything needed to reconstruct the user's current
// workspace when spectra-ros is next launched:
//
//   - Active subscriptions (plots):
//       topic, field_path, message type, subplot slot, time-window
//   - Expression plots (ExpressionPlot entries):
//       expression string, variable→topic/field bindings, label
//   - ExpressionEngine presets (saved expressions)
//   - Global time window (seconds)
//   - Layout mode ("default" / "plot-only" / "monitor")
//   - Subplot grid dimensions (rows × cols), link-X, bag path
//   - Per-series style (colour, width, visibility, label) and per-plot manual Y limits
//   - Panel visibility flags
//   - CLI node_name / node_ns
//
// Format: UTF-8 JSON with extension `.spectra-ros-session`.
// Version field allows future forward-compatibility checks.
//
// Autosave:
//   The add-on writes ros_autosave.session.json (config dir) for windows started
//   as spectra-ros and restores it at the next start.  It never writes to a
//   loaded session file.
//
// Thread-safety:
//   All RosSessionManager methods must be called from the render thread.
//   No internal locking.

#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "axis_mode.hpp"
#include "ros_time_source.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Session format version
// ---------------------------------------------------------------------------

// Version 3 adds grid-independent plot state: per-series style, per-plot manual
// Y limits, link-X and the bag path.  Version 1 and 2 files still load, with
// defaults for the new fields.  The per-series scale, offset and line style are
// optional keys of the same block, so version-3 files without them load as before.
inline constexpr int SESSION_FORMAT_VERSION = 3;

// ---------------------------------------------------------------------------
// SeriesStyleEntry — user-chosen look of one series
// ---------------------------------------------------------------------------

struct SeriesStyleEntry
{
    // Only an explicit colour is saved; an auto-coloured series keeps following
    // the theme's palette.
    bool                  has_color{false};
    std::array<double, 4> color{{0.0, 0.0, 0.0, 1.0}};

    // Line width in pixels; 0 = keep the default.
    double width{0.0};

    bool visible{true};

    // Legend label without the scale / offset suffix; empty = keep the default.
    std::string label;

    // Y presented as raw * scale + offset.  Files without these keys load as
    // the identity (1, 0).
    double scale{1.0};
    double offset{0.0};

    // "solid", "dashed", "dotted", "dashdot", "dashdotdot" or "none"; empty or
    // unknown = keep the default.
    std::string line_style;
};

// ---------------------------------------------------------------------------
// SubscriptionEntry — one active plot
// ---------------------------------------------------------------------------

struct SubscriptionEntry
{
    // ROS2 topic and field to subscribe.
    std::string topic;
    std::string field_path;

    // Optional: cached message type (e.g. "std_msgs/msg/Float64").
    // Empty = auto-detect on restore.
    std::string type_name;

    // 0 = a plot of its own (no subplot grid)
    // >0 = 1-based slot of the grid
    int subplot_slot{0};

    // On the right y axis of that plot (Axes::twinx()).
    bool right_axis{false};

    // Per-plot scroll/time-window override (seconds).
    // 0 = inherit from global time_window_s.
    double time_window_s{0.0};

    // Whether auto-scroll is paused for this plot.
    bool scroll_paused{false};

    // Which clock places this plot's samples on the X axis.  Sessions written
    // before this field existed load as Receive.
    TimeSource time_source{TimeSource::Receive};

    // Slot-level axis behavior and optional custom-axis field selections.
    AxisMode    axis_mode{AxisMode::TimeSeries};
    std::string x_field_path;
    std::string y_field_path;

    // Look of this series.
    SeriesStyleEntry style;

    // Manual Y limits of the plot (slot) this series is in.  Repeated on every
    // entry of the slot so the limits survive a plot that is restored late.
    // y_manual == false means Y autoscales.
    bool   y_manual{false};
    double y_min{0.0};
    double y_max{1.0};
};

// ---------------------------------------------------------------------------
// ExpressionEntry — one expression plot (ExpressionPlot / C5)
// ---------------------------------------------------------------------------

struct ExpressionEntry
{
    // The compiled expression string (e.g. "sqrt($a.x^2 + $a.y^2)").
    std::string expression;

    // Human-readable label for the series.  If empty, expression is used.
    std::string label;

    // Variable bindings: variable name → "topic:field_path"
    // (e.g. "$imu.linear_acceleration.x" → "/imu:linear_acceleration.x")
    struct VarBinding
    {
        std::string variable;   // "$imu.linear_acceleration.x"
        std::string topic;
        std::string field_path;
        std::string type_name;   // optional; empty = look it up on restore
    };
    std::vector<VarBinding> bindings;

    // 0 = a plot of its own; >0 = 1-based slot of the grid.
    int subplot_slot{0};

    // On the right y axis of that plot.
    bool right_axis{false};

    // Which clock places the input samples, and the look of the series.
    TimeSource       time_source{TimeSource::Receive};
    SeriesStyleEntry style;
};

// ---------------------------------------------------------------------------
// ExpressionPresetEntry — a saved expression preset (not necessarily active)
// ---------------------------------------------------------------------------

struct ExpressionPresetEntry
{
    std::string              name;
    std::string              expression;
    std::vector<std::string> variables;
};

// ---------------------------------------------------------------------------
// DisplaySessionEntry — one visualization display instance
// ---------------------------------------------------------------------------

struct DisplaySessionEntry
{
    std::string type_id;
    std::string topic;
    bool        enabled{true};
    std::string config_blob;
};

// ---------------------------------------------------------------------------
// SceneCameraPose — persisted viewport camera state
// ---------------------------------------------------------------------------

struct SceneCameraPose
{
    double                azimuth{45.0};
    double                elevation{30.0};
    double                distance{5.0};
    std::array<double, 3> target{{0.0, 0.0, 0.0}};
    std::string           projection{"perspective"};
    double                fov{45.0};
};

// ---------------------------------------------------------------------------
// PanelVisibility — panel registry visibility keyed by panel id
// ---------------------------------------------------------------------------

struct PanelVisibility
{
    // Registry panel ids (e.g. "ros.topic_list") → visible.
    std::map<std::string, bool> by_id;

    // Nav rail is layout chrome, not a registered panel.
    bool nav_rail = false;

    bool visible(std::string_view panel_id, bool default_val = false) const;
    void set_visible(std::string_view panel_id, bool v);
};

// Map legacy session JSON keys to panel registry ids (e.g. "topic_list" → "ros.topic_list").
std::string panel_legacy_key_to_id(std::string_view legacy_key);

// Default visibility for ROS panels when a session omits panel flags.
PanelVisibility default_panel_visibility();

struct TopicMonitorState
{
    bool show_type{true};
    bool show_hz{true};
    bool show_pubs{true};
    bool show_subs{true};
    bool show_bw{true};
    bool show_age{true};
    bool show_hidden{false};   // topics, not a column
};

// ---------------------------------------------------------------------------
// RosSession — the full in-memory session data model
// ---------------------------------------------------------------------------

struct RosSession
{
    // Format version — always SESSION_FORMAT_VERSION when writing.
    int version{SESSION_FORMAT_VERSION};

    // ROS2 identity saved with the session (informational; not re-applied).
    std::string node_name;
    std::string node_ns;

    // Layout mode string: "default" / "plot-only" / "monitor" / "rviz" / "rviz-plot".
    std::string layout{"default"};

    // Subplot grid.
    int subplot_rows{1};
    int subplot_cols{1};

    // Global auto-scroll time window (seconds).
    double time_window_s{30.0};

    // Global prune-history settings.
    bool   pruning_enabled{true};
    double prune_buffer_s{20.0};

    // Time-series plots share one X axis (the "Link X axes" toggle).
    bool link_x{true};

    // Bag open when the session was captured; empty = none.
    std::string bag_path;

    // Active subscriptions.
    std::vector<SubscriptionEntry> subscriptions;

    // Active expression plots.
    std::vector<ExpressionEntry> expressions;

    // Saved expression presets (from ExpressionEngine).
    std::vector<ExpressionPresetEntry> expression_presets;

    // Active display plugins for the scene viewport.
    std::vector<DisplaySessionEntry> displays;

    // Current TF fixed frame for scene-space displays.
    std::string fixed_frame;

    // Current scene viewport camera.
    SceneCameraPose camera_pose;

    // Scene viewport background color.
    std::array<double, 4> scene_background_color{{0.08, 0.09, 0.12, 1.0}};

    // Panel visibility.
    PanelVisibility panels;

    // Topic Monitor column visibility.
    TopicMonitorState topic_monitor;

    // Spectra-ROS nav rail state.
    bool   nav_rail_expanded{false};
    double nav_rail_width{220.0};

    // ISO-8601 UTC timestamp written at save time (informational).
    std::string saved_at;

    // Optional user-visible description / notes.
    std::string description;

    // ImGui docking layout snapshot (from ImGui::SaveIniSettingsToMemory).
    // Empty on sessions created before layout persistence was supported.
    // When non-empty, applied via LoadIniSettingsFromMemory on session restore.
    std::string imgui_ini_data;
};

// ---------------------------------------------------------------------------
// RosSessionManager — session text, favorite topics and paths
// ---------------------------------------------------------------------------

class RosSessionManager
{
   public:
    // ------------------------------------------------------------------
    // Construction
    // ------------------------------------------------------------------

    RosSessionManager();
    ~RosSessionManager() = default;

    // Non-copyable, non-movable.
    RosSessionManager(const RosSessionManager&)            = delete;
    RosSessionManager& operator=(const RosSessionManager&) = delete;
    RosSessionManager(RosSessionManager&&)                 = delete;
    RosSessionManager& operator=(RosSessionManager&&)      = delete;

    // ------------------------------------------------------------------
    // Favorite topics
    // ------------------------------------------------------------------

    // Load/save favorite topic names from ~/.config/spectra/ros_favorites.json.
    std::vector<std::string> load_favorites();
    bool                     save_favorites(const std::vector<std::string>& topics);

    // Whether the user switched Live-edit on in the Parameter Editor, in
    // <config dir>/ros_param_editor.json.  Not part of a session: one that somebody else
    // saved must not write to a robot.
    bool load_param_live_edit();
    bool save_param_live_edit(bool on);

    // ------------------------------------------------------------------
    // Paths
    // ------------------------------------------------------------------

    // Default favorite topics path: ~/.config/spectra/ros_favorites.json
    static std::string default_favorites_path();

    static std::string default_param_editor_path();

    // Autosave file: <config dir>/ros_autosave.session.json
    static std::string default_autosave_path();

    // ------------------------------------------------------------------
    // JSON helpers (public for testing)
    // ------------------------------------------------------------------

    // Serialize a RosSession to a JSON string (pretty-printed).
    static std::string serialize(const RosSession& session);

    // Deserialize a RosSession from a JSON string.
    // Returns false and sets error_out on failure.
    static bool deserialize(const std::string& text,
                            RosSession&        session_out,
                            std::string&       error_out);

    // Parse a string value from a flat JSON object for a given key.
    // Returns empty string if key not found.
    static std::string json_get_string(const std::string& json, const std::string& key);

    // Parse an int value from a flat JSON object.
    // Returns default_val if key not found or not parseable.
    static int json_get_int(const std::string& json, const std::string& key, int default_val = 0);

    // Parse a double value from a flat JSON object.
    static double json_get_double(const std::string& json,
                                  const std::string& key,
                                  double             default_val = 0.0);

    // Parse a bool value from a flat JSON object.
    static bool json_get_bool(const std::string& json,
                              const std::string& key,
                              bool               default_val = false);

   private:
    // ------------------------------------------------------------------
    // Helpers
    // ------------------------------------------------------------------

    // Create all parent directories for `path`.
    // Returns true on success (or if they already exist).
    static bool ensure_directory(const std::string& path);

    // Write `content` to `path` atomically (write to temp, rename).
    static bool write_file(const std::string& path, const std::string& content);

    // Read entire file into string. Returns false on error.
    static bool read_file(const std::string& path, std::string& content_out);

    // Read the nested structs of a version 1 file.
    static SubscriptionEntry     deserialize_subscription(const std::string& json);
    static ExpressionEntry       deserialize_expression(const std::string& json);
    static ExpressionPresetEntry deserialize_preset(const std::string& json);
    static DisplaySessionEntry   deserialize_display(const std::string& json);
    static PanelVisibility       deserialize_panels(const std::string& json);

    // Extract a JSON array body (the content between the first '[' and last ']').
    // Returns empty string if not found.
    static std::string extract_array(const std::string& json, const std::string& key);

    // Split a JSON array body into individual object strings (balanced-brace).
    static std::vector<std::string> split_objects(const std::string& array_body);
};

}   // namespace spectra::adapters::ros2
