#pragma once

// TopicEchoPanel — ImGui live message echo panel for the ROS2 adapter.
//
// Displays the most recent messages received on a selected topic as an
// expandable field tree.  Mirrors `ros2 topic echo` in a dockable ImGui
// window.
//
// Features:
//   - Reads any topic selected from the topic list panel, through the shared
//     subscription of a TopicSubscriptionHub when there is one
//   - Expandable field tree showing every field in the message schema
//   - Numeric fields: value displayed inline
//   - String fields: value displayed inline (cut at 128 chars; Copy has all of it)
//   - Array fields: shown as "[N items]" with expandable sub-tree
//   - Keeps a ring buffer of the last 100 received messages
//   - Pause / Resume / Clear controls
//   - Message index and ROS2 timestamp shown per-message header
//
// Thread-safety:
//   Messages arrive on the hub thread (or the executor thread, without a hub);
//   the captured messages are protected by a mutex.  Everything else, set_topic()
//   included, belongs to the ImGui render thread.
//
// Typical usage:
//   MessageIntrospector intr;
//   TopicEchoPanel panel(node, intr);
//   panel.set_topic("/cmd_vel", "geometry_msgs/msg/Twist");
//
//   // In ImGui render loop (once per frame):
//   panel.draw();

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "message_introspector.hpp"
#include "topic_subscription_hub.hpp"
#include "ui/field_drag_drop.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// EchoFieldValue — one extracted field value from a deserialized message.
// ---------------------------------------------------------------------------

struct EchoFieldValue
{
    std::string path;           // dot-separated field path (e.g. "linear.x")
    std::string display_name;   // leaf name for the tree label
    int         depth{0};       // nesting depth (0 = top-level)

    // Value variants (only one is meaningful; discriminated by kind).
    enum class Kind
    {
        Numeric,
        Text,
        ArrayHead,
        ArrayElement,
        NestedHead
    };
    Kind kind{Kind::Numeric};

    double      numeric{0.0};     // for Kind::Numeric / Kind::ArrayElement
    std::string text;             // for Kind::Text
    int         array_len{0};     // for Kind::ArrayHead: element count
    int         array_shown{0};   // for Kind::ArrayHead: how many of them follow

    // 64-bit integers, which a double does not hold exactly: their bits.
    enum class Exact : uint8_t
    {
        No,
        Signed,
        Unsigned
    };
    Exact    exact{Exact::No};
    uint64_t bits{0};
};

// ---------------------------------------------------------------------------
// EchoMessage — one captured message snapshot.
// ---------------------------------------------------------------------------

struct EchoMessage
{
    uint64_t                    seq{0};               // monotonic receive counter
    int64_t                     timestamp_ns{0};      // ROS2 header stamp or wall clock
    double                      wall_time_s{0.0};     // wall clock at receive
    double                      bag_time_sec{-1.0};   // >= 0 when captured from bag playback
    std::vector<EchoFieldValue> fields;               // flat pre-expanded field list
};

// ---------------------------------------------------------------------------
// TopicEchoPanel
// ---------------------------------------------------------------------------

class TopicEchoPanel
{
   public:
    // node  — ROS2 node used to create subscriptions (must outlive this panel)
    // intr  — MessageIntrospector (must outlive this panel)
    // hub   — shares the subscription of the topic (must outlive this panel);
    //         without it the panel makes its own on the node
    TopicEchoPanel(rclcpp::Node::SharedPtr node,
                   MessageIntrospector&    intr,
                   TopicSubscriptionHub*   hub = nullptr);
    ~TopicEchoPanel();

    TopicEchoPanel(const TopicEchoPanel&)            = delete;
    TopicEchoPanel& operator=(const TopicEchoPanel&) = delete;
    TopicEchoPanel(TopicEchoPanel&&)                 = delete;
    TopicEchoPanel& operator=(TopicEchoPanel&&)      = delete;

    // ---------- topic selection -------------------------------------------

    // Show another topic.  Drops any existing subscription first; does nothing if the
    // panel shows this topic already.
    // topic_name: fully-qualified topic name, e.g. "/cmd_vel"
    // type_name:  ROS2 message type, e.g. "geometry_msgs/msg/Twist"
    void set_topic(const std::string& topic_name, const std::string& type_name);

    const std::string& topic_name() const { return topic_name_; }
    const std::string& type_name() const { return type_name_; }

    // True if a subscription is currently active.
    bool is_subscribed() const { return consumer_.valid(); }

    // False releases the subscription while nobody looks at the messages; the topic and
    // the captured messages stay.  True (the default) subscribes again.  May be called
    // every frame.
    void set_wanted(bool wanted);
    bool wanted() const { return wanted_; }

    // With `ask` set, images, point clouds and other large types are subscribed only after
    // allow_large() (the panel shows a button), or when the topic is subscribed anyway.
    void set_ask_before_large(bool ask) { ask_before_large_ = ask; }
    void allow_large();
    bool waits_for_permission() const;

