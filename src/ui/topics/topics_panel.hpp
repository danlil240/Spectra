// topics_panel.hpp — Spectra Topics discovery panel.
//
// A dockable ImGui panel that lists every topic currently known to the
// daemon's TopicRegistry. Users can:
//   - See live Hz, sample count and publisher-online status per topic
//   - Drag a topic row onto a figure (drop target supplied elsewhere)
//   - Click a "Plot" button to subscribe the active figure / axes 0
//   - Choose how much of the newest data topic plots show, and pause them
//
// The panel is transport-agnostic: it never talks to IPC directly.  Wiring is
// done through three small callback hooks:
//   - request_list:        called when the panel wants a fresh snapshot
//   - request_subscribe:   called when the user commits a subscription
// And one push setter:
//   - set_topics(...):     called by the transport layer with the latest list
//
// In multi-process mode the agent (src/agent/main.cpp) provides the
// callbacks and sends/handles the corresponding IPC messages.

#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "../../ipc/message.hpp"
#include "core/value_limits.hpp"
#include "topic_window.hpp"

namespace spectra
{
class TimelineEditor;
}

namespace spectra::ui::topics
{

// ImGui drag-and-drop payload type id used by topic rows.
inline constexpr const char* TOPIC_DRAG_TYPE = "SPECTRA_TOPIC";

// Lightweight, fixed-size payload safely passed through ImGui drag/drop.
struct TopicDragPayload
{
    // Topic name (null-terminated, truncated at 127 bytes).
    char     name[128];
    uint32_t kind;   // matches ipc::TopicKind
};

// A subscription request emitted by the panel UI.
struct SubscribeRequest
{
    std::string topic_name;
    uint64_t    figure_id    = 0;
    uint32_t    axes_index   = 0;
    uint32_t    series_index = 0xFFFFFFFFu;   // auto-create
    float       live_window  = 0.0f;          // seconds of x to show; 0 = all data
};

// A plugin / host data source listed in the panel's "Data sources" section.
// Its points are published as topics "<name>/<series label>" while running.
struct DataSourceRow
{
    std::string name;
    bool        running = false;
    bool        faulted = false;
};

// The UDP bridge, listed first in the "Data sources" section.
struct BridgeRow
{
    std::string address;      // "udp://127.0.0.1:9870 -> udp/*"
    std::string status;       // what arrived
    std::string last_error;   // of the last datagram that could not be read
    bool        problem = false;
};

class TopicsPanel
{
   public:
    using ListRequestFn      = std::function<void()>;
    using SubscribeRequestFn = std::function<void(const SubscribeRequest&)>;
    using DestroyFn          = std::function<void()>;
    using DataSourceListFn   = std::function<std::vector<DataSourceRow>()>;
    using DataSourceToggleFn = std::function<void(const std::string& name, bool start)>;
    using BridgeFn           = std::function<std::optional<BridgeRow>()>;
    using LevelFn            = std::function<LimitLevel(const std::string& topic)>;

    TopicsPanel() = default;
    ~TopicsPanel();
    TopicsPanel(const TopicsPanel&)            = delete;
    TopicsPanel& operator=(const TopicsPanel&) = delete;

    // ─── Wiring ──────────────────────────────────────────────────────────

    void set_list_request_callback(ListRequestFn cb) { list_cb_ = std::move(cb); }
    // `at_once`: the curve is in the plot when `cb` returns, not some time later.
    void set_subscribe_request_callback(SubscribeRequestFn cb, bool at_once = false)
    {
        subscribe_cb_ = std::move(cb);
        at_once_      = subscribe_cb_ && at_once;
    }

    // Data sources (in-process apps): `list` is called while drawing to fill
    // the "Data sources" section, `toggle` when the user presses Start/Stop.
    // Both run on the drawing (UI) thread.  Pass empty functions to unwire.
    void set_data_source_callbacks(DataSourceListFn list, DataSourceToggleFn toggle)
    {
        data_source_list_cb_   = std::move(list);
        data_source_toggle_cb_ = std::move(toggle);
    }
    bool has_data_source_callbacks() const { return static_cast<bool>(data_source_list_cb_); }

    // The app's UDP bridge; nothing when it does not run.  Called while drawing.
    void set_bridge_callback(BridgeFn cb) { bridge_cb_ = std::move(cb); }

    // Where a topic is against the limits set on its series: marks its row.  Called
    // while drawing.
    void set_level_callback(LevelFn cb) { level_cb_ = std::move(cb); }

