#pragma once

// TopicDiscovery — periodic ROS2 graph discovery service.
//
// Queries the ROS2 graph for topics, services, and nodes.  Runs on a
// rclcpp wall-timer (default 2 s) so the caller never polls manually.
// Thread-safe: all public methods may be called from any thread.
//
// Typical usage:
//   TopicDiscovery disc(bridge.node());
//   disc.set_topic_callback([](const TopicInfo& t, bool added) { ... });
//   disc.set_refresh_interval(std::chrono::milliseconds(2000));
//   disc.start();        // arms the periodic timer
//   disc.refresh();      // optional: ask for a full pass now
//   // ...
//   disc.stop();

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "ros_error.hpp"
#include "subscription_qos.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Data types
// ---------------------------------------------------------------------------

struct QosInfo
{
    std::string reliability;   // "reliable" | "best_effort" | "unknown"
    std::string durability;    // "transient_local" | "volatile" | "unknown"
    std::string history;       // "keep_last" | "keep_all" | "unknown"
    int         depth{0};
};

// A part of the name starts with '_': "ros2 topic list" leaves these out.  Lyrical makes one
// beside every topic with large arrays, such as "/image/_buf_cpu".
inline bool is_hidden_name(std::string_view name)
{
    return name.starts_with('_') || name.find("/_") != std::string_view::npos;
}

struct TopicInfo
{
    std::string              name;
    std::vector<std::string> types;   // may have multiple type alternatives
    int                      publisher_count{0};
    int                      subscriber_count{0};
    int                      local_publisher_count{0};
    int                      local_subscriber_count{0};
    bool                     details_known{false};   // the counts above and all below were read
    QosInfo                  qos;                    // QoS of first publisher (if any)
    std::vector<TopicQos>    publisher_qos;          // what each publisher offers
    std::vector<std::string> publisher_nodes;        // fully-qualified publisher node names
    std::vector<std::string> subscriber_nodes;       // fully-qualified subscriber node names
};

struct ServiceInfo
{
    std::string              name;
    std::vector<std::string> types;
};

struct NodeInfo
{
    std::string name;
    std::string namespace_;
    std::string full_name;   // namespace + "/" + name  (normalised)
};

// In which passes of the discovery thread the graph is read.
//
// rmw_fastrtps needs its participant database for itself while nodes join: graph reads
// contend with the writer lock of its discovery thread, especially when namespaced
// participants join (ROS 2 Humble).  A single change is no reason to wait, the user is
// waiting for the topic of the node just started; when reads one after the other find
// changes, the pause between them grows with each.
class GraphReadPace
{
   public:
    static constexpr int MAX_PAUSE = 5;

    // At the start of a pass: false when this one leaves the graph alone.
    bool read_now()
    {
        if (pause_ == 0)
            return true;
        --pause_;
        return false;
    }
    // After a read.
    void done(bool found_a_change)
    {
        if (found_a_change)
            pause_ = std::min(changes_in_a_row_++, MAX_PAUSE);
        else
            changes_in_a_row_ = 0;
    }
    bool changing() const { return changes_in_a_row_ > 0; }

   private:
    int pause_{0};
    int changes_in_a_row_{0};
};

// ---------------------------------------------------------------------------
// TopicDiscovery
// ---------------------------------------------------------------------------

class TopicDiscovery
{
   public:
    // Construct with a shared node pointer.  The node must outlive this object.
    explicit TopicDiscovery(rclcpp::Node::SharedPtr node);

    ~TopicDiscovery();

    // Non-copyable, non-movable.
    TopicDiscovery(const TopicDiscovery&)            = delete;
    TopicDiscovery& operator=(const TopicDiscovery&) = delete;
    TopicDiscovery(TopicDiscovery&&)                 = delete;
    TopicDiscovery& operator=(TopicDiscovery&&)      = delete;

    // ---------- lifecycle ------------------------------------------------

    // Start the discovery thread.  The first graph query runs immediately.
    // Safe to call multiple times.
    void start();

    // Disarm the timer.  Does not clear cached data.
    void stop();

    // Request a full pass now (may be called from any thread).  While started,
    // this only wakes the discovery thread and returns immediately.  When not
    // started there is no thread to wake, so the pass runs on the caller.
    void refresh();

    // The topics on screen: their counts and QoS are read before those of the others.
    void set_shown_topics(std::vector<std::string> names);
    // The same for the topics of the 3D displays, which subscribe with what the publishers
    // offer.
    void set_display_topics(std::vector<std::string> names);

    // True once the first graph query has been published to the accessors.
    bool first_refresh_done() const { return first_refresh_done_.load(std::memory_order_acquire); }

    // Bumped whenever the cached snapshot changes.  Lets callers skip copying
    // an unchanged table.
    uint64_t generation() const { return generation_.load(std::memory_order_acquire); }

    // ---------- configuration --------------------------------------------