    // Something on screen used the messages since the last call: the panel itself, or a
    // field tree that shows the last values.
    void note_shown() { shown_ = true; }
    bool take_shown() { return std::exchange(shown_, false); }

    // ---------- playback controls ----------------------------------------

    // Pause receiving new messages (ring buffer stops growing).
    void pause();

    // Resume receiving messages.
    void resume();

    bool is_paused() const { return paused_.load(std::memory_order_acquire); }

    // Discard all captured messages.
    void clear();

    // ---------- ImGui rendering ------------------------------------------

    // Render the panel into the current ImGui context.
    // Call once per frame from the render thread.
    // p_open — if non-null, a close button is shown.
    void draw(bool* p_open = nullptr);

    // When false (default), follow workspace topic selection via sync_workspace().
    // When true, user pinned a topic manually — auto-follow is suppressed.
    bool manually_pinned() const { return manually_pinned_; }
    void set_manually_pinned(bool pinned) { manually_pinned_ = pinned; }

    // Auto-switch topic when workspace selection changes (unless pinned).
    void sync_workspace(const std::string& topic, const std::string& type, bool selection_changed);

    // ---------- configuration --------------------------------------------

    enum class EchoViewMode : uint8_t
    {
        Tree,
        Raw,
        Json
    };

    EchoViewMode view_mode() const { return view_mode_; }
    bool         echo_live() const { return echo_live_; }

    void set_view_mode(EchoViewMode mode) { view_mode_ = mode; }
    void set_echo_live(bool live)
    {
        echo_live_ = live;
        if (echo_live_)
            selected_msg_.reset();
    }

    void               set_title(const std::string& t) { title_ = t; }
    const std::string& title() const { return title_; }

    // ---------- drag-and-drop (C3) --------------------------------------

    // Wire a FieldDragDrop controller so that numeric fields become drag
    // sources and get a right-click "Plot" context menu.
    // Pass nullptr to disable drag-and-drop.
    void           set_drag_drop(FieldDragDrop* dd) { drag_drop_ = dd; }
    FieldDragDrop* drag_drop() const { return drag_drop_; }

    // ---------- message arrival callback ---------------------------------

    // Called from the executor thread each time a message arrives on the
    // subscribed topic.  Signature: void(topic_name, serialised_bytes)
    // Thread-safe: the callback is stored atomically-guarded.
    using MessageCallback = std::function<void(const std::string& topic, size_t bytes)>;
    void set_message_callback(MessageCallback cb) { message_cb_ = std::move(cb); }

    // ---------- hover highlight callback --------------------------------

    // Called when the user hovers a numeric field row.
    // Signature: void(const std::string& topic, const std::string& field_path)
    // Callers can use this to highlight matching plot series.
    using HoverCallback =
        std::function<void(const std::string& topic, const std::string& field_path)>;
    void set_hover_callback(HoverCallback cb) { hover_cb_ = std::move(cb); }

    // Called when the cursor leaves all field rows (field_path will be "").
    // Reuses HoverCallback with an empty field_path to signal "no hover".
    void clear_hover_callback() { hover_cb_ = {}; }

    // Currently hovered field path ("" if none).
    const std::string& hovered_field() const { return hovered_field_; }

    // Maximum messages kept in the ring buffer (default 100).
    void   set_max_messages(size_t n);
    size_t max_messages() const { return max_messages_; }

    // ---------- testing helpers (no ImGui dependency) -------------------

    // Number of messages currently in the ring buffer.
    size_t message_count() const;

    // Snapshot of all messages (thread-safe copy).
    std::vector<EchoMessage> messages_snapshot() const;

    // Most recently received message, or nullptr if none.
    // Returns a copy; thread-safe.
    std::unique_ptr<EchoMessage> latest_message() const;

    // The message in the detail view: the one the user picked, which stays when newer ones
    // push it out of the list, or else the latest, or the one at the bag playhead.  Null
    // when there is none.
    std::shared_ptr<const EchoMessage> shown_message() const;
    // Picks a message of the list, as a click on it does.
    void select_message(uint64_t seq);

    // Total messages received (including ones pruned from ring buffer).
    uint64_t total_received() const { return total_received_.load(std::memory_order_acquire); }

    // Inject a pre-built message directly (for unit tests without a ROS2 node).
    void inject_message(EchoMessage msg);

    // Bag playback: echo shows the message nearest the shared playhead.
    void   set_bag_echo_mode(bool enabled);
    bool   bag_echo_mode() const { return bag_echo_mode_; }
    void   set_bag_playhead(double bag_time_sec);
    double bag_playhead() const { return bag_playhead_sec_; }

#ifdef SPECTRA_ROS2_BAG
    // Ingest one deserialized bag message (called from BagPlayer on inject).
    void ingest_bag_message(const struct BagMessage& msg,
                            MessageIntrospector&     intr,
                            int64_t                  bag_start_time_ns);
#endif

    // Build an EchoMessage from a raw deserialized message pointer and schema.
    // Public for testability.
    static EchoMessage build_echo_message(const void*          msg_ptr,
                                          const MessageSchema& schema,
                                          uint64_t             seq,
                                          int64_t              timestamp_ns,
                                          double               wall_time_s);

