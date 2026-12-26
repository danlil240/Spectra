// Unit tests for RosCore (the ROS state one process shares between windows)
// and RosPanels (one window's ROS panels over it).
//
// Needs a ROS 2 runtime: the tests create nodes, publish and subscribe.

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <diagnostic_msgs/msg/diagnostic_array.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/float64.hpp>

#include <sensor_msgs/msg/image.hpp>

#define private public
#include "callback_gate.hpp"
#include "scene/scene_geometry.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "scene_recording_backend.hpp"
#include "ros_core.hpp"
#include "ros_error.hpp"
#include "ros2_bridge.hpp"
#include "ros_panels.hpp"
#include "plugin/ros_live_plots.hpp"
#include "topic_discovery.hpp"
#include "topic_subscription_hub.hpp"
#undef private

#include "display/grid_display.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
#endif

using namespace spectra::adapters::ros2;

namespace
{

RosCoreConfig core_cfg(const std::string& node)
{
    RosCoreConfig cfg;
    cfg.node_name = node;
    return cfg;
}

template <typename Pred>
bool wait_for(Pred pred, std::chrono::milliseconds timeout = std::chrono::seconds(5))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return pred();
}

RosTopicEvent topic_event(const std::string& name, bool added)
{
    RosTopicEvent ev;
    ev.info.name  = name;
    ev.info.types = {"std_msgs/msg/Float64"};
    ev.added      = added;
    return ev;
}

}   // namespace

