#pragma once

// RosCore — the ROS state of one process, shared by every window that shows
// ROS panels.
//
// It owns the node and its executor thread (Ros2Bridge), topic discovery,
// message introspection, the service caller, the rosout log, TF, the bag
// player, the displays and the one 3D scene.  A window's panels (RosPanels)
// are views over it.
//
// Discovery and the subscription hub each have one callback slot; RosCore
// takes them and passes what they report on to any number of listeners, so
// each window can react without knowing about the others.
//
// Threading: everything here is called on the app thread, except the arrival
// listeners, which run on the hub thread.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bag_display_sync.hpp"
#include "bag_player.hpp"
#include "display/display_plugin.hpp"
#include "display/display_registry.hpp"
#include "message_introspector.hpp"
#include "mesh/mesh_library.hpp"
#include "ros2_bridge.hpp"
#include "ros_log_viewer.hpp"
#include "scene/scene_manager.hpp"
#include "service_caller.hpp"
#include "tf/tf_listener.hpp"
#include "topic_discovery.hpp"

namespace spectra::adapters::ros2
{

class SceneImageStore;

struct RosCoreConfig
{
    std::string node_name{"spectra_ros"};
    std::string node_ns;
    // Run the node on simulated time (/clock).
    bool use_sim_time{false};
};

// A topic that appeared (added) or went away.
struct RosTopicEvent
{
    TopicInfo info;
    bool      added{false};
};

// What one window contributes to a scene refresh.
struct RosSceneFrame
{
    // The 3D Scene panel is visible with a usable canvas: entities are built.
    bool on_screen{false};
    // The TF Tree is visible: bag playback also replays TF it would skip.
    bool tf_tree_visible{false};
    // The window's clock is on a bag, at this playhead (seconds from its start).
    bool   bag_mode{false};
    double bag_playhead_sec{0.0};
    // Where image displays request their textures (the window drawing them).
    SceneImageStore* images{nullptr};
};

class RosCore
{
   public:
    explicit RosCore(RosCoreConfig cfg);
    ~RosCore();   // shutdown()

    RosCore(const RosCore&)            = delete;
    RosCore& operator=(const RosCore&) = delete;
    RosCore(RosCore&&)                 = delete;
    RosCore& operator=(RosCore&&)      = delete;

    // The node and the introspector only (rclcpp is initialised when needed).
    bool init_node(int argc, char** argv);
    // init_node(), then discovery, the service caller, the rosout log
    // (subscribed), TF (subscribed), the bag player and the built-in display
    // types.  Nothing runs until start().
    bool init(int argc, char** argv);
    // The executor thread and the discovery thread.
    bool start();
    bool initialized() const { return initialized_; }

    // Exceptions on the ROS threads (executor, topic hub, discovery) are
    // logged and passed here, on the thread that caught them, instead of
    // ending the process.  Kept for the threads init() makes later.  The
    // handler must outlive this core, or be replaced before it goes.
    void set_error_handler(RosErrorFn fn);

    // App thread, once per main-loop pass: hands the topics that appeared or
    // left since the last call to every topic-events listener, and lets the TF
    // subscriptions follow their publishers.
    void poll();

    // Shutdown in three steps, so that the owner can release its own
    // subscriptions between them while the executor still runs:
    //   stop_callbacks(): discovery, the arrival observer, TF and rosout stop;
    //                     the displays are destroyed and the scene cleared.
    //   stop_spin():      the executor thread ends.
    //   shutdown():       the first two if not done, then everything is
    //                     destroyed and the node shut down.  Idempotent.
    void stop_callbacks();
    void stop_spin();
    void shutdown();

    const RosCoreConfig& config() const { return cfg_; }

    // Null before init() and after shutdown().
    Ros2Bridge*          bridge() const { return bridge_.get(); }
    MessageIntrospector* introspector() const { return intr_.get(); }
    TopicDiscovery*      discovery() const { return discovery_.get(); }
    ServiceCaller*       service_caller() const { return service_caller_.get(); }
    RosLogViewer*        log_viewer() const { return log_viewer_.get(); }
    BagPlayer*           bag_player() const { return bag_player_.get(); }
    BagDisplaySync*      bag_display_sync() const { return bag_display_sync_.get(); }
    // The 3D view is still catching up with the playhead of the bag: it needs more frames.
    bool bag_feed_behind() const { return bag_feed_behind_; }

