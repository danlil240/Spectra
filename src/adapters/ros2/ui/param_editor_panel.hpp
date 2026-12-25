#pragma once

// ParamEditorPanel — ROS2 parameter editor panel (F3).
//
// Discovers parameters on a selected ROS2 node via standard rcl_interfaces
// service calls (ListParameters, DescribeParameters, GetParameters,
// SetParameters).  Renders an ImGui panel with per-type widgets:
//
//   bool        → checkbox
//   int64       → drag (S64) bounded by range hints
//   double      → drag (double) bounded by range hints
//   string      → input_text
//   byte_array  → hex display (read-only)
//   int_array / double_array / string_array / bool_array → compact lists
//
// Modes:
//   Live-edit   — sends SetParameters once, when an edit ends (drag released,
//                 Enter pressed, box ticked)
//   Apply-mode  — stages changes locally; "Apply" button sends all at once
//
// Undo:
//   Ctrl+Z in the panel or the "Undo" button takes back what one edit, one
//   Apply or one preset wrote, the last one first.
//
// YAML presets:
//   Save current node's parameters to a YAML file; plan_preset() compares a
//   file with the current node, apply_preset() writes the values that differ.
//   Format is ROS2-compatible param YAML:
//     <node_name>:
//       ros__parameters:
//         <param>: <value>
//
// Thread-safety:
//   set_node() / refresh() may be called from any thread.
//   draw() must be called from the ImGui render thread only.
//   Internal state is protected by mutex_; draw() works on copies of the entries.
//   Service calls run on two worker threads (reads and writes) and never hold
//   mutex_.  Each request carries its node: a write goes to the node it was made
//   for, and an answer is used only while that node is still the target.
//
// Non-ImGui build:
//   All draw*() methods compile to no-ops when SPECTRA_USE_IMGUI is not
//   defined.  All logic methods (set_node, refresh, param accessors) remain
//   available for testing.
//
// Typical usage:
//   ParamEditorPanel panel(bridge.node());
//   panel.set_target_node("/my_node");
//   panel.refresh();      // fetch parameters
//   // In render loop:
//   panel.draw();         // renders ImGui window

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>
#include <rcl_interfaces/msg/parameter.hpp>
#include <rcl_interfaces/msg/parameter_descriptor.hpp>
#include <rcl_interfaces/msg/parameter_type.hpp>
#include <rcl_interfaces/msg/parameter_value.hpp>
#include <rcl_interfaces/srv/describe_parameters.hpp>
#include <rcl_interfaces/srv/get_parameters.hpp>
#include <rcl_interfaces/srv/list_parameters.hpp>
#include <rcl_interfaces/srv/set_parameters.hpp>

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// ParamType — mirrors rcl_interfaces ParameterType for our model layer
// ---------------------------------------------------------------------------

enum class ParamType : uint8_t
{
    NotSet       = 0,
    Bool         = 1,
    Integer      = 2,
    Double       = 3,
    String       = 4,
    ByteArray    = 5,
    BoolArray    = 6,
    IntegerArray = 7,
    DoubleArray  = 8,
    StringArray  = 9,
};

// Human-readable name for a ParamType.
const char* param_type_name(ParamType t);

// ---------------------------------------------------------------------------
// ParamValue — discriminated union (no std::variant to keep C++17/20 compat)
// ---------------------------------------------------------------------------

struct ParamValue
{
    ParamType type{ParamType::NotSet};

    // Scalar fields
    bool        bool_val{false};
    int64_t     int_val{0};
    double      double_val{0.0};
    std::string string_val;

    // Array fields
    std::vector<uint8_t>     byte_array;
    std::vector<bool>        bool_array;
    std::vector<int64_t>     int_array;
    std::vector<double>      double_array;
    std::vector<std::string> string_array;

    // Construct from rcl_interfaces ParameterValue
    static ParamValue from_msg(const rcl_interfaces::msg::ParameterValue& msg);

    // Convert to rcl_interfaces ParameterValue
    rcl_interfaces::msg::ParameterValue to_msg() const;

    // Human-readable value string (truncated for arrays / long strings).
    std::string to_display_string(size_t max_len = 64) const;

    // Equality check (used to detect staged changes vs current).
    bool operator==(const ParamValue& o) const;
    bool operator!=(const ParamValue& o) const { return !(*this == o); }
};

// ---------------------------------------------------------------------------
// ParamDescriptor — range hints + read-only flag
// ---------------------------------------------------------------------------

struct ParamDescriptor
{
    std::string description;
    bool        read_only{false};
    bool        dynamic_typing{false};

    // Range hints for numeric types (all zero = no constraint)
    double float_range_min{0.0};
    double float_range_max{0.0};
    double float_range_step{0.0};

    int64_t integer_range_min{0};
    int64_t integer_range_max{0};
    int64_t integer_range_step{0};

