#pragma once

// TopicListPanel — ImGui topic monitor panel for the ROS2 adapter.
//
// Displays a tree of ROS2 topics grouped by namespace with live Hz and
// bandwidth columns.  Integrates with Spectra's ImGui docking system as a
// standard dockable window.
//
// Features:
//   - Tree view: topics grouped by namespace (collapsible)
//   - Columns: Name, Type, Hz, Pubs, Subs, BW
//   - Live Hz / BW computed over a rolling 1-second window
//   - Search / filter bar (filters by topic name substring)
//   - Expandable field tree built from the message type's schema (table rows
//     and compact cards); no message has to arrive first
//   - Status dot: green (active, seen msg in last 2 s), gray (stale/no msg),
//     hollow (not measured)
//   - notify_message() must be called by the subscriber layer each time a
//     message arrives on a topic so that Hz/BW statistics are maintained
//   - take_shown_topics() tells which rows are on screen, so that only those
//     have to be subscribed; a topic that is not measured says so instead of
//     showing a rate of zero
//
// Thread-safety:
//   notify_message() is safe to call from the ROS2 executor thread.
//   draw() must be called from the ImGui render thread only.
//   All shared state is protected by an internal mutex.
//
// Typical usage:
//   TopicListPanel panel;
//   panel.set_topic_discovery(&discovery);   // wire to TopicDiscovery
//
//   // In ROS2 executor callback:
//   panel.notify_message(topic_name, msg_size_bytes);
//
//   // In ImGui render loop:
//   panel.draw();

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "message_introspector.hpp"
#include "topic_discovery.hpp"
#include "topic_monitor_policy.hpp"
#include "ui/field_drag_drop.hpp"
#include "ui/topic_table_columns.hpp"

namespace spectra::adapters::ros2
{

// Forward declarations.
class TopicEchoPanel;
struct EchoMessage;
struct EchoFieldValue;

// ---------------------------------------------------------------------------
// TopicStats — rolling Hz/BW statistics for one topic
// ---------------------------------------------------------------------------

struct TopicStats
{
    // Ring of arrival timestamps (nanoseconds since epoch, rolling 1 s window)
    std::deque<int64_t> timestamps;
    // Ring of message sizes (bytes) — same indices as timestamps
    std::deque<size_t> sizes;

    // Last computed values (updated a few times a second by prune_and_compute())
    double hz{0.0};              // messages per second (raw)
    double displayed_hz{0.0};    // smoothed Hz shown in the UI
    double bandwidth_bps{0.0};   // bytes per second

    // True if a message arrived within a grace period (adaptive to frequency)
    bool active{false};

    // Timestamp of the most recently received message (ns)
    int64_t last_msg_ns{0};
    size_t  last_size{0};

    // Time between the last two messages; 0 when the messages before the last one were not
    // counted, as `gap` says of the next one.
    int64_t last_interval_ns{0};
    bool    gap{false};

    int64_t last_compute_ns{0};

    // Cumulative counters
    uint64_t total_messages{0};
    uint64_t total_bytes{0};

    // Rolling Hz history for sparkline rendering (sampled once per second,
    // newest at back, capped at HZ_HISTORY_LEN entries).
    static constexpr size_t HZ_HISTORY_LEN = 30;
    std::deque<float>       hz_history;

    // Wall-clock ns of the last time hz_history was sampled.
    int64_t last_hz_sample_ns{0};