    // Format a timestamp_ns value as "sec.nsec" string.
    static std::string format_timestamp(int64_t ns);

    // Format a numeric value compactly.
    static std::string format_numeric(double v);

    // Serialize an echo snapshot for clipboard / raw view.  Texts longer than `max_text`
    // bytes are cut.
    static std::string format_message_raw(const EchoMessage& msg,
                                          size_t             max_text = std::string::npos);
    static std::string format_message_json(const EchoMessage& msg,
                                           size_t             max_text = std::string::npos);
    static std::string field_value_text(const EchoFieldValue& fv,
                                        size_t                max_text = std::string::npos);

   private:
    using Messages = std::vector<std::shared_ptr<const EchoMessage>>;

    // Subscribe to topic_name_, or let go of it, as wanted_ says.
    void update_subscription();

    // What the message callback needs of the topic, fixed while it is subscribed.
    struct EchoSource
    {
        std::string                          topic;
        std::shared_ptr<const MessageSchema> schema;
        FieldAccessor                        stamp_sec;
        FieldAccessor                        stamp_nsec;
    };

    // Called on the hub (or executor) thread when a message arrives.
    void on_message(const EchoSource& source, const HubMessage& msg);

    // Extract wall-clock time in seconds.
    static double wall_time_s_now();

    // Recursively walk FieldDescriptors, appending EchoFieldValues.  A field's
    // path is @p prefix and its full_path without the first @p skip characters.
    static void extract_fields(const void*                         msg_ptr,
                               const std::vector<FieldDescriptor>& fields,
                               std::vector<EchoFieldValue>&        out,
                               int                                 depth,
                               const std::string&                  prefix,
                               size_t                              skip);
    static void extract_array(const uint8_t*               field,
                              const FieldDescriptor&       fd,
                              std::vector<EchoFieldValue>& out,
                              int                          depth,
                              const std::string&           path);

    // Extract a single field value from msg_ptr at given offset/type.
    static EchoFieldValue make_scalar_value(const void*            msg_ptr,
                                            const FieldDescriptor& fd,
                                            int                    depth);

    // ---------- ImGui draw helpers (SPECTRA_USE_IMGUI guard in .cpp) ----

    void draw_controls();
    void draw_view_mode_bar();
    void draw_message_list(const Messages& snap, const EchoMessage& shown);
    void draw_message_content(const std::shared_ptr<const EchoMessage>& msg);
    void draw_message_tree(const EchoMessage& msg);
    void draw_field_node(const EchoFieldValue&              fv,
                         size_t&                            idx,
                         const std::vector<EchoFieldValue>& all_fields);

    // ---------- members --------------------------------------------------

    rclcpp::Node::SharedPtr node_;
    MessageIntrospector&    intr_;

    std::string topic_name_;
    std::string type_name_;
    std::string title_{"ROS2 Echo"};

    TopicSubscriptionHub* hub_{nullptr};
    TopicConsumer         consumer_;
    bool                  wanted_{true};
    bool                  shown_{false};
    bool                  ask_before_large_{false};
    bool                  large_allowed_{false};   // for the current topic
    bool                  attach_failed_{false};   // the current topic cannot be subscribed

    // Ring buffer of captured messages (protected by ring_mutex_).  The
    // messages are shared: draw() takes the list each frame without copying
    // what is in them.
    mutable std::mutex ring_mutex_;
    Messages           ring_;   // circular, newest at back
    size_t             max_messages_{100};

    // Counters.
    std::atomic<uint64_t> total_received_{0};
    uint64_t              next_seq_{0};   // protected by ring_mutex_

    // Pause state.
    std::atomic<bool> paused_{false};

    // The message picked for the detail view; null: the latest.
    std::shared_ptr<const EchoMessage> selected_msg_;

    // Drag-and-drop controller (optional, not owned).
    FieldDragDrop* drag_drop_{nullptr};

    // Message arrival callback (fires from executor thread).
    MessageCallback message_cb_;

    // Hover highlight state (render-thread only).
    HoverCallback hover_cb_;
    std::string   hovered_field_;
    std::string   prev_hovered_field_;   // to detect changes and fire callback once

    bool manually_pinned_{false};

    EchoViewMode view_mode_{EchoViewMode::Tree};
    bool         echo_live_{true};
    char         message_filter_[96]{};

    // The Raw or JSON text of the message on screen, made once.
    std::shared_ptr<const EchoMessage> view_text_of_;
    bool                               view_text_json_{false};
    std::string                        view_text_;

    std::atomic<bool> bag_echo_mode_{false};   // read by the callback
    double            bag_playhead_sec_{0.0};
    bool              bag_playhead_follow_{true};

    std::shared_ptr<const EchoMessage> message_to_show(const Messages& snap) const;
    int                                find_nearest_bag_message_index(const Messages& snap) const;
};

}   // namespace spectra::adapters::ros2
