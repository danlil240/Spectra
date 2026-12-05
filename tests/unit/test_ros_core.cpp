// Unit tests for RosCore (the ROS state one process shares between windows)
// and RosPanels (one window's ROS panels over it).
//
// Needs a ROS 2 runtime: the tests create nodes, publish and subscribe.

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/float64.hpp>

#define private public
#include "ros_core.hpp"
#undef private

#include "display/grid_display.hpp"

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
    const auto id = core.add_arrival_listener([&](const std::string&, size_t, int64_t) { ++calls; });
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

    core.set_fixed_frame("odom");
    core.refresh_scene(1.0f / 60.0f, RosSceneFrame{});
    EXPECT_EQ(core.fixed_frame(), "odom");
    EXPECT_EQ(core.display_context(nullptr).fixed_frame, "odom");
}