    bool has_float_range() const { return float_range_min != 0.0 || float_range_max != 0.0; }
    bool has_integer_range() const { return integer_range_min != 0 || integer_range_max != 0; }

    // Construct from rcl_interfaces ParameterDescriptor
    static ParamDescriptor from_msg(const rcl_interfaces::msg::ParameterDescriptor& msg);
};

// The value of a slider that the mouse took to `to`: a step of the range, as the node
// refuses what lies between, or without steps a round number.  `from` was the value
// before; a press that did not move keeps it.
double  slid_value(const ParamDescriptor& desc, double from, double to);
int64_t slid_value(const ParamDescriptor& desc, int64_t to);

// ---------------------------------------------------------------------------
// ParamEntry — one parameter as known to the editor
// ---------------------------------------------------------------------------

struct ParamEntry
{
    std::string     name;
    ParamType       type{ParamType::NotSet};
    ParamValue      current;     // last fetched value from node
    ParamValue      staged;      // edited-but-not-yet-applied value (apply mode)
    ParamValue      requested;   // what the node has once the queued writes are done
    ParamDescriptor descriptor;

    bool        staged_dirty{false};   // staged != current
    bool        set_error{false};      // last SetParameters call rejected this param
    std::string set_error_reason;      // reason string from rcl_interfaces
};

// ---------------------------------------------------------------------------
// UndoBatch — what one edit, Apply or preset wrote
// ---------------------------------------------------------------------------

struct UndoBatch
{
    struct Write
    {
        std::string param_name;
        ParamValue  before;
        ParamValue  after;
    };

    uint64_t           id{0};
    std::string        node_name;
    std::vector<Write> writes;   // those the node took
};

// ---------------------------------------------------------------------------
// ParamSetResult — outcome of a SetParameters call
// ---------------------------------------------------------------------------

struct ParamSetResult
{
    bool        ok{false};
    std::string reason;   // on failure: reason from rcl_interfaces
};

// ---------------------------------------------------------------------------
// PresetEntry — one saved YAML preset
// ---------------------------------------------------------------------------

struct PresetEntry
{
    std::string name;        // display name
    std::string node_name;   // target node at save time
    std::string yaml_path;   // absolute file path

    bool valid() const { return !name.empty() && !yaml_path.empty(); }
};

// What applying a preset file to a node would do.
struct PresetPlan
{
    std::string                                     file_path;
    std::string                                     node_name;     // the node to write to
    std::string                                     source_node;   // the node the file was made for
    std::vector<std::pair<std::string, ParamValue>> values;        // values that differ, by name
    size_t                                          unchanged{0};
    std::vector<std::string>                        skipped;   // "name: why it is not applied"
};

// ---------------------------------------------------------------------------
// ParamEditorPanel
// ---------------------------------------------------------------------------

class ParamEditorPanel
{
   public:
    // Construct with the shared node used for service calls.
    explicit ParamEditorPanel(rclcpp::Node::SharedPtr node);
    ~ParamEditorPanel();

    // Non-copyable, non-movable (owns service clients).
    ParamEditorPanel(const ParamEditorPanel&)            = delete;
    ParamEditorPanel& operator=(const ParamEditorPanel&) = delete;
    ParamEditorPanel(ParamEditorPanel&&)                 = delete;
    ParamEditorPanel& operator=(ParamEditorPanel&&)      = delete;

    // ---------- wiring / configuration -----------------------------------

    // Set the fully-qualified node name to edit (e.g. "/my_ns/my_node").
    // Clears cached parameters and re-creates service clients.
    // Thread-safe.
    void        set_target_node(const std::string& node_name);
    std::string target_node() const;

    // Gives the names of the nodes to choose from; called when the list is opened.
    using NodeListFn = std::function<std::vector<std::string>()>;
    void set_node_list(NodeListFn fn) { node_list_ = std::move(fn); }

    // Window title shown in ImGui title bar.
    void        set_title(const std::string& t);
    std::string title() const;

    // Live-edit mode: if true, every widget change calls SetParameters
    // immediately.  If false (apply mode), changes are staged until Apply.
    void set_live_edit(bool live);
    bool live_edit() const;
    // Called when the user switches it.
    void set_on_live_edit(std::function<void(bool)> cb) { live_edit_cb_ = std::move(cb); }

    // ---------- lifecycle ------------------------------------------------

    // Fetch parameters from the current target node (async — fires
    // on_refresh_done when complete).  May be called from any thread.  Does
    // nothing while this node is being read already.
    void refresh();

    // A widget changed `name` to `value`.  The value is staged; when the edit has
    // ended (`finished`) live-edit mode writes it to the node, once.
    void edit_param(const std::string& name, const ParamValue& value, bool finished);

    // Discard all staged edits (apply mode only).
    void discard_staged();