    // The clock of the figures that a frame callback fills (may be null).
    void set_timeline(TimelineEditor* timeline) { timeline_ = timeline; }

    // Start / stop a data source as the Start/Stop button does.  Returns
    // false if no toggle callback is wired.
    bool submit_data_source_toggle(const std::string& name, bool start);

    // Invoked once from the destructor, on the thread that destroys the panel.
    // Lets a transport that keeps a reference to this panel (e.g. the inproc
    // topic server) unwire itself before the panel's memory is released.
    void set_destroy_callback(DestroyFn cb) { destroy_cb_ = std::move(cb); }

    // Called by the transport layer with the freshest topic list; the panel
    // keeps it sorted by name.  Safe to call from any thread.
    void set_topics(std::vector<ipc::TopicInfoEntry> topics);

    // Names of the topics in the latest list.  Safe to call from any thread.
    std::vector<std::string> topic_names() const;

    // Copy of the latest topic list.  Safe to call from any thread.
    std::vector<ipc::TopicInfoEntry> topics() const;

    // Ask the transport for a fresh list (at most once a second unless
    // `force`), as the open panel does.  Lets other views (the Data sidebar)
    // keep the list current while this panel is hidden.  UI thread.
    void request_list(bool force = false);

    // True once a second while the panel is open: it lists what arrives, also in
    // a window that has nothing else to draw.  UI thread.
    bool take_redraw();

    // Rows of the "Data sources" section (empty if not wired).  UI thread.
    std::vector<DataSourceRow> data_sources() const
    {
        return data_source_list_cb_ ? data_source_list_cb_() : std::vector<DataSourceRow>{};
    }

    // ─── UI state ────────────────────────────────────────────────────────

    bool is_visible() const { return visible_; }
    void set_visible(bool v) { visible_ = v; }

    // Set the figure id that "Subscribe" buttons should target.  Typically
    // wired to the per-window active figure id, updated each frame.
    void     set_target_figure_id(uint64_t id) { target_figure_id_ = id; }
    uint64_t target_figure_id() const { return target_figure_id_; }

    // True iff a subscribe callback has been wired (used to gate UI affordances
    // such as the canvas drop target when the IPC layer isn't available).
    bool has_subscribe_callback() const { return static_cast<bool>(subscribe_cb_); }
    bool subscribes_at_once() const { return at_once_; }

    // ─── Time window ─────────────────────────────────────────────────────

    // Window the next topic plots open with (seconds of x; 0 = all data).
    float window() const { return window_; }

    // Use @p seconds for the next topic plots, and at once for the topic plots
    // of @p figure (may be null), as the "Window" list does.
    void choose_window(float seconds, Figure* figure);

    // ─── Render ──────────────────────────────────────────────────────────

    // Draw the panel.  No-op when SPECTRA_USE_IMGUI is not defined.
    // @p figure is the one on screen, whose time window the panel shows and
    // changes; null when there is none.
    // Returns true if the user committed a subscribe action this frame.
    bool draw(Figure* figure = nullptr);

    // ─── Drop-target helpers (for callers integrating drop zones) ───────

    // Build a drag payload from a topic info entry.
    static TopicDragPayload make_payload(const ipc::TopicInfoEntry& t);

    // Issue a subscribe action programmatically (used by drop handlers).
    // Returns false if no subscribe callback is wired.
    bool submit_subscribe(const std::string& topic_name, uint64_t figure_id, uint32_t axes_index);

   private:
    TimelineEditor*                  timeline_ = nullptr;
    mutable std::mutex               mutex_;
    std::vector<ipc::TopicInfoEntry> topics_;
    bool                             visible_          = false;
    uint64_t                         target_figure_id_ = 0;
    uint64_t                         last_list_req_ms_ = 0;
    uint64_t                         last_redraw_ms_   = 0;
    char                             filter_buf_[64]   = {};
    float                            window_           = DEFAULT_WINDOW_SECONDS;

    ListRequestFn      list_cb_;
    SubscribeRequestFn subscribe_cb_;
    bool               at_once_ = false;
    DestroyFn          destroy_cb_;
    DataSourceListFn   data_source_list_cb_;
    DataSourceToggleFn data_source_toggle_cb_;
    BridgeFn           bridge_cb_;
    LevelFn            level_cb_;

    void draw_data_sources();
    void draw_time_window(Figure* figure);
};

}   // namespace spectra::ui::topics