// A consumer that throws on every message must not flood the log: per place,
// the first error is logged, then one per period with the count left out.
TEST(ErrorLogThrottle, LogsTheFirstThenOnePerPeriod)
{
    using namespace std::chrono_literals;
    ErrorLogThrottle                          throttle(10s);
    const ErrorLogThrottle::Clock::time_point t0{};
    uint64_t                                  skipped = 99;

    EXPECT_TRUE(throttle.should_log("/imu", skipped, t0 + 1s));
    EXPECT_EQ(skipped, 0u);
    for (int i = 0; i < 1000; ++i)
        EXPECT_FALSE(throttle.should_log("/imu", skipped, t0 + 2s));
    // Another place has its own budget.
    EXPECT_TRUE(throttle.should_log("/odom", skipped, t0 + 2s));
    EXPECT_EQ(skipped, 0u);

    EXPECT_TRUE(throttle.should_log("/imu", skipped, t0 + 11s));
    EXPECT_EQ(skipped, 1000u);
    EXPECT_FALSE(throttle.should_log("/imu", skipped, t0 + 12s));
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

TEST(RosCore, DestroyWithoutInitIsSafe)
{
    RosCore core(core_cfg("ros_core_no_init"));
    EXPECT_FALSE(core.initialized());
    EXPECT_EQ(core.bridge(), nullptr);
    EXPECT_EQ(core.total_messages(), 0u);
}

TEST(RosCore, ShutdownTwiceIsSafe)
{
    RosCore core(core_cfg("ros_core_shutdown_twice"));
    ASSERT_TRUE(core.init(0, nullptr));
    ASSERT_TRUE(core.start());
    EXPECT_TRUE(core.initialized());
    core.shutdown();
    EXPECT_FALSE(core.initialized());
    core.shutdown();
    EXPECT_EQ(core.bridge(), nullptr);
}

// A node keeps its last log messages for those who come later: what it said at its start
// is what one looks for.
TEST(RosCore, LogMessagesFromBeforeTheStartAreShown)
{
    if (!rclcpp::ok())
        rclcpp::init(0, nullptr);
    auto talker = rclcpp::Node::make_shared("ros_core_early_talker");
    RCLCPP_WARN(talker->get_logger(), "said before anyone listened");

    RosCore core(core_cfg("ros_core_late_log"));
    ASSERT_TRUE(core.init(0, nullptr));
    ASSERT_TRUE(core.start());
    const auto seen = [&](const std::string& text)
    {
        for (const LogEntry& e : core.log_viewer()->snapshot())
        {
            if (e.message == text)
                return true;
        }
        return false;
    };
    EXPECT_TRUE(wait_for([&] { return seen("said before anyone listened"); }));
    RCLCPP_WARN(talker->get_logger(), "said later");
    EXPECT_TRUE(wait_for([&] { return seen("said later"); }));
}

// ---------------------------------------------------------------------------
// Topic events: discovery has one callback slot; every window listens.
// ---------------------------------------------------------------------------

TEST(RosCore, TopicEventsReachEveryListenerInOrder)
{
    RosCore core(core_cfg("ros_core_events"));
    ASSERT_TRUE(core.init(0, nullptr));

    std::vector<std::string> a;
    std::vector<std::string> b;
    core.add_topic_events_listener(
        [&](const std::vector<RosTopicEvent>& events)
        {
            for (const auto& ev : events)
                a.push_back(ev.info.name + (ev.added ? "+" : "-"));
        });
    core.add_topic_events_listener(
        [&](const std::vector<RosTopicEvent>& events)
        {
            for (const auto& ev : events)
                b.push_back(ev.info.name + (ev.added ? "+" : "-"));
        });

    core.queue_topic_event(topic_event("/one", true));
    core.queue_topic_event(topic_event("/two", false));
    core.poll();

    const std::vector<std::string> want{"/one+", "/two-"};
    EXPECT_EQ(a, want);
    EXPECT_EQ(b, want);

    core.poll();   // nothing new: no second delivery
    EXPECT_EQ(a.size(), 2u);
}

TEST(RosCore, RemovedTopicListenerIsNotCalled)
{
    RosCore core(core_cfg("ros_core_events_removed"));
    ASSERT_TRUE(core.init(0, nullptr));

    int        calls = 0;
    const auto id    = core.add_topic_events_listener([&](const auto&) { ++calls; });
    core.remove_topic_events_listener(id);

    core.queue_topic_event(topic_event("/gone", true));
    core.poll();
    EXPECT_EQ(calls, 0);
}

TEST(RosCore, ListenerMayRemoveItselfDuringPoll)
{
    RosCore core(core_cfg("ros_core_events_self_remove"));
    ASSERT_TRUE(core.init(0, nullptr));

    int      first  = 0;
    int      second = 0;
    uint64_t id     = 0;
    id              = core.add_topic_events_listener(
        [&](const auto&)
        {
            ++first;
            core.remove_topic_events_listener(id);
        });
    core.add_topic_events_listener([&](const auto&) { ++second; });

    core.queue_topic_event(topic_event("/a", true));
    core.poll();
    core.queue_topic_event(topic_event("/b", true));
    core.poll();

    EXPECT_EQ(first, 1);
    EXPECT_EQ(second, 2);
}

// ---------------------------------------------------------------------------
// Arrivals: the hub has one observer slot; every window's Topic Monitor counts.
// ---------------------------------------------------------------------------

TEST(RosCore, ArrivalsReachEveryListenerAndCountOnce)
{
    RosCore core(core_cfg("ros_core_arrivals"));
    ASSERT_TRUE(core.init(0, nullptr));
    ASSERT_TRUE(core.start());

    std::atomic<int> a{0};
    std::atomic<int> b{0};
    std::string      topic_seen;
    core.add_arrival_listener(
        [&](const std::string& topic, size_t, int64_t)
        {
            topic_seen = topic;
            ++a;
        });
    core.add_arrival_listener([&](const std::string&, size_t, int64_t) { ++b; });

    TopicConsumer consumer =
        core.bridge()->hub()->attach("/core/a", "std_msgs/msg/Float64", {.decode = false}, {});
    ASSERT_TRUE(consumer.valid());

    auto talker = rclcpp::Node::make_shared("ros_core_arrivals_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/core/a", 10);
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() == 1; }));
    pub->publish(std_msgs::msg::Float64{});

    ASSERT_TRUE(wait_for([&] { return core.total_messages() == 1; }));
    ASSERT_TRUE(wait_for([&] { return a == 1 && b == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(core.total_messages(), 1u);
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
    EXPECT_EQ(topic_seen, "/core/a");

    consumer.detach();
    core.shutdown();
}

TEST(RosCore, RemovedArrivalListenerIsNotCalled)
{
    RosCore core(core_cfg("ros_core_arrivals_removed"));
    ASSERT_TRUE(core.init(0, nullptr));
    ASSERT_TRUE(core.start());

    std::atomic<int> calls{0};
    const auto       id =
        core.add_arrival_listener([&](const std::string&, size_t, int64_t) { ++calls; });
    core.remove_arrival_listener(id);

    TopicConsumer consumer =
        core.bridge()->hub()->attach("/core/b", "std_msgs/msg/Float64", {.decode = false}, {});
    ASSERT_TRUE(consumer.valid());
    auto talker = rclcpp::Node::make_shared("ros_core_arrivals_removed_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/core/b", 10);
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() == 1; }));
    pub->publish(std_msgs::msg::Float64{});

    ASSERT_TRUE(wait_for([&] { return core.total_messages() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(calls, 0);

    consumer.detach();
    core.shutdown();
}

// ---------------------------------------------------------------------------
// The one 3D scene of the process
// ---------------------------------------------------------------------------

TEST(RosCore, SceneIsEmptyWhileOffScreen)
{
    RosCore core(core_cfg("ros_core_scene"));
    ASSERT_TRUE(core.init(0, nullptr));
    core.add_display(core.display_registry().create("grid"));
    ASSERT_EQ(core.displays().size(), 1u);

    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{.on_screen = false});
    EXPECT_EQ(core.scene().entity_count(), 0u);

    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{.on_screen = true});
    EXPECT_GT(core.scene().entity_count(), 0u);
}