    // Apply all staged edits (sends SetParameters for dirty params).
    // Live-edit: no-op (changes are sent immediately).
    // Returns true if all SetParameters calls succeeded.
    bool apply_staged();

    // Takes back what the last edit, Apply or preset wrote to the target node; called
    // again, the one before it.  Returns false if there is nothing to undo.
    bool undo_last();
    bool can_undo() const;
    // What undo_last() would do, one line per parameter: "gain: 2.5 -> 1".
    std::string undo_description() const;

    // The panel has the keyboard: Ctrl+Z belongs to it, not to the plots.
    bool has_focus() const;

    // ---------- accessors (thread-safe, snapshot) -----------------------

    // List of known parameter names (after last refresh).
    std::vector<std::string> param_names() const;

    // Snapshot of a single parameter entry ("" name if not found).
    ParamEntry param_entry(const std::string& name) const;

    // True once the first successful refresh has completed.
    bool is_loaded() const;

    // True if a refresh is currently in progress.
    bool is_refreshing() const;

    // Name of the last error (empty if no error).
    std::string last_error() const;
    void        clear_error();

    // Number of staged-dirty parameters (apply mode).
    size_t staged_count() const;

    // ---------- YAML preset API ------------------------------------------

    // Save the current parameter values to a YAML file.
    // Returns true on success; on failure last_error() says why.
    bool save_preset(const std::string& display_name, const std::string& file_path);

    // Read a YAML file and compare it with the parameters of the target node:
    // values are converted to the types the node uses; what does not fit is
    // listed in `out.skipped`.  Writes nothing.  Returns false when the file cannot
    // be used at all (see `error`).
    bool plan_preset(const std::string& file_path, PresetPlan& out, std::string& error) const;

    // Queue the values of a plan for the node it was made for.
    void apply_preset(const PresetPlan& plan);

    // In-memory preset list (not persisted — session only).
    void                            add_preset(PresetEntry e);
    void                            remove_preset(size_t idx);
    const std::vector<PresetEntry>& presets() const;

    // ---------- callbacks ------------------------------------------------

    // Called (from any thread) when a refresh completes.
    using RefreshDoneCallback = std::function<void(bool success)>;
    void set_on_refresh_done(RefreshDoneCallback cb);

    // Called (from the render thread) when a parameter is set.
    using ParamSetCallback =
        std::function<void(const std::string& param, const ParamValue& value, bool success)>;
    void set_on_param_set(ParamSetCallback cb);

    // ---------- ImGui rendering ------------------------------------------

    // Draw the panel as a dockable ImGui window.
    void draw(bool* p_open = nullptr);

    // ---------- helpers (public for testing) -----------------------------

    // Parse a ROS2-compatible YAML string into a name→value map: the section of
    // `node_name`, else the first one.  Nested maps become dotted names, block and
    // flow lists of scalars are read.  Returns false if there is no parameter;
    // populates error_out on failure.  `skipped` gets what was not understood
    // ("name: why") and `source_node` the name of the section used.
    //
    // Unquoted scalars keep their text in string_val (lists: string_array) beside
    // the guessed type, so that convert_value() can still make them a string.
    static bool parse_yaml(const std::string&                           yaml_text,
                           const std::string&                           node_name,
                           std::unordered_map<std::string, ParamValue>& out,
                           std::string&                                 error_out,
                           std::vector<std::string>*                    skipped     = nullptr,
                           std::string*                                 source_node = nullptr);

    // Convert a value read by parse_yaml() to the type a node uses.  Returns false
    // when that would change its meaning.
    static bool convert_value(ParamValue& value, ParamType type);

    // An array as the text to edit, "[1, 2, 3]", and back.  Returns false when `text`
    // is not a list of that type.
    static std::string array_text(const ParamValue& value);
    static bool        parse_array(const std::string& text, ParamType type, ParamValue& out);

    // Serialise a name→value map to ROS2-compatible YAML text.
    static std::string serialize_yaml(const std::string&                                 node_name,
                                      const std::unordered_map<std::string, ParamValue>& params);

    // Convert rcl_interfaces ParameterType integer to ParamType.
    static ParamType from_rcl_type(uint8_t rcl_type);

   private:
    struct NodeClients;   // the service clients of one node

    // The clients of `node_name`, made on first use (worker threads only).
    std::shared_ptr<NodeClients> clients_for(const std::string& node_name);

    // Reads parameters when refresh() asks for it.
    void refresh_worker_func();

    // Read all parameters of `node_name`.  Gives up when `cancelled` says so.
    bool fetch_params(const std::string&           node_name,
                      const std::function<bool()>& cancelled,
                      std::vector<ParamEntry>&     out,
                      std::string&                 error);

    // Queue a write for the worker thread (non-blocking).
    void queue_set_param(const std::string& node_name,
                         const std::string& param_name,
                         const ParamValue&  value,
                         uint64_t           batch);