    // Push a new arrival and drop entries older than window_ns, so the deques
    // stay bounded even when nothing is drawn.
    // Called from executor thread (lock held by caller).
    void push(int64_t now_ns, size_t bytes, int64_t window_ns = 1'000'000'000LL);

    // Remove events older than window_ns, recompute hz/bw/active.
    // Called from render thread (lock held by caller).
    void prune_and_compute(int64_t now_ns, int64_t window_ns = 1'000'000'000LL);
};

// ---------------------------------------------------------------------------
// TopicListPanel
// ---------------------------------------------------------------------------

class TopicListPanel
{
   public:
    enum class TopicCategoryFilter
    {
        All,
        Numeric,
        Images,
        Tf,
        Diagnostics,
        Active,
        HighHz,
    };

    struct ColumnVisibility
    {
        bool show_type{true};
        bool show_hz{true};
        bool show_pubs{true};
        bool show_subs{true};
        bool show_bw{true};
        bool show_age{true};
    };

    TopicListPanel();
    ~TopicListPanel();

    TopicListPanel(const TopicListPanel&)            = delete;
    TopicListPanel& operator=(const TopicListPanel&) = delete;
    TopicListPanel(TopicListPanel&&)                 = delete;
    TopicListPanel& operator=(TopicListPanel&&)      = delete;

    // ---------- wiring -------------------------------------------------------

    // Wire to a TopicDiscovery instance.  The pointer must outlive this panel.
    // If nullptr, the panel renders with whatever topics were manually set.
    void            set_topic_discovery(TopicDiscovery* disc);
    TopicDiscovery* topic_discovery() const { return disc_; }

    // ---------- statistics injection -----------------------------------------

    // Notify the panel that a message arrived on `topic_name` with the given
    // serialised byte length.  Thread-safe — safe to call from executor thread.
    void notify_message(const std::string& topic_name, size_t bytes);

    // ---------- measured topics (render thread) ------------------------------

    // The topics whose rate the last draw() needed: the rows on screen, top to bottom, and
    // with a filter that depends on the rate (Active, High Hz) every other topic it has to
    // judge.  Empty when the panel was not drawn since the last call.
    std::vector<MonitoredTopic> take_shown_topics() { return std::exchange(shown_topics_, {}); }

    // Tells whether messages of a topic are being counted.  Without it every topic is taken
    // as measured.
    using RateStateCallback = std::function<TopicRateState(const TopicInfo& info)>;
    void set_rate_state_callback(RateStateCallback cb) { rate_state_cb_ = std::move(cb); }

    // The user asks to measure a topic of a large type, or to stop.
    using MeasureCallback = std::function<void(const std::string& topic_name, bool measure)>;
    void set_measure_callback(MeasureCallback cb) { measure_cb_ = std::move(cb); }

    // Text of a rate cell: "-" while not measured, "0" when measured and silent.
    static std::string rate_text(TopicRateState state, double hz);

    // Text of a Pubs or Subs cell: without the app's own endpoints, "..." while not known.
    static std::string endpoint_text(const TopicInfo& info, int total, int local);

    // Warning about a topic that has more than one type ("" else).
    static std::string type_conflict_text(const TopicInfo& info);

    // "310 topics", or "12 of 310 topics" when a filter hides some.
    static std::string count_text(size_t listed, size_t all);

    // What to do when no other node is found.
    static std::string no_nodes_text(std::optional<size_t> domain);

    // Why a topic is not measured ("" when it is).
    static const char* rate_state_reason(TopicRateState state);

    // ---------- ImGui rendering ----------------------------------------------

    // Render the panel into the current ImGui context.
    // Call once per frame from the render thread.
    // `p_open` — if non-null, a close button is shown; set to false to close.
    void draw(bool* p_open = nullptr);

    // Bring the panel to the front and focus the search box on the next draw().
    void focus_search() { focus_search_ = true; }

    // ---------- accessors (render-thread only) --------------------------------

    // Currently selected topic name ("" if none).
    const std::string& selected_topic() const { return selected_topic_; }

    // Callback fired when the user selects a topic (single-click).
    using SelectCallback = std::function<void(const std::string& topic_name)>;
    void set_select_callback(SelectCallback cb) { select_cb_ = std::move(cb); }

    // Callback fired when the user double-clicks a topic (plot request).
    using PlotCallback = std::function<void(const std::string& topic_name)>;
    void set_plot_callback(PlotCallback cb) { plot_cb_ = std::move(cb); }

    using FavoriteQueryCallback  = std::function<bool(const std::string& topic_name)>;
    using FavoriteToggleCallback = std::function<void(const std::string& topic_name)>;
    void set_favorite_callbacks(FavoriteQueryCallback  is_favorite,
                                FavoriteToggleCallback toggle_favorite)
    {
        is_favorite_cb_     = std::move(is_favorite);
        toggle_favorite_cb_ = std::move(toggle_favorite);
    }

    // Fired when user double-clicks a numeric field (topic, field_path, type).
    using FieldPlotCallback = std::function<
        void(const std::string& topic, const std::string& field, const std::string& type)>;
    void set_field_plot_callback(FieldPlotCallback cb) { field_plot_cb_ = std::move(cb); }

    // ---------- drag-and-drop (C3) -------------------------------------------

    // Wire a FieldDragDrop controller so that topic rows become drag sources
    // (dragging a whole topic with empty field_path) and get right-click menus.
    // Pass nullptr to disable.
    void           set_drag_drop(FieldDragDrop* dd) { drag_drop_ = dd; }
    FieldDragDrop* drag_drop() const { return drag_drop_; }

    // ---------- field tree (rqt-style expand) --------------------------------

    // Wire to an echo panel.  An expanded topic shows its field tree; for the echoed topic
    // the echo panel supplies the last value of each field once a message arrived.
    // The pointer must outlive this panel.  Pass nullptr to show types only.
    void            set_echo_panel(TopicEchoPanel* ep) { echo_panel_ = ep; }
    TopicEchoPanel* echo_panel() const { return echo_panel_; }

    // Makes the source of the values of an expanded topic that the echo panel does not
    // show; null when there is none (its last values are greyed then).  A new factory drops
    // the sources made before.
    using EchoFactory = std::function<std::unique_ptr<TopicEchoPanel>(const std::string& topic)>;
    void set_echo_factory(EchoFactory factory);

    // Drops the sources of topics that are no longer on screen.  Call it every frame, also
    // when the panel is hidden; `now_s` is monotonic.
    void   release_unused_echoes(double now_s);
    size_t inline_echo_count() const { return inline_echoes_.size(); }

    // The echo that has the values of a topic now, made on first use; may be null.
    TopicEchoPanel* echo_for(const std::string& topic_name, const std::string& type_name);

    // Expanded field-tree state for render-thread use and tests.
    bool   is_topic_expanded(const std::string& topic_name) const;
    size_t expanded_topic_count() const { return expanded_echo_topics_.size(); }
    void   set_topic_expanded(const std::string& topic_name, bool expanded);

    // ---------- configuration ------------------------------------------------

    // Window title (default: "ROS2 Topics").
    void               set_title(const std::string& title) { title_ = title; }
    const std::string& title() const { return title_; }

    // Stale threshold: topic is considered stale if no message received in
    // this many milliseconds (default 2000 ms).
    void set_stale_threshold_ms(int ms) { stale_threshold_ms_ = ms; }
    int  stale_threshold_ms() const { return stale_threshold_ms_; }

    // Hz/BW rolling window (default 1000 ms).
    void set_stats_window_ms(int ms)
    {
        std::lock_guard<std::mutex> lk(stats_mutex_);   // read by notify_message()
        stats_window_ms_ = ms;
    }
    int stats_window_ms() const { return stats_window_ms_; }

    // If true, topics are grouped into namespace nodes (default true).
    void set_group_by_namespace(bool v) { group_by_namespace_ = v; }
    bool group_by_namespace() const { return group_by_namespace_; }

    void             set_column_visibility(const ColumnVisibility& visibility);
    ColumnVisibility column_visibility() const;

    // ---------- testing helpers (no ImGui dependency) ------------------------

    // Force-set the known topic list (bypasses TopicDiscovery).
    // Primarily used in unit tests.
    void set_topics(const std::vector<TopicInfo>& topics);

    // Takes the live topics of a discovery refresh; draw() calls it.  Statistics
    // of topics that are gone are dropped.
    void update_live_topics(std::vector<TopicInfo> fresh);

    // The listed topics: the live ones, then those of the open bag.
    std::vector<TopicInfo> topics() const;

    // Topics of the open bag, listed after the live ones (a name in both is
    // listed once).  Empty when no bag is open.  `hz`: the mean rates of the
    // recording by topic name, which the list shows for them.
    void set_bag_topics(const std::vector<TopicInfo>&           topics,
                        std::unordered_map<std::string, double> hz = {});

    // Return a snapshot of all stats maps (for testing).
    struct StatsSnapshot
    {
        double   hz;
        double   bandwidth_bps;
        bool     active;
        uint64_t total_messages;
    };
    StatsSnapshot stats_for(const std::string& topic_name) const;

    // Number of topics currently tracked (with or without discovery).
    size_t topic_count() const;

    // True when nothing but the app's own node is on the ROS network, as far as known.
    bool only_own_topics() const;

    // Number of topics that match the current filter string.
    size_t filtered_topic_count() const;

    // Namespaces and topics the tree view lists under the current filter, as
    // full names in draw order, with every namespace node expanded.
    std::vector<std::string> visible_tree_entries();

    // Leaf field paths of the topic's message type, in schema order.  Empty if
    // the topic is unknown or its type cannot be introspected.
    std::vector<std::string> field_leaves(const std::string& topic_name);

    // Text of the error row shown instead of the field tree ("" if none).
    std::string field_tree_error(const std::string& topic_name);

    // Number of message types whose schema has been requested so far.
    size_t schema_build_count() const { return type_schemas_.size(); }

    // Current filter string.
    const std::string& filter() const { return filter_str_; }

    // Set filter programmatically (for testing).
    void set_filter(const std::string& f);

    TopicCategoryFilter category_filter() const { return category_filter_; }
    void                set_category_filter(TopicCategoryFilter filter);

   private:
    // ---------- tree structure -----------------------------------------------

    // One node in the namespace tree.  Topics are indices into topics_, sorted by name.
    struct NamespaceNode
    {
        std::string              ns;         // full namespace prefix
        std::string              label;      // last segment (for display)
        std::vector<size_t>      topics;     // leaf topics under this ns
        std::vector<size_t>      rows;       // those the filter lets through
        std::vector<std::string> children;   // child namespace prefixes, sorted

        // True if this node or a descendant has a topic passing the filter.
        bool visible_in_subtree{false};
    };

    // What a row shows of a topic's statistics.
    struct RowStats
    {
        double            displayed_hz{0.0};
        double            bandwidth_bps{0.0};
        bool              active{false};
        int64_t           age_ns{-1};   // of the last message; -1: none
        std::deque<float> hz_history;
    };

    // Lower-case texts the filters look at.
    struct SearchKey
    {
        std::string name;
        std::string type;    // the first one
        std::string types;   // all of them
    };

    // ---------- internal helpers ---------------------------------------------

    // Refresh what is kept beside topics_.  Called whenever topics_ changes; the tree only
    // when the names do.
    void           index_topics();
    void           rebuild_tree();
    NamespaceNode& namespace_node(const std::string& ns);

    // Fill row_stats_ from stats_map_; `compute` also moves the averaging window on.
    void update_rates(bool compute);

    // Refresh the lists of rows that pass the filter if they are out of date.
    // Caller holds topics_mutex_.
    void update_rows();
    bool update_subtree_rows(NamespaceNode& node, const std::vector<char>& listed);

    // Split a topic name into its namespace prefix and leaf name.
    // e.g. "/robot/arm/joint_states" → ("/robot/arm", "joint_states")
    static std::pair<std::string, std::string> split_namespace(const std::string& topic_name);

    void append_visible_entries(const std::string& ns, std::vector<std::string>& out) const;

    // Render one namespace group node (recursive).
    void draw_namespace_node(const std::string& ns, int depth);

    // Render one topic row (columns already pushed); `index` into topics_.
    void draw_topic_row(size_t index);

    // Render one topic in the adaptive compact list layout.
    void draw_topic_card(size_t index);

    // Render rows with `draw_one`, only those on screen.  `height` is the height of a row,
    // kept from frame to frame (0: not known yet).
    void draw_visible(const std::vector<size_t>& rows,
                      float&                     height,
                      void (TopicListPanel::*draw_one)(size_t));

    // Render a compact card list for narrow side-panel widths.
    void draw_compact_topic_list(float height);

    TopicRateState rate_state(const TopicInfo& info) const;

    // Record the row just drawn (the last ImGui item) if it is on screen.
    void note_row_shown(const TopicInfo& info);

    // Add the topics a rate filter hides only because they are not measured yet.
    void note_rate_filter_candidates();

    // Entry of a row's context menu that measures a large topic or stops doing so.
    void                  set_filter_changed();
    std::optional<size_t> domain_id() const;
    void                  draw_measure_menu_item(const TopicInfo& info, TopicRateState state);

    // Tell the discovery whose counts to read first.
    void report_shown_topics();

    // "Active: 3 / 12" under the list, with the number of topics that are measured.
    void draw_footer();

    // For the topic at `index` in topics_.
    bool passes_topic_filter(size_t index) const;
    bool matches_text_filter(size_t index) const;
    bool is_favorite(const std::string& topic_name) const;

    // Schema of a message type, built on first use and cached (render thread).
    // Returns nullptr if the type cannot be introspected.
    const MessageSchema* schema_for_type(const std::string& type_name);

    // First type of a listed topic ("" if the topic is unknown or untyped).
    std::string topic_type(const std::string& topic_name) const;

    static std::string schema_error_text(const std::string& type_name);

    // Render the field tree of an expanded topic.
    void draw_field_tree(const std::string& topic_name, const std::string& type_name);

    // Render one schema field and, for nested messages, its children.
    // `values` maps field paths to the last received values.
    void draw_schema_field(const std::string&                                            topic_name,
                           const std::string&                                            type_name,
                           const FieldDescriptor&                                        field,
                           const std::unordered_map<std::string, const EchoFieldValue*>& values);

    // Format Hz as a compact string ("12.3", "—" if 0).
    static std::string format_hz(double hz);

    // Format bytes/sec as compact string ("1.2 KB/s", "—" if 0).
    static std::string format_bw(double bps);

    static std::string format_age(int64_t age_ns);

    // Returns now in nanoseconds (wall clock).
    static int64_t now_ns();

    // ---------- data ---------------------------------------------------------

    TopicDiscovery* disc_{nullptr};
    uint64_t        seen_generation_{UINT64_MAX};   // render-thread only

    mutable std::mutex                          stats_mutex_;
    std::unordered_map<std::string, TopicStats> stats_map_;   // topic → stats

    mutable std::mutex                      topics_mutex_;
    std::vector<TopicInfo>                  topics_;        // live_topics_ followed by bag_topics_
    std::vector<TopicInfo>                  live_topics_;   // snapshot from last discovery refresh
    std::vector<TopicInfo>                  bag_topics_;    // topics of the open bag
    std::unordered_map<std::string, double> bag_hz_;        // and their recorded rates

    // Beside topics_, entry by entry (render-thread only).
    std::vector<SearchKey>                  search_keys_;
    std::vector<RowStats>                   row_stats_;
    std::unordered_map<std::string, size_t> topic_index_;   // name → index
    std::vector<size_t>                     by_name_;       // indices sorted by name
    int64_t                                 last_rates_ns_{0};
    int64_t                                 last_report_ns_{0};
    size_t                                  measured_count_{0};
    size_t                                  active_count_{0};

    // The rows that pass the filter, sorted by name.
    bool                rows_dirty_{true};
    bool                scroll_to_top_{false};   // the filter changed
    std::vector<size_t> favorite_rows_;
    std::vector<size_t> flat_rows_;   // all but the favorites
    std::vector<size_t> root_rows_;   // those of root_topics_

    // Height of a table row and of a card, for the current font and layout.
    float row_height_{0.0f};
    float card_height_{0.0f};
    float row_font_size_{0.0f};
    bool  row_actions_{false};

    // Namespace tree (render-thread only — rebuilt under topics_mutex_).
    std::unordered_map<std::string, NamespaceNode> ns_tree_;
    std::vector<std::string>                       root_namespaces_;   // top-level ns prefixes
    std::vector<size_t>                            root_topics_;       // topics at "/" level

    // UI state (render-thread only).
    std::string         selected_topic_;
    char                filter_buf_[256]{};
    bool                focus_search_{false};
    std::string         filter_str_;
    std::string         filter_key_;   // filter_str_ in lower case
    TopicCategoryFilter category_filter_{TopicCategoryFilter::All};
    bool                group_by_namespace_{true};
    int                 stale_threshold_ms_{2000};
    int                 stats_window_ms_{1000};
    std::string         title_{"ROS2 Topics"};

    // Column visibility (render-thread only).
    bool col_show_type_{true};
    bool col_show_hz_{true};
    bool col_show_pubs_{false};
    bool col_show_subs_{false};
    bool col_show_bw_{false};
    bool col_show_age_{true};

    // The columns actually drawn this frame: the ones switched on that fit the panel width.
    TopicColumnPlan col_plan_{};

    // Rows on screen in the last draw().
    std::vector<MonitoredTopic> shown_topics_;

    // Callbacks.
    RateStateCallback      rate_state_cb_;
    MeasureCallback        measure_cb_;
    SelectCallback         select_cb_;
    PlotCallback           plot_cb_;
    FieldPlotCallback      field_plot_cb_;
    FavoriteQueryCallback  is_favorite_cb_;
    FavoriteToggleCallback toggle_favorite_cb_;

    // Drag-and-drop controller (optional, not owned).
    FieldDragDrop* drag_drop_{nullptr};

    // Field tree schemas by type name (render-thread only).  A null entry marks
    // a type that cannot be introspected, so it is not retried every frame.
    MessageIntrospector                                                   introspector_;
    std::unordered_map<std::string, std::shared_ptr<const MessageSchema>> type_schemas_;

    // Inline echo state (render-thread only).
    TopicEchoPanel*                                               echo_panel_{nullptr};
    std::unordered_set<std::string>                               expanded_echo_topics_;
    std::unordered_map<std::string, std::unique_ptr<EchoMessage>> cached_echo_msgs_;
    bool                                                          values_are_old_{false};

    struct InlineEcho
    {
        std::unique_ptr<TopicEchoPanel> panel;
        double                          last_shown_s{-1.0};
    };
    EchoFactory                                 echo_factory_;
    std::unordered_map<std::string, InlineEcho> inline_echoes_;
};

}   // namespace spectra::adapters::ros2