TEST(RosCore, FixedFrameFollowsTheFirstTfRoot)
{
    RosCore core(core_cfg("ros_core_fixed_frame"));
    ASSERT_TRUE(core.init(0, nullptr));

    TransformStamp ts;
    ts.parent_frame = "map";
    ts.child_frame  = "odom";
    ts.qw           = 1.0;
    ts.is_static    = true;
    core.tf().buffer().inject_transform(ts);

    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{});
    EXPECT_EQ(core.fixed_frame(), "map");

    EXPECT_EQ(core.chosen_fixed_frame(), "");   // the choice of the program

    // A new root above it, and a small tree of its own beside it.
    ts.parent_frame = "earth";
    ts.child_frame  = "map";
    core.tf().buffer().inject_transform(ts);
    ts.parent_frame = "a_camera";
    ts.child_frame  = "a_lens";
    core.tf().buffer().inject_transform(ts);
    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{});
    EXPECT_EQ(core.fixed_frame(), "earth");

    core.set_fixed_frame("odom");
    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{});
    EXPECT_EQ(core.fixed_frame(), "odom");
    EXPECT_EQ(core.chosen_fixed_frame(), "odom");
    EXPECT_EQ(core.display_context(nullptr).fixed_frame, "odom");

    // Another tree: the chosen frame stays, "automatic" takes the new root.
    core.tf().buffer().clear();
    ts.parent_frame = "world";
    ts.child_frame  = "base";
    core.tf().buffer().inject_transform(ts);
    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{});
    EXPECT_EQ(core.fixed_frame(), "odom");
    core.set_fixed_frame("");
    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{});
    EXPECT_EQ(core.fixed_frame(), "world");
}

// ---------------------------------------------------------------------------
// RosPanels: one window's panels over the shared core
// ---------------------------------------------------------------------------

namespace
{

// Records what the panels ask of their window.
struct RecordingActions final : RosPanelActions
{
    std::vector<std::string> log;