    // Background worker that drains set_queue_.
    void set_worker_func();

    // Write one parameter and update the model (worker thread; up to 7 s).
    // `reached` is false when the node did not answer at all.
    ParamSetResult set_param_internal(const std::string& node_name,
                                      const std::string& param_name,
                                      const ParamValue&  value,
                                      uint64_t           batch,
                                      bool&              reached);

    // Show `value` as staged and queue its write to `node_name`.  Writes of the same
    // `batch` are undone together; NOT_UNDOABLE: this write is itself an undo.
    static constexpr uint64_t NOT_UNDOABLE = 0;
    void                      request_set(const std::string& node_name,
                                          const std::string& param_name,
                                          const ParamValue&  value,
                                          uint64_t           batch);

    // The newest batch of the target node, or null.  Call with mutex_ held.
    const UndoBatch* newest_batch() const;

    // Show a failed write at its parameter, or in the banner when that node is no
    // longer the target.
    void report_set_failure(const std::string& node_name,
                            const std::string& param_name,
                            const ParamValue&  value,
                            const std::string& reason);

    // ImGui helpers (compiled only with SPECTRA_USE_IMGUI)
    void draw_toolbar();
    void draw_param_table();
    // The rows get a copy of the entry; the widgets return whether its staged
    // value changed and whether the edit has ended.
    enum class Edit
    {
        None,
        Changing,
        Finished,
    };
    void draw_param_row(ParamEntry& entry);
    Edit draw_bool_widget(ParamEntry& entry);
    Edit draw_int_widget(ParamEntry& entry);
    Edit draw_double_widget(ParamEntry& entry);
    Edit draw_string_widget(ParamEntry& entry);
    Edit draw_array_widget(ParamEntry& entry);
    void draw_node_choice();
    void drop_abandoned_edit();
    void draw_preset_popup();
    void draw_preset_confirmation();
    void draw_error_banner();

    // ---------- data (all protected by mutex_ unless noted) ---------------

    mutable std::mutex mutex_;

    rclcpp::Node::SharedPtr node_;

    std::string target_node_;
    std::string title_{"Parameter Editor"};
    bool        live_edit_{false};

    // Parameter model
    std::vector<std::string>                    param_names_;   // ordered
    std::unordered_map<std::string, ParamEntry> param_map_;
    std::string editing_;   // the parameter whose widget is being dragged

    // State flags
    std::atomic<bool> loaded_{false};
    std::atomic<bool> refreshing_{false};

    std::string last_error_;

    static constexpr size_t MAX_UNDO = 100;
    std::vector<UndoBatch>  undo_batches_;   // oldest first, of all nodes
    std::atomic<uint64_t>   next_batch_{NOT_UNDOABLE + 1};

    // Preset list
    std::vector<PresetEntry> presets_;

    // Callbacks
    RefreshDoneCallback refresh_done_cb_;
    ParamSetCallback    param_set_cb_;

    std::function<void(bool)> live_edit_cb_;

    // ---------- workers ---------------------------------------------------

    std::atomic<bool> stop_workers_{false};

    std::mutex                   clients_mutex_;
    std::shared_ptr<NodeClients> clients_;   // of the node used last

    // Reads.  A new target makes the answer for the old one unwanted.
    std::atomic<uint64_t>   target_generation_{0};
    bool                    refresh_requested_{false};   // guarded by mutex_
    std::condition_variable refresh_cv_;
    std::thread             refresh_thread_;

    // Writes (separate lock domain).
    struct PendingSetOp
    {
        std::string node;
        std::string name;
        ParamValue  value;
        uint64_t    batch{NOT_UNDOABLE};
    };

    std::mutex               set_queue_mutex_;
    std::condition_variable  set_cv_;
    std::deque<PendingSetOp> set_queue_;   // pending operations
    std::thread              set_worker_;

    // ImGui transient state (render thread only — no lock needed)
    NodeListFn               node_list_;
    std::vector<std::string> node_names_;               // of the open list
    char                     node_filter_buf_[256]{};   // node name typed into the list
    std::string              array_name_;               // the array whose text is being edited
    std::string              array_text_;               // that text
    bool                     array_invalid_{false};     // the text is not a list of the type
    char                     search_buf_[128]{};        // search/filter text
    char                     preset_name_buf_[128]{};   // save-preset name box
    char                     preset_path_buf_[512]{};   // save-preset path box
    bool                     show_preset_popup_{false};
    bool                     show_preset_confirmation_{false};
    PresetPlan               preset_plan_;   // waits for the user's confirmation
    bool                     show_read_only_{true};
    int                      sort_mode_{0};      // 0=name, 1=type, 2=none
    int                      focus_frame_{-2};   // the last frame in which the panel had the focus
};

}   // namespace spectra::adapters::ros2