    // Set the periodic refresh interval (default 2 s).  Takes effect on the
    // next start() call.
    void                      set_refresh_interval(std::chrono::milliseconds interval);
    std::chrono::milliseconds refresh_interval() const;

    // Set the fully-qualified name of the spectra-ros own node to hide from
    // all panel data (node list, publisher_nodes, subscriber_nodes).
    // Pass an empty string to disable filtering (default).
    void set_self_node_name(const std::string& fq_name);

    // ---------- accessors (snapshot of last refresh) ---------------------

    std::vector<TopicInfo>   topics() const;
    std::vector<ServiceInfo> services() const;
    std::vector<NodeInfo>    nodes() const;

    // Convenience: true if a topic with the given name is currently known.
    bool has_topic(const std::string& name) const;

    // Returns a copy of the TopicInfo for the given topic name.
    // Returns an empty TopicInfo (name == "") if not found.
    TopicInfo topic(const std::string& name) const;

    // The ROS domain the node is on.
    std::size_t domain_id() const;

    // Number of known topics / services / nodes.
    std::size_t topic_count() const;
    std::size_t service_count() const;
    std::size_t node_count() const;

    // ---------- callbacks ------------------------------------------------

    // Called (on the thread running the pass) when a topic is added or
    // removed.  `added` == true for new topics, false for removed ones.
    using TopicCallback = std::function<void(const TopicInfo&, bool added)>;
    void set_topic_callback(TopicCallback cb);

    // Called when a service is added or removed.
    using ServiceCallback = std::function<void(const ServiceInfo&, bool added)>;
    void set_service_callback(ServiceCallback cb);

    // Called when a node is added or removed.
    using NodeCallback = std::function<void(const NodeInfo&, bool added)>;
    void set_node_callback(NodeCallback cb);

    // Called after every completed refresh (whether or not anything changed).
    using RefreshDoneCallback = std::function<void()>;
    void set_refresh_done_callback(RefreshDoneCallback cb);

    // Exceptions on the discovery thread (graph queries, the callbacks above)
    // are logged and passed here; discovery keeps running.
    void set_error_handler(RosErrorFn fn);

   private:
    // Returns true if fq_name should be hidden from external consumers.
    bool is_self(const std::string& fq_name) const;

    // Internal refresh implementation (mutex already NOT held when called).
    void do_refresh(bool full_enrich = false);

    // Lazily enrich a small batch of topics with per-topic DDS data
    // (pub/sub counts, QoS).  Called after do_refresh(), outside the mutex.
    void                     enrich_batch();
    void                     enrich(const std::string& name);
    std::vector<std::string> next_to_enrich(size_t count);

    // Enrich ALL topics at once (used by passes requested with refresh()).
    void enrich_all();

    // Query helpers.
    std::vector<TopicInfo>   query_topics() const;
    std::vector<ServiceInfo> query_services() const;
    std::vector<NodeInfo>    query_nodes() const;

    rclcpp::Node::SharedPtr node_;

    mutable std::mutex mutex_;

    // Cached state from last refresh.
    std::unordered_map<std::string, TopicInfo>   topic_map_;
    std::unordered_map<std::string, ServiceInfo> service_map_;
    std::unordered_map<std::string, NodeInfo>    node_map_;

    // Callbacks (protected by mutex_).
    TopicCallback       topic_cb_;
    ServiceCallback     service_cb_;
    NodeCallback        node_cb_;
    RefreshDoneCallback refresh_done_cb_;

    std::string               self_node_name_;   // own node — hidden from panels
    std::chrono::milliseconds interval_{2000};

    // Dedicated background thread for DDS graph queries.  Running graph
    // API calls (get_topic_names_and_types, count_publishers, etc.) on the
    // executor thread causes an ABBA deadlock with rmw_fastrtps: the
    // executor's spin_once() holds wait-set state while the timer callback
    // calls DDS graph API needing the FastDDS participant lock, while the
    // discovery thread holds the participant lock and needs to signal the
    // executor via the wait-set.  A dedicated thread breaks this cycle
    // because it never holds executor wait-set state.
    std::thread             refresh_thread_;
    std::mutex              stop_mutex_;                 // protects stop_cv_ wait
    std::condition_variable stop_cv_;                    // wakes thread for shutdown or refresh()
    bool                    refresh_requested_{false};   // guarded by stop_mutex_

    std::atomic<bool> running_{false};
    std::atomic<bool> refresh_in_progress_{false};
    RosErrorSink      errors_;
    std::atomic<bool> first_refresh_done_{false};

    std::atomic<uint64_t> generation_{0};

    // Rolling index for lazy per-topic enrichment (pub/sub counts, QoS).
    size_t                   enrich_index_{0};
    size_t                   shown_index_{0};
    std::vector<std::string> shown_topics_;     // guarded by mutex_
    std::vector<std::string> display_topics_;   // guarded by mutex_

    GraphReadPace pace_;
    int           details_skipped_{0};   // passes without enrich_batch() because of a change
};

}   // namespace spectra::adapters::ros2