    void request_select_topic(const std::string& topic, const std::string&) override
    {
        log.push_back("select " + topic);
    }
    void request_plot(const std::string& topic_field, const std::string&) override
    {
        log.push_back("plot " + topic_field);
    }
    void request_plot_field(const std::string& topic,
                            const std::string& field,
                            const std::string&) override
    {
        log.push_back("plot_field " + topic + ":" + field);
    }
    void request_plot_drop(const FieldDragPayload& payload, PlotTarget target) override
    {
        log.push_back("drop " + payload.topic_name
                      + (target == PlotTarget::NewSubplot ? " new subplot" : ""));
    }
    void request_show_panel(const char* id) override { log.push_back(std::string("show ") + id); }
    void request_show_log_time(int64_t) override { log.push_back("log_time"); }
    bool request_open_bag(const std::string& path) override
    {
        log.push_back("open " + path);
        return false;
    }
    void request_close_bag() override { log.push_back("close"); }
    bool is_favorite_topic(const std::string&) const override { return false; }
    void toggle_favorite_topic(const std::string& topic) override
    {
        log.push_back("favorite " + topic);
    }
    void request_fixed_frame(const std::string& frame) override { log.push_back("frame " + frame); }
};

// A core that runs, as a process has one.
struct RunningCore
{
    explicit RunningCore(const std::string& node) : core(core_cfg(node))
    {
        ok = core.init(0, nullptr) && core.start();
    }
    RosCore core;
    bool    ok{false};
};

size_t hub_subscriptions(RosCore& core)
{
    return core.bridge()->hub()->subscription_count();
}

}   // namespace

// A consumer that throws on the hub thread must not take the process down:
// the error reaches the handler (the plugin shows it in the Plugins panel)
// and every other consumer keeps receiving.
TEST(RosCore, ThrowingConsumerIsReportedAndOthersKeepReceiving)
{
    RunningCore rc("ros_core_throwing_consumer");
    ASSERT_TRUE(rc.ok);
    std::mutex               errors_mutex;
    std::vector<std::string> errors;
    rc.core.set_error_handler(
        [&](std::string_view, std::string_view what)
        {
            std::lock_guard<std::mutex> lock(errors_mutex);
            errors.emplace_back(what);
        });

    auto*            hub = rc.core.bridge()->hub();
    std::atomic<int> second{0};
    auto             thrower = hub->attach("/core/throw",
                               "std_msgs/msg/Float64",
                                           {},
                               [](const HubMessage&) { throw std::runtime_error("boom"); });
    auto             counter = hub->attach("/core/throw",
                               "std_msgs/msg/Float64",
                                           {},
                               [&](const HubMessage&) { ++second; });
    ASSERT_TRUE(thrower.valid());
    ASSERT_TRUE(counter.valid());

    auto talker = rclcpp::Node::make_shared("ros_core_throwing_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/core/throw", 10);
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() == 1; }));
    for (int i = 0; i < 3; ++i)
    {
        pub->publish(std_msgs::msg::Float64{});
        ASSERT_TRUE(wait_for([&] { return second.load() == i + 1; }));
    }

    std::lock_guard<std::mutex> lock(errors_mutex);
    ASSERT_FALSE(errors.empty());
    EXPECT_EQ(errors.front(), "boom");
    EXPECT_TRUE(rc.core.bridge()->is_ok());
}

// Closing a window right after it opened: the parameter editor's worker may be
// between its stop check and its wait, and must still see the stop.
TEST(RosPanels, ClosingTheParamEditorAtOnceNeverHangs)
{
    RunningCore rc("ros_panels_param_close");
    ASSERT_TRUE(rc.ok);
    auto done = std::make_shared<std::promise<void>>();
    auto wait = done->get_future();
    // Detached, so a hang fails the test instead of blocking it.
    std::thread(
        [node = rc.core.bridge()->node(), done]
        {
            for (int i = 0; i < 5000; ++i)
            {
                ParamEditorPanel panel(node);
                // Move the close across the worker's start-up.
                const auto until =
                    std::chrono::steady_clock::now() + std::chrono::microseconds(i % 100);
                while (std::chrono::steady_clock::now() < until)
                {
                }
            }
            done->set_value();
        })
        .detach();
    ASSERT_EQ(wait.wait_for(std::chrono::seconds(60)), std::future_status::ready);
}

TEST(RosPanels, ReleaseGpuFreesTheSceneImages)
{
    RunningCore rc("ros_panels_release_gpu");
    ASSERT_TRUE(rc.ok);
    RecordingActions             actions;
    RosPanels                    panels(rc.core, actions);
    scene_test::RecordingBackend backend;

    auto image    = std::make_shared<SceneImageData>();
    image->width  = 2;
    image->height = 2;
    image->rgba.assign(16, 7);
    panels.scene_images().request({next_scene_key(), 1}, image);
    panels.scene_images().sync(backend);
    ASSERT_EQ(backend.textures.size(), 1u);

    panels.release_gpu(backend);
    EXPECT_TRUE(backend.textures.empty());
    EXPECT_EQ(panels.scene_images().texture_count(), 0u);
    panels.release_gpu(backend);   // twice is harmless
    EXPECT_EQ(backend.destroyed_textures.size(), 1u);
}