    TfListener&                                  tf() { return tf_; }
    DisplayRegistry&                             display_registry() { return display_registry_; }
    std::vector<std::unique_ptr<DisplayPlugin>>& displays() { return displays_; }
    SceneManager&                                scene() { return scene_; }
    MeshLibrary&                                 meshes() { return meshes_; }

    // The frame the scene is drawn in.
    const std::string& fixed_frame() const { return fixed_frame_; }
    // The one the user chose; empty = automatic: refresh_scene() follows the root of TF.
    const std::string& chosen_fixed_frame() const { return chosen_frame_; }
    void               set_fixed_frame(std::string frame);

    // The frames to choose from, sorted, without a leading '/': those of TF,
    // of the scene and the fixed one.
    std::vector<std::string> known_frames() const;

    DisplayContext display_context(SceneImageStore* images);

    // The ROS type of `topic`: from the open bag first, then from discovery.
    // Empty when neither knows it.  Never queries the ROS graph.
    std::string topic_type(const std::string& topic) const;

    // Append a display; it is enabled now when it starts enabled.
    void add_display(std::unique_ptr<DisplayPlugin> display);
    // Destroy every display and empty the scene.
    void clear_displays();
    // A window's image store is going: no display keeps a pointer to it.
    void forget_image_store(const SceneImageStore* store);

    // Once per frame: the displays follow the context and, while a window
    // shows the scene, rebuild its entities.  Replays bag TF and display data
    // up to the playhead while a bag is open.
    void refresh_scene(float dt, const RosSceneFrame& frame);

    // Drop what bag playback put into the TF buffer and the displays.
    void reset_bag_display_state();

    // Called with every batch of topic events, in registration order.  A
    // listener may add or remove listeners while it runs.
    using TopicEventsFn = std::function<void(const std::vector<RosTopicEvent>&)>;
    uint64_t add_topic_events_listener(TopicEventsFn fn);
    void     remove_topic_events_listener(uint64_t id);

    // Called on the hub thread for every message received on any subscribed
    // topic: its size and, for stamped types, the header-stamp latency in
    // microseconds (-1 when unknown).  After remove_arrival_listener()
    // returns, the listener is not running and is not called again.  Not to
    // be called from a listener.
    using ArrivalFn =
        std::function<void(const std::string& topic, size_t bytes, int64_t latency_us)>;
    uint64_t add_arrival_listener(ArrivalFn fn);
    void     remove_arrival_listener(uint64_t id);

    // Messages received since start(), counted once whoever consumes them.
    uint64_t total_messages() const { return total_messages_.load(std::memory_order_relaxed); }

    // Changes when something arrived for a panel: a message of a topic, of a display or of
    // /rosout, or a transform.
    uint64_t activity() const;

    // What discovery reports (any thread); delivered by the next poll().
    void queue_topic_event(RosTopicEvent event);

   private:
    void register_builtin_displays();
    void install_arrival_observer();

    RosCoreConfig cfg_;
    RosErrorFn    error_fn_;
    bool          initialized_{false};
    bool          callbacks_stopped_{false};

    std::unique_ptr<Ros2Bridge>          bridge_;
    std::unique_ptr<MessageIntrospector> intr_;
    std::unique_ptr<TopicDiscovery>      discovery_;
    std::unique_ptr<ServiceCaller>       service_caller_;
    std::unique_ptr<RosLogViewer>        log_viewer_;
    std::unique_ptr<BagPlayer>           bag_player_;
    std::unique_ptr<BagDisplaySync>      bag_display_sync_;
    bool                                 bag_feed_behind_{false};
    TfListener                           tf_;

    DisplayRegistry                             display_registry_;
    std::vector<std::unique_ptr<DisplayPlugin>> displays_;
    std::unordered_map<DisplayPlugin*, bool>    display_activation_state_;
    bool                                        displays_on_bag_{false};
    std::vector<std::string>                    display_topics_;   // as told to discovery_
    SceneManager                                scene_;
    MeshLibrary                                 meshes_;
    std::string                                 fixed_frame_;
    std::string                                 chosen_frame_;   // empty = automatic
    uint64_t                                    frame_tree_seen_{0};

    std::mutex                                      topic_events_mutex_;
    std::vector<RosTopicEvent>                      topic_events_;
    std::vector<std::pair<uint64_t, TopicEventsFn>> topic_listeners_;

    std::mutex                                  arrival_mutex_;
    std::vector<std::pair<uint64_t, ArrivalFn>> arrival_listeners_;

    uint64_t              next_listener_id_{1};
    std::atomic<uint64_t> total_messages_{0};
};

}   // namespace spectra::adapters::ros2
