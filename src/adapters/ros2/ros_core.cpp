#include "ros_core.hpp"

#include <algorithm>
#include <chrono>
#include <set>
#include <span>
#include <string_view>

#include "display/grid_display.hpp"
#include "display/image_display.hpp"
#include "display/laserscan_display.hpp"
#include "display/marker_display.hpp"
#include "display/occupancy_grid_display.hpp"
#include "display/odometry_display.hpp"
#include "display/path_display.hpp"
#include "display/pointcloud_display.hpp"
#include "display/polygon_display.hpp"
#include "display/pose_array_display.hpp"
#include "display/pose_covariance_display.hpp"
#include "display/pose_display.hpp"
#include "display/range_display.hpp"
#include "display/robot_model_display.hpp"
#include "display/tf_display.hpp"
#include "display/vector_display.hpp"
#include "ui/topic_header_stamp.hpp"

namespace spectra::adapters::ros2
{

// How long a frame may read a bag for the 3D view and TF.  A jump of the playhead over
// much of the bag takes several frames, and the window stays usable.
static constexpr std::chrono::milliseconds kBagSyncBudget{15};
static constexpr std::chrono::milliseconds kBagPlayBudget{5};

RosCore::RosCore(RosCoreConfig cfg) : cfg_(std::move(cfg)) {}

RosCore::~RosCore()
{
    shutdown();
}

bool RosCore::init_node(int argc, char** argv)
{
    if (bridge_)
        return true;

    bridge_ = std::make_unique<Ros2Bridge>();
    intr_   = std::make_unique<MessageIntrospector>();
    bridge_->set_use_sim_time(cfg_.use_sim_time);
    bridge_->set_error_handler(error_fn_);
    if (!bridge_->init(cfg_.node_name, cfg_.node_ns, argc, argv))
    {
        bridge_.reset();
        intr_.reset();
        return false;
    }
    return true;
}

void RosCore::set_error_handler(RosErrorFn fn)
{
    error_fn_ = std::move(fn);
    if (bridge_)
        bridge_->set_error_handler(error_fn_);
    if (discovery_)
        discovery_->set_error_handler(error_fn_);
}

bool RosCore::init(int argc, char** argv)
{
    if (initialized_)
        return true;
    if (!init_node(argc, argv))
        return false;

    tf_.set_node(bridge_->node());

    discovery_ = std::make_unique<TopicDiscovery>(bridge_->node());
    display_topics_.clear();
    discovery_->set_self_node_name(bridge_->node()->get_fully_qualified_name());
    discovery_->set_error_handler(error_fn_);
    discovery_->set_topic_callback([this](const TopicInfo& info, bool added)
                                   { queue_topic_event(RosTopicEvent{info, added}); });
    // A publisher that appears later, or restarts, may offer another QoS.
    discovery_->set_refresh_done_callback(
        [this, hub = bridge_->hub()]()
        {
            hub->update_qos();
            if (log_viewer_)
                log_viewer_->update_qos();
            tf_.check_publishers();
        });

    service_caller_ =
        std::make_unique<ServiceCaller>(bridge_->node(), intr_.get(), discovery_.get());

    log_viewer_ = std::make_unique<RosLogViewer>(bridge_->node());
    log_viewer_->subscribe();

    tf_.start();

    BagPlayerConfig playback;
    playback.frame_budget = kBagPlayBudget;
    bag_player_           = std::make_unique<BagPlayer>(*intr_, playback);
    bag_display_sync_     = std::make_unique<BagDisplaySync>();
    bag_display_sync_->set_frame_budget(kBagSyncBudget);

    register_builtin_displays();
    install_arrival_observer();

    initialized_       = true;
    callbacks_stopped_ = false;
    return true;
}

bool RosCore::start()
{
    if (!initialized_)
        return false;
    if (!bridge_->start_spin())
        return false;
    discovery_->start();
    return true;
}

void RosCore::install_arrival_observer()
{
    // Runs on the hub thread.
    bridge_->hub()->set_arrival_observer(
        [this,
         clock = bridge_->node()->get_clock(),
         stamped_types =
             std::unordered_map<std::string, bool>{}](const TopicArrival& arrival) mutable
        {
            const size_t bytes = arrival.message.size();
            ++total_messages_;

            // A stamped type (it starts with a std_msgs/Header) gets its latency from the
            // stamp.
            auto it = stamped_types.find(arrival.type);
            if (it == stamped_types.end())
            {
                const auto schema  = intr_->introspect(arrival.type);
                const bool stamped = schema && schema_starts_with_header_stamp(*schema);
                it                 = stamped_types.emplace(arrival.type, stamped).first;
            }
            int64_t latency_us = -1;
            if (it->second)
            {
                const auto& rcl      = arrival.message.get_rcl_serialized_message();
                const auto  stamp_ns = cdr_leading_header_stamp_ns(
                    std::span<const uint8_t>(rcl.buffer, rcl.buffer_length));
                if (stamp_ns)
                {
                    // Simulated time when the node uses it, else the system clock.
                    const int64_t now_ns = clock->now().nanoseconds();
                    latency_us           = header_latency_us(now_ns, *stamp_ns);
                }
            }

            std::lock_guard<std::mutex> lk(arrival_mutex_);
            for (const auto& [id, fn] : arrival_listeners_)
                fn(arrival.topic, bytes, latency_us);
        });
}

void RosCore::poll()
{
    tf_.update();

    std::vector<RosTopicEvent> events;
    {
        std::lock_guard<std::mutex> lk(topic_events_mutex_);
        events.swap(topic_events_);
    }
    if (events.empty())
        return;

    // A listener may add or remove listeners: walk a copy, and skip the ones
    // removed meanwhile.
    const auto listeners = topic_listeners_;
    for (const auto& [id, fn] : listeners)
    {
        const bool still_there =
            std::any_of(topic_listeners_.begin(),
                        topic_listeners_.end(),
                        [id = id](const auto& entry) { return entry.first == id; });
        if (still_there)
            fn(events);
    }
}

void RosCore::queue_topic_event(RosTopicEvent event)
{
    std::lock_guard<std::mutex> lk(topic_events_mutex_);
    topic_events_.push_back(std::move(event));
}

uint64_t RosCore::add_topic_events_listener(TopicEventsFn fn)
{
    const uint64_t id = next_listener_id_++;
    topic_listeners_.emplace_back(id, std::move(fn));
    return id;
}

void RosCore::remove_topic_events_listener(uint64_t id)
{
    std::erase_if(topic_listeners_, [id](const auto& entry) { return entry.first == id; });
}

uint64_t RosCore::add_arrival_listener(ArrivalFn fn)
{
    std::lock_guard<std::mutex> lk(arrival_mutex_);
    const uint64_t              id = next_listener_id_++;
    arrival_listeners_.emplace_back(id, std::move(fn));
    return id;
}

void RosCore::remove_arrival_listener(uint64_t id)
{
    // Waits for a call in progress on the hub thread: it holds the mutex.
    std::lock_guard<std::mutex> lk(arrival_mutex_);
    std::erase_if(arrival_listeners_, [id](const auto& entry) { return entry.first == id; });
}

void RosCore::stop_callbacks()
{
    if (!initialized_ || callbacks_stopped_)
        return;
    callbacks_stopped_ = true;

    if (discovery_)
    {
        discovery_->set_topic_callback(nullptr);
        discovery_->set_refresh_done_callback(nullptr);
        discovery_->stop();
    }

    if (bridge_ && bridge_->hub())
        bridge_->hub()->set_arrival_observer(nullptr);
    tf_.stop();
    if (log_viewer_)
        log_viewer_->unsubscribe();
    clear_displays();
}

void RosCore::stop_spin()
{
    if (bridge_)
        bridge_->stop_spin();
}

void RosCore::shutdown()
{
    if (!bridge_)
        return;

    stop_callbacks();
    stop_spin();

    bag_display_sync_.reset();
    bag_player_.reset();
    service_caller_.reset();
    log_viewer_.reset();
    discovery_.reset();
#ifdef SPECTRA_USE_ROS2
    tf_.set_node(nullptr);
#endif

    bridge_->shutdown();
    bridge_.reset();
    intr_.reset();

    {
        std::lock_guard<std::mutex> lk(topic_events_mutex_);
        topic_events_.clear();
    }
    initialized_ = false;
}

void RosCore::set_fixed_frame(std::string frame)
{
    fixed_frame_     = frame;
    chosen_frame_    = std::move(frame);
    frame_tree_seen_ = 0;
}

uint64_t RosCore::activity() const
{
    uint64_t count = total_messages() + tf_.buffer().update_count();
    if (log_viewer_)
        count += log_viewer_->total_received();
    for (const auto& display : displays_)
    {
        if (display)
            count += display->messages();
    }
    return count;
}

std::vector<std::string> RosCore::known_frames() const
{
    std::set<std::string> frames;
    const auto            add = [&](std::string_view frame)
    {
        if (frame.starts_with('/'))
            frame.remove_prefix(1);
        if (!frame.empty())
            frames.emplace(frame);
    };
    for (const std::string& frame : tf_.buffer().all_frames())
        add(frame);
    for (const auto& entity : scene_.entities())
        add(entity.frame_id);
    add(fixed_frame_);
    return {frames.begin(), frames.end()};
}

std::string RosCore::topic_type(const std::string& topic) const
{
    // An open bag knows the type of its own topics, whether or not they are live.
    if (bag_player_ && bag_player_->is_open())
    {
        for (const auto& info : bag_player_->metadata().topics)
        {
            if (info.name == topic && !info.type.empty())
                return info.type;
        }
    }

    if (discovery_ && discovery_->has_topic(topic))
    {
        const TopicInfo ti = discovery_->topic(topic);
        if (!ti.types.empty())
            return ti.types.front();
    }

    // Not node_->get_topic_names_and_types(): that goes through the DDS graph
    // layer and can block the render thread for hundreds of milliseconds.
    return {};
}

DisplayContext RosCore::display_context(SceneImageStore* images)
{
    DisplayContext context;
    context.fixed_frame     = fixed_frame_;
    context.tf_buffer       = &tf_.buffer();
    context.topic_discovery = discovery_.get();
    context.images          = images;
    context.meshes          = &meshes_;
    context.bag_mode        = bag_player_ && bag_player_->is_open();
    if (context.bag_mode)
    {
        const auto& meta = bag_player_->metadata();
        context.bag_topics.reserve(meta.topics.size());
        for (const auto& t : meta.topics)
            context.bag_topics.emplace_back(t.name, t.type);
    }
#ifdef SPECTRA_USE_ROS2
    context.live_node = bridge_ ? bridge_->node() : nullptr;
    if (!context.bag_mode)
        context.node = context.live_node;
#endif
    return context;
}

void RosCore::add_display(std::unique_ptr<DisplayPlugin> display)
{
    if (!display)
        return;
    if (display->enabled())
    {
        display->on_enable(display_context(nullptr));
        display_activation_state_[display.get()] = true;
    }
    displays_.push_back(std::move(display));
}

void RosCore::forget_image_store(const SceneImageStore* store)
{
    for (auto& display : displays_)
    {
        if (display)
            display->forget_images(store);
    }
}

void RosCore::clear_displays()
{
    for (auto& display : displays_)
    {
        if (display)
            display->on_destroy();
    }
    display_activation_state_.clear();
    displays_.clear();
    scene_.clear();
}

void RosCore::refresh_scene(float dt, const RosSceneFrame& frame)
{
    scene_.clear();

    // "map" may come after "odom": the root is looked up again when the tree changes.
    if (const uint64_t tree = tf_.buffer().tree_rebuild_count();
        chosen_frame_.empty() && tree != frame_tree_seen_)
    {
        frame_tree_seen_ = tree;
        if (std::string root = tf_.buffer().main_root(); !root.empty())
            fixed_frame_ = std::move(root);
    }

    DisplayContext context   = display_context(frame.images);
    context.bag_mode         = context.bag_mode || frame.bag_mode;
    context.bag_playhead_sec = frame.bag_playhead_sec;

    // A bag opened or closed: the displays let go of the live topics, or take them up again.
    const bool on_bag = bag_player_ && bag_player_->is_open();
    if (std::exchange(displays_on_bag_, on_bag) != on_bag)
    {
        for (auto& display : displays_)
        {
            if (!display || !display->enabled())
                continue;
            display->on_disable();
            display->clear_playback();
            display->on_enable(context);
            display_activation_state_[display.get()] = true;
        }
    }

    bag_feed_behind_ = false;
    if (bag_display_sync_ && bag_display_sync_->is_open() && bag_player_ && bag_player_->is_open())
    {
        const int64_t start_ns     = bag_player_->metadata().start_time_ns;
        context.bag_lookup_time_ns = start_ns + static_cast<int64_t>(frame.bag_playhead_sec * 1e9);

        // Image displays have windows of their own; the others show in the 3D view only.
        bool                        shown = frame.on_screen || frame.tf_tree_visible;
        std::vector<DisplayPlugin*> display_ptrs;
        display_ptrs.reserve(displays_.size());
        for (auto& display : displays_)
        {
            if (!display)
                continue;
            display_ptrs.push_back(display.get());
            shown = shown || (display->enabled() && display->type_id() == "image");
        }

        if (shown)
            bag_display_sync_->sync_to_playhead(frame.bag_playhead_sec,
                                                start_ns,
                                                tf_.buffer(),
                                                display_ptrs,
                                                frame.tf_tree_visible);
        bag_feed_behind_ = shown && bag_display_sync_->behind();
        // The transforms of what is on screen, which may still be that of the last playhead.
        if (shown)
            context.bag_lookup_time_ns = bag_display_sync_->shown_time_ns();
    }

    std::unordered_map<DisplayPlugin*, bool> next_activation_state;
    next_activation_state.reserve(displays_.size());

    for (auto& display : displays_)
    {
        if (!display)
            continue;

        auto it     = display_activation_state_.find(display.get());
        bool active = (it != display_activation_state_.end()) ? it->second : display->enabled();

        // A new fixed frame keeps the subscriptions: displays resolve their poses again.
        display->update_context(context);

        if (display->enabled() && !active)
        {
            display->on_enable(context);
            active = true;
        }
        else if (!display->enabled() && active)
        {
            display->on_disable();
            active = false;
        }

        if (display->enabled())
        {
            display->on_update(dt);
            if (frame.on_screen)
                display->submit_renderables(scene_);
        }

        next_activation_state[display.get()] = active;
    }

    display_activation_state_.swap(next_activation_state);

    std::vector<std::string> topics;
    for (const auto& display : displays_)
    {
        if (display && display->enabled() && !display->topic().empty())
            topics.push_back(display->topic());
    }
    if (discovery_ && topics != display_topics_)
    {
        discovery_->set_display_topics(topics);
        display_topics_ = std::move(topics);
    }
}

void RosCore::reset_bag_display_state()
{
    if (!bag_display_sync_)
        return;
    std::vector<DisplayPlugin*> display_ptrs;
    display_ptrs.reserve(displays_.size());
    for (auto& display : displays_)
    {
        if (display)
            display_ptrs.push_back(display.get());
    }
    bag_display_sync_->reset_playback_state(tf_.buffer(), display_ptrs);
}

void RosCore::register_builtin_displays()
{
    display_registry_.register_display<GridDisplay>();
    display_registry_.register_display<TfDisplay>();
    display_registry_.register_display<MarkerDisplay>();
    display_registry_.register_display<PointCloudDisplay>();
    display_registry_.register_display<LaserScanDisplay>();
    display_registry_.register_display<ImageDisplay>();
    display_registry_.register_display<PathDisplay>();
    display_registry_.register_display<PoseDisplay>();
    display_registry_.register_display<RobotModelDisplay>();
    display_registry_.register_display<OccupancyGridDisplay>();
    display_registry_.register_display<OdometryDisplay>();
    display_registry_.register_display<PoseArrayDisplay>();
    display_registry_.register_display<PoseCovarianceDisplay>();
    display_registry_.register_display<PolygonDisplay>();
    display_registry_.register_display<TwistDisplay>();
    display_registry_.register_display<WrenchDisplay>();
    display_registry_.register_display<RangeDisplay>();
}

}   // namespace spectra::adapters::ros2