#ifdef SPECTRA_ROS2_BAG
// Playing a bag brings Bag Playback in front of Topic Echo: the messages played meanwhile are
// in the list when it is looked at again.
TEST(RosPanels, AnOpenEchoPanelBehindAnotherTabStillGetsTheBagsMessages)
{
    RunningCore rc("ros_panels_echo_hidden");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        panels(rc.core, actions);
    TopicEchoPanel*  echo = panels.topic_echo_.get();
    ASSERT_NE(echo, nullptr);
    echo->set_topic("/odom", "nav_msgs/msg/Odometry");
    echo->set_bag_echo_mode(true);

    panels.set_echo_open(true);
    echo->shown_ = true;
    panels.poll(100.0, 0.016f);
    ASSERT_EQ(panels.bag_topics_wanted().size(), 1u);
    panels.poll(200.0, 0.016f);   // not drawn for a long time
    ASSERT_EQ(panels.bag_topics_wanted().size(), 1u);
    EXPECT_EQ(panels.bag_topics_wanted()[0].name, "/odom");

    // Closed, it needs none.
    panels.set_echo_open(false);
    panels.poll(300.0, 0.016f);
    EXPECT_TRUE(panels.bag_topics_wanted().empty());

    // A live topic is not subscribed for a panel that nobody sees.
    echo->set_bag_echo_mode(false);
    panels.set_echo_open(true);
    echo->shown_ = true;
    panels.poll(400.0, 0.016f);
    EXPECT_TRUE(echo->wanted());
    panels.poll(500.0, 0.016f);
    EXPECT_FALSE(echo->wanted());
}
#endif

// The canvas painted its rough preview over the scene that render_scene() draws.
TEST(RosPanels, TheCanvasLeavesTheSceneToTheRenderer)
{
    RunningCore rc("ros_panels_scene_canvas");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        panels(rc.core, actions);

    const SceneCanvasPaint paint = panels.scene_viewport().canvas_paint();
    EXPECT_FALSE(paint.opaque_window_bg);
    EXPECT_FALSE(paint.fill_canvas_background);
    EXPECT_FALSE(paint.draw_preview_geometry);
}

// "Plot in current axes" / "Plot in new subplot" of the topic and field menus
// only note the request; nothing took it, so both items did nothing.
TEST(RosPanels, PlotChosenInAContextMenuReachesTheWindow)
{
    RunningCore rc("ros_panels_menu_plot");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        panels(rc.core, actions);

    const auto choose = [&](const char* topic, PlotTarget target)
    {
        // What draw_context_menu_items() does when an item is clicked.
        FieldDragDrop& menu              = panels.drag_drop();
        menu.pending_payload_.topic_name = topic;
        menu.pending_target_             = target;
        menu.pending_                    = true;
    };
    choose("/imu", PlotTarget::CurrentAxes);
    panels.poll(1.0, 0.02f);
    choose("/odom", PlotTarget::NewSubplot);
    panels.poll(1.02, 0.02f);
    panels.poll(1.04, 0.02f);   // once only
    EXPECT_EQ(actions.log, (std::vector<std::string>{"drop /imu", "drop /odom new subplot"}));
}

TEST(RosPanels, TopicMonitorSubscribesOnlyTheRowsOnScreen)
{
    RunningCore rc("ros_panels_monitors");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        panels(rc.core, actions);
    RosLivePlots     plots(rc.core, 0);

    auto talker = rclcpp::Node::make_shared("ros_panels_monitors_talker");
    auto temp   = talker->create_publisher<std_msgs::msg::Float64>("/mon/temp", 10);
    auto hidden = talker->create_publisher<std_msgs::msg::Float64>("/mon/hidden", 10);
    auto image  = talker->create_publisher<sensor_msgs::msg::Image>("/mon/image", 10);

    const std::vector<MonitoredTopic> rows{{"/mon/temp", "std_msgs/msg/Float64"},
                                           {"/mon/image", "sensor_msgs/msg/Image"}};
    double                            now  = 10.0;
    const auto                        show = [&](double seconds, std::vector<MonitoredTopic> r)
    {
        for (const double end = now + seconds; now < end; now += 0.05)
        {
            panels.topic_list().shown_topics_ = r;
            panels.update_topic_monitors(now);
        }
    };
    const auto subscribers = [&](const auto& pub, size_t want)
    { return wait_for([&] { return pub->get_subscription_count() == want; }); };

    show(1.0, rows);
    EXPECT_TRUE(subscribers(temp, 1));
    EXPECT_TRUE(subscribers(hidden, 0));
    EXPECT_TRUE(subscribers(image, 0));
    EXPECT_EQ(panels.topic_rate_state("/mon/temp", rows[0].type), TopicRateState::Measured);
    EXPECT_EQ(panels.topic_rate_state("/mon/hidden", rows[0].type), TopicRateState::NotMeasured);
    EXPECT_EQ(panels.topic_rate_state("/mon/image", rows[1].type), TopicRateState::LargeType);

    // Plotting the topic uses the same subscription, and a message counts once.
    ASSERT_TRUE(wait_for(
        [&]
        {
            rc.core.discovery()->refresh();
            return !rc.core.topic_type("/mon/temp").empty();
        }));
    spectra::Figure      fig;
    std::string          error;
    spectra::LineSeries* line = plots.plot("/mon/temp", "data", fig.subplot(1, 1, 1), error);
    ASSERT_NE(line, nullptr) << error;
    EXPECT_EQ(hub_subscriptions(rc.core), 1u);
    temp->publish(std_msgs::msg::Float64{});
    ASSERT_TRUE(wait_for([&] { return rc.core.total_messages() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(rc.core.total_messages(), 1u);
    EXPECT_EQ(panels.topic_list().stats_for("/mon/temp").total_messages, 1u);

    // A large topic is measured once the user asks for it.
    panels.monitor_policy_.set_requested("/mon/image", true);
    show(1.0, rows);
    EXPECT_TRUE(subscribers(image, 1));

    // Off screen: the monitors go after the grace period, the plot keeps its topic.
    show(4.0, {});
    EXPECT_TRUE(subscribers(image, 0));
    EXPECT_TRUE(panels.topic_monitors_.empty());
    EXPECT_EQ(hub_subscriptions(rc.core), 1u);
    plots.release(line->instance_id());
    EXPECT_TRUE(subscribers(temp, 0));
}

TEST(RosPanels, TwoWindowsHaveTheirOwnPanels)
{
    RunningCore rc("ros_panels_own");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        a(rc.core, actions);
    RosPanels        b(rc.core, actions);

    EXPECT_NE(&a.topic_list(), &b.topic_list());
    EXPECT_NE(&a.scene_viewport(), &b.scene_viewport());
    EXPECT_NE(&a.scene_images(), &b.scene_images());
    EXPECT_NE(&a.tf_tree(), &b.tf_tree());
}

TEST(RosPanels, TfTreeShowsTheCoreFrames)
{
    RunningCore rc("ros_panels_tf");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        a(rc.core, actions);
    RosPanels        b(rc.core, actions);

    TransformStamp ts;
    ts.parent_frame = "map";
    ts.child_frame  = "base_link";
    ts.qw           = 1.0;
    rc.core.tf().buffer().inject_transform(ts);

    EXPECT_TRUE(a.tf_tree().has_frame("base_link"));
    EXPECT_TRUE(b.tf_tree().has_frame("base_link"));
    EXPECT_FALSE(a.tf_tree().owns_listener());
}

TEST(RosPanels, TwoWindowsShareOneEchoSubscription)
{
    RunningCore rc("ros_panels_echo");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        a(rc.core, actions);
    RosPanels        b(rc.core, actions);

    auto talker = rclcpp::Node::make_shared("ros_panels_echo_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/mw/x", 10);

    for (RosPanels* p : {&a, &b})
    {
        p->show_topic("/mw/x", "std_msgs/msg/Float64");
        p->topic_echo()->note_shown();
        p->poll(1.0, 1.0f / 60.0f);
    }
    ASSERT_TRUE(a.topic_echo()->is_subscribed());
    ASSERT_TRUE(b.topic_echo()->is_subscribed());
    EXPECT_EQ(hub_subscriptions(rc.core), 1u);
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() == 1; }));

    pub->publish(std_msgs::msg::Float64{});
    EXPECT_TRUE(wait_for([&] { return a.topic_echo()->total_received() == 1; }));
    EXPECT_TRUE(wait_for([&] { return b.topic_echo()->total_received() == 1; }));
}

TEST(RosPanels, ClosingOneWindowKeepsTheOther)
{
    RunningCore rc("ros_panels_close");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    auto             a = std::make_unique<RosPanels>(rc.core, actions);
    auto             b = std::make_unique<RosPanels>(rc.core, actions);

    auto talker = rclcpp::Node::make_shared("ros_panels_close_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/mw/y", 10);
    for (RosPanels* p : {a.get(), b.get()})
    {
        p->show_topic("/mw/y", "std_msgs/msg/Float64");
        p->topic_echo()->note_shown();
        p->poll(1.0, 1.0f / 60.0f);
    }
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() == 1; }));

    a.reset();   // window A closes
    EXPECT_TRUE(rc.core.bridge()->is_ok());
    EXPECT_TRUE(b->topic_echo()->is_subscribed());
    EXPECT_EQ(hub_subscriptions(rc.core), 1u);

    pub->publish(std_msgs::msg::Float64{});
    EXPECT_TRUE(wait_for([&] { return b->topic_echo()->total_received() == 1; }));
    EXPECT_TRUE(wait_for([&] { return b->topic_list().stats_for("/mw/y").total_messages == 1; }));

    // Not shown any more: after the grace period nothing subscribes the topic.
    b->poll(5.0, 1.0f / 60.0f);
    EXPECT_TRUE(wait_for([&] { return pub->get_subscription_count() == 0; }));
    EXPECT_EQ(hub_subscriptions(rc.core), 0u);
}

TEST(RosPanels, MonitorOfOneWindowOutlivesTheOther)
{
    RunningCore rc("ros_panels_monitor_mw");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    auto             a = std::make_unique<RosPanels>(rc.core, actions);
    auto             b = std::make_unique<RosPanels>(rc.core, actions);

    auto talker = rclcpp::Node::make_shared("ros_panels_monitor_mw_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/mw/t", 10);

    // Shown in window a long enough to be measured; window b shows nothing.
    for (double now = 1.0; now < 1.5; now += 0.05)
    {
        a->topic_list().shown_topics_ = {{"/mw/t", "std_msgs/msg/Float64"}};
        a->poll(now, 0.05f);
        b->poll(now, 0.05f);
    }
    ASSERT_TRUE(wait_for([&] { return pub->get_subscription_count() == 1; }));

    b.reset();
    EXPECT_EQ(hub_subscriptions(rc.core), 1u);
    a.reset();
    EXPECT_EQ(hub_subscriptions(rc.core), 0u);
    EXPECT_TRUE(wait_for([&] { return pub->get_subscription_count() == 0; }));
}

// A window closing while its Diagnostics panel handles a message waits for it.
TEST(RosPanels, ClosingAWindowWaitsForItsDiagnosticsCallback)
{
    RunningCore rc("ros_panels_diag_close");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    auto             a = std::make_unique<RosPanels>(rc.core, actions);

    // Diagnostics still arrive through the gated callback.
    auto talker = rclcpp::Node::make_shared("ros_panels_diag_close_talker");
    auto pub = talker->create_publisher<diagnostic_msgs::msg::DiagnosticArray>("/diagnostics", 10);
    diagnostic_msgs::msg::DiagnosticArray msg;
    msg.status.resize(1);
    msg.status[0].name  = "motor";
    msg.status[0].level = diagnostic_msgs::msg::DiagnosticStatus::WARN;
    ASSERT_TRUE(wait_for(
        [&]
        {
            pub->publish(msg);
            a->diagnostics().poll();
            return a->diagnostics().model().components.count("motor") > 0;
        }));

    // The executor is inside the callback when the window closes.
    const std::shared_ptr<CallbackGate> gate = a->diagnostics().gate_;
    ASSERT_TRUE(gate);
    ASSERT_TRUE(gate->enter());
    auto closed = std::async(std::launch::async, [&] { a.reset(); });
    EXPECT_EQ(closed.wait_for(std::chrono::milliseconds(200)), std::future_status::timeout);
    gate->leave();
    EXPECT_EQ(closed.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_FALSE(gate->enter());   // no call starts afterwards
}

// A window closing during a parameter refresh stops it; nothing reaches the panel later.
TEST(RosPanels, ClosingAWindowStopsAParameterRefresh)
{
    RunningCore rc("ros_panels_param_close");
    ASSERT_TRUE(rc.ok);
    RecordingActions  actions;
    auto              a = std::make_unique<RosPanels>(rc.core, actions);
    std::atomic<bool> done{false};
    a->param_editor().set_on_refresh_done([&](bool) { done = true; });
    a->param_editor().set_target_node("/ros_panels_no_such_node");
    a->param_editor().refresh();   // waits about 2 s for a service that never comes

    const auto t0 = std::chrono::steady_clock::now();
    a.reset();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    EXPECT_FALSE(done);
}

// Displays keep the image store of the window that refreshed the scene last.
TEST(RosPanels, ClosingAWindowForgetsItsSceneImages)
{
    RunningCore rc("ros_panels_images");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    auto             a = std::make_unique<RosPanels>(rc.core, actions);
    auto             b = std::make_unique<RosPanels>(rc.core, actions);
    rc.core.add_display(rc.core.display_registry().create("image"));
    ASSERT_EQ(rc.core.displays().size(), 1u);

    RosSceneFrame frame;
    frame.images = &a->scene_images();
    rc.core.refresh_scene(1.0f / 60.0f, frame);
    ASSERT_EQ(rc.core.displays().front()->images(), &a->scene_images());

    b.reset();   // another window's store stays
    EXPECT_EQ(rc.core.displays().front()->images(), &a->scene_images());
    a.reset();
    EXPECT_EQ(rc.core.displays().front()->images(), nullptr);
}

// A robot that is running is not changed before the user says so.
TEST(RosPanels, ParametersAreStagedAtFirst)
{
    RunningCore rc("ros_panels_param_staged");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        panels(rc.core, actions);
    EXPECT_FALSE(panels.param_editor().live_edit());
}

TEST(RosPanels, RequestsGoToTheActions)
{
    RunningCore rc("ros_panels_actions");
    ASSERT_TRUE(rc.ok);
    RecordingActions actions;
    RosPanels        panels(rc.core, actions);

    GraphNode topic_node;
    topic_node.kind = GraphNodeKind::Topic;
    topic_node.id   = "/graph/topic";
    panels.node_graph().activate_cb_(topic_node);
    panels.topic_stats().plot_cb_("/stats/topic");
    panels.topic_stats().echo_cb_("/stats/echo");
    panels.bag_info().open_req_cb_("/tmp/some.bag");

    const std::vector<std::string> want{"plot /graph/topic",
                                        "plot /stats/topic",
                                        "select /stats/echo",
                                        "show ros.topic_echo",
                                        "open /tmp/some.bag"};
    EXPECT_EQ(actions.log, want);
}

#ifdef SPECTRA_USE_IMGUI
TEST(RosPanels, ListsTheSpectraRosPanelIds)
{
    std::vector<std::string> ids;
    for (const RosPanels::PanelSpec& spec : RosPanels::panel_specs())
        ids.push_back(spec.id);
    const std::vector<std::string> want{"ros.topic_list",
                                        "ros.topic_echo",
                                        "ros.topic_stats",
                                        "ros.bag_info",
                                        "ros.bag_playback",
                                        "ros.log_viewer",
                                        "ros.diagnostics",
                                        "ros.node_graph",
                                        "ros.displays",
                                        "ros.scene_viewport",
                                        "ros.inspector",
                                        "ros.tf_tree",
                                        "ros.param_editor",
                                        "ros.service_caller"};
    EXPECT_EQ(ids, want);
}
#endif
