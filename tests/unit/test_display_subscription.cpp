// How the 3D displays and the TF listener take their topics: when callbacks end, which
// publishers they can hear, and what a display says about itself.
//
// Needs a ROS 2 runtime: the tests publish and subscribe.

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>
#include <std_msgs/msg/string.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "display/display_state.hpp"
#include "display/display_subscription.hpp"
#include "display/message_age.hpp"
#include "display/pointcloud_display.hpp"
#include "tf/tf_listener.hpp"
#include "topic_discovery.hpp"

using namespace spectra::adapters::ros2;
using namespace std::chrono_literals;

namespace
{

using String = std_msgs::msg::String;

// A node that an executor thread spins, as in the application.
class DisplayTopics : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        rclcpp::init(0, nullptr);
        node_      = std::make_shared<rclcpp::Node>("display_topics");
        publisher_ = std::make_shared<rclcpp::Node>("display_topics_publisher");
        discovery_ = std::make_unique<TopicDiscovery>(node_);
        executor_  = std::make_unique<rclcpp::executors::SingleThreadedExecutor>();
        executor_->add_node(node_);
        spin_ = std::thread([this] { executor_->spin(); });
        while (!executor_->is_spinning())   // cancel() before that would be lost
            std::this_thread::sleep_for(1ms);
    }
    void TearDown() override
    {
        executor_->cancel();
        spin_.join();
        executor_.reset();
        discovery_.reset();
        publisher_.reset();
        node_.reset();
        rclcpp::shutdown();
    }

    // Repeats `step` until `done`, for at most eight seconds.
    static bool until(const std::function<bool()>& done, const std::function<void()>& step)
    {
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        while (!done())
        {
            if (std::chrono::steady_clock::now() > deadline)
                return false;
            step();
            std::this_thread::sleep_for(20ms);
        }
        return true;
    }

    // Subscribes to a String topic that a publisher offers already.
    template <typename Fn>
    bool subscribe(DisplaySubscription& subscription, const std::string& topic, Fn on_message)
    {
        subscription.enable(node_);
        return until([&] { return subscription.active(); },
                     [&]
                     {
                         discovery_->refresh();
                         if (subscription.due(discovery_.get(), topic, {"std_msgs/msg/String"}))
                             subscription.subscribe<String>(topic, 10, on_message);
                     });
    }

    std::shared_ptr<rclcpp::Node>                              node_;
    std::shared_ptr<rclcpp::Node>                              publisher_;
    std::unique_ptr<TopicDiscovery>                            discovery_;
    std::unique_ptr<rclcpp::executors::SingleThreadedExecutor> executor_;
    std::thread                                                spin_;
};

tf2_msgs::msg::TFMessage one_transform(const std::string& child)
{
    tf2_msgs::msg::TFMessage message;
    message.transforms.resize(1);
    auto& transform                = message.transforms.front();
    transform.header.frame_id      = "map";
    transform.header.stamp.sec     = 100;
    transform.child_frame_id       = child;
    transform.transform.rotation.w = 1.0;
    return message;
}

}   // namespace

// What a display frees right after close() is not in use any more.
TEST_F(DisplayTopics, CloseWaitsForTheRunningCallbackAndEndsTheRest)
{
    auto                pub = publisher_->create_publisher<String>("/close_waits", 10);
    std::atomic<int>    started{0};
    std::atomic<int>    finished{0};
    DisplaySubscription subscription;
    ASSERT_TRUE(subscribe(subscription,
                          "/close_waits",
                          [&](const String::ConstSharedPtr&)
                          {
                              ++started;
                              std::this_thread::sleep_for(200ms);
                              ++finished;
                          }));
    ASSERT_TRUE(until([&] { return started > finished; }, [&] { pub->publish(String{}); }));

    subscription.close();
    const int at_close = finished;
    EXPECT_EQ(started, at_close);

    for (int i = 0; i < 10; ++i)
    {
        pub->publish(String{});
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_EQ(started, at_close);
}

// Converting a large message takes long.
TEST_F(DisplayTopics, ABusyDisplayHoldsUpNeitherTfNorAnotherDisplay)
{
    auto big   = publisher_->create_publisher<String>("/busy", 10);
    auto small = publisher_->create_publisher<String>("/quick", 10);
    auto tf_pub =
        publisher_->create_publisher<tf2_msgs::msg::TFMessage>("/tf", rclcpp::QoS(10).reliable());
    std::atomic<bool>   busy{false};
    std::atomic<bool>   release{false};
    std::atomic<int>    quick_messages{0};
    DisplaySubscription slow;
    DisplaySubscription quick;
    TfListener          tf;
    tf.set_node(node_);
    tf.start();
    ASSERT_TRUE(subscribe(slow,
                          "/busy",
                          [&](const String::ConstSharedPtr&)
                          {
                              busy = true;
                              for (int i = 0; i < 2500 && !release; ++i)
                                  std::this_thread::sleep_for(10ms);
                          }));
    ASSERT_TRUE(
        subscribe(quick, "/quick", [&](const String::ConstSharedPtr&) { ++quick_messages; }));
    ASSERT_TRUE(until([&] { return busy.load(); }, [&] { big->publish(String{}); }));

    quick_messages = 0;
    EXPECT_TRUE(until([&] { return quick_messages > 0; }, [&] { small->publish(String{}); }));
    EXPECT_TRUE(until([&] { return tf.buffer().has_frame("base"); },
                      [&] { tf_pub->publish(one_transform("base")); }));
    release = true;
    slow.close();
    quick.close();
    tf.stop();
}

TEST_F(DisplayTopics, AMessageThatFailsIsNamedInTheStatus)
{
    auto                pub = publisher_->create_publisher<String>("/fails", 10);
    DisplaySubscription subscription;
    ASSERT_TRUE(subscribe(subscription,
                          "/fails",
                          [](const String::ConstSharedPtr& message)
                          {
                              if (message->data == "bad")
                                  throw std::runtime_error("no such encoding");
                          }));
    const auto state = [&]
    {
        DisplayFacts facts;
        facts.has_data = true;
        subscription.describe(facts);
        return display_state(facts);
    };
    String bad;
    bad.data = "bad";
    EXPECT_TRUE(
        until([&] { return state().status == DisplayStatus::Error; }, [&] { pub->publish(bad); }));
    EXPECT_NE(state().text.find("no such encoding"), std::string::npos) << state().text;
    EXPECT_TRUE(until([&] { return state().status == DisplayStatus::Ok; },
                      [&] { pub->publish(String{}); }));
}

// Displays that come and go while clouds arrive.  Run it with the address sanitizer: without
// it, a callback that outlives its display often goes unnoticed.
TEST_F(DisplayTopics, DisplaysMayGoWhileMessagesArrive)
{
    sensor_msgs::msg::PointCloud2 cloud;
    cloud.header.frame_id = "map";
    cloud.height          = 1;
    cloud.width           = 100'000;
    cloud.point_step      = 12;
    cloud.row_step        = cloud.width * cloud.point_step;
    cloud.data.resize(cloud.row_step);
    for (const char* axis : {"x", "y", "z"})
    {
        sensor_msgs::msg::PointField field;
        field.name     = axis;
        field.offset   = 4 * static_cast<uint32_t>(cloud.fields.size());
        field.datatype = sensor_msgs::msg::PointField::FLOAT32;
        field.count    = 1;
        cloud.fields.push_back(field);
    }
    auto pub = publisher_->create_publisher<sensor_msgs::msg::PointCloud2>("/come_and_go",
                                                                           rclcpp::SensorDataQoS());
    std::atomic<bool> stop{false};
    std::thread       feeder(
        [&]
        {
            while (!stop)
            {
                pub->publish(cloud);
                std::this_thread::sleep_for(2ms);
            }
        });

    ASSERT_TRUE(until([&] { return !discovery_->topic("/come_and_go").types.empty(); },
                      [&] { discovery_->refresh(); }));
    TfBuffer       tf;
    DisplayContext context;
    context.fixed_frame     = "map";
    context.tf_buffer       = &tf;
    context.topic_discovery = discovery_.get();
    context.node            = node_;
    int shown               = 0;
    for (int i = 0; i < 20; ++i)
    {
        PointCloudDisplay display;
        display.set_topic("/come_and_go");
        display.on_enable(context);
        shown += until([&] { return display.latest_frame() != nullptr; },
                       [&] { display.on_update(0.016f); });
        // As the panel does: destroyed while the next message is on its way.
        display.on_destroy();
    }
    stop = true;
    feeder.join();
    EXPECT_EQ(shown, 20);
}

TEST_F(DisplayTopics, ALatchedCloudReachesALaterDisplay)
{
    auto pub = publisher_->create_publisher<sensor_msgs::msg::PointCloud2>(
        "/latched_cloud",
        rclcpp::QoS(1).reliable().transient_local());
    sensor_msgs::msg::PointCloud2 cloud;
    cloud.header.frame_id = "map";
    cloud.height          = 1;
    cloud.width           = 1;
    cloud.point_step      = 12;
    cloud.row_step        = 12;
    cloud.data.resize(12);
    for (const char* axis : {"x", "y", "z"})
    {
        sensor_msgs::msg::PointField field;
        field.name     = axis;
        field.offset   = 4 * static_cast<uint32_t>(cloud.fields.size());
        field.datatype = sensor_msgs::msg::PointField::FLOAT32;
        field.count    = 1;
        cloud.fields.push_back(field);
    }
    pub->publish(cloud);

    TfBuffer          tf;
    PointCloudDisplay display;
    display.set_topic("/latched_cloud");
    DisplayContext context;
    context.fixed_frame     = "map";
    context.tf_buffer       = &tf;
    context.topic_discovery = discovery_.get();
    context.node            = node_;
    display.on_enable(context);
    EXPECT_TRUE(until([&] { return display.latest_frame() != nullptr; },
                      [&]
                      {
                          discovery_->refresh();
                          display.on_update(0.016f);
                      }));
    display.on_destroy();
}

// A new topic is known before the QoS of its publishers is.
TEST_F(DisplayTopics, AsksForMoreOnceThePublishersAreKnown)
{
    const std::string topic = "/starts_later";
    auto              pub = publisher_->create_publisher<String>(topic, rclcpp::QoS(5).reliable());
    const auto        offered = [&] { return discovery_->topic(topic).publisher_qos; };
    ASSERT_TRUE(until([&] { return !offered().empty(); }, [&] { discovery_->refresh(); }));

    DisplayQos qos;
    DisplayQos sensor(true);
    EXPECT_EQ(qos.choose({}, 1).reliability(), rclcpp::ReliabilityPolicy::BestEffort);
    sensor.choose({}, 1);
    std::this_thread::sleep_for(DisplayQos::kCheckPeriod + 20ms);
    EXPECT_TRUE(qos.outdated(discovery_.get(), topic));
    EXPECT_FALSE(sensor.outdated(discovery_.get(), topic));   // wants no more

    EXPECT_EQ(qos.choose(offered(), 1).reliability(), rclcpp::ReliabilityPolicy::Reliable);
    std::this_thread::sleep_for(DisplayQos::kCheckPeriod + 20ms);
    EXPECT_FALSE(qos.outdated(discovery_.get(), topic));
}

TEST_F(DisplayTopics, FollowsThePublishersAsDiscoverySeesThem)
{
    auto reliable = publisher_->create_publisher<String>("/changes", rclcpp::QoS(5).reliable());
    std::atomic<int>    messages{0};
    DisplaySubscription subscription;
    ASSERT_TRUE(until([&] { return !discovery_->topic("/changes").publisher_qos.empty(); },
                      [&] { discovery_->refresh(); }));
    ASSERT_TRUE(
        subscribe(subscription, "/changes", [&](const String::ConstSharedPtr&) { ++messages; }));

    // A reliable subscription gets nothing from this one.
    reliable.reset();
    auto best_effort =
        publisher_->create_publisher<String>("/changes", rclcpp::QoS(5).best_effort());
    messages = 0;
    EXPECT_TRUE(until(
        [&] { return messages > 0; },
        [&]
        {
            discovery_->refresh();
            if (subscription.due(discovery_.get(), "/changes", {"std_msgs/msg/String"}))
                subscription.subscribe<String>("/changes",
                                               10,
                                               [&](const String::ConstSharedPtr&) { ++messages; });
            best_effort->publish(String{});
        }));
    subscription.close();
}

TEST_F(DisplayTopics, AWrongTypeIsNamedInTheStatus)
{
    auto              pub = publisher_->create_publisher<String>("/not_a_cloud", 1);
    PointCloudDisplay display;
    display.set_topic("/not_a_cloud");
    DisplayContext context;
    context.topic_discovery = discovery_.get();
    context.node            = node_;
    display.on_enable(context);
    EXPECT_TRUE(until([&] { return display.status() == DisplayStatus::Error; },
                      [&]
                      {
                          discovery_->refresh();
                          display.on_update(0.016f);
                      }));
    EXPECT_NE(display.status_text().find("std_msgs/msg/String"), std::string::npos)
        << display.status_text();
    display.on_destroy();
}

TEST_F(DisplayTopics, TfFromABestEffortPublisherArrives)
{
    auto pub =
        publisher_->create_publisher<tf2_msgs::msg::TFMessage>("/tf",
                                                               rclcpp::QoS(10).best_effort());
    TfListener tf;
    tf.set_node(node_);
    tf.start();
    EXPECT_TRUE(until([&] { return tf.buffer().has_frame("base"); },
                      [&]
                      {
                          tf.check_publishers();
                          tf.update();
                          pub->publish(one_transform("base"));
                      }));
    tf.stop();
}

TEST_F(DisplayTopics, StaticFramesComeBackAfterClear)
{
    auto pub = publisher_->create_publisher<tf2_msgs::msg::TFMessage>(
        "/tf_static",
        rclcpp::QoS(1).reliable().transient_local());
    pub->publish(one_transform("camera"));

    TfListener tf;
    tf.set_node(node_);
    tf.start();
    const auto has_camera = [&] { return tf.buffer().has_frame("camera"); };
    ASSERT_TRUE(until(has_camera, [] {}));
    tf.clear();
    EXPECT_TRUE(until(has_camera, [] {}));
    tf.stop();
}

TEST(MessageAge, SilenceIsMeasuredAgainstTheUsualInterval)
{
    constexpr int64_t kSecond = 1'000'000'000;
    MessageAge        fast;
    MessageAge        slow;
    for (int64_t i = 0; i <= 20; ++i)
    {
        fast.arrived(i * kSecond / 10);
        slow.arrived(i * kSecond * 3);
    }
    EXPECT_FALSE(fast.silent_for(3 * kSecond).has_value());
    ASSERT_TRUE(fast.silent_for(5 * kSecond).has_value());
    EXPECT_DOUBLE_EQ(*fast.silent_for(5 * kSecond), 3.0);
    EXPECT_FALSE(slow.silent_for(70 * kSecond).has_value());
    EXPECT_TRUE(slow.silent_for(80 * kSecond).has_value());

    MessageAge once;
    once.arrived(0);
    EXPECT_FALSE(once.silent_for(1000 * kSecond).has_value());
}

TEST(DisplayStateOf, TheWorstProblemIsShown)
{
    DisplayFacts facts;
    facts.expected     = "image";
    facts.has_data     = true;
    facts.summary      = "640x480 rgb8";
    facts.silent_for   = 7.0;
    facts.pose_problem = "No transform from camera to map";
    EXPECT_EQ(display_state(facts).text, "No transform from camera to map");

    facts.pose_problem.clear();
    EXPECT_EQ(display_state(facts).text, "No data for 7 s (640x480 rgb8)");
    EXPECT_EQ(display_state(facts).status, DisplayStatus::Warn);

    facts.data_unusable = true;
    facts.data_problem  = "Unsupported image encoding";
    facts.pose_problem  = "No transform from camera to map";
    EXPECT_EQ(display_state(facts).text, "Unsupported image encoding");
    EXPECT_EQ(display_state(facts).status, DisplayStatus::Error);

    facts.wrong_type           = true;
    facts.subscription_problem = "Incompatible topic type: std_msgs/msg/String";
    EXPECT_EQ(display_state(facts).text, "Incompatible topic type: std_msgs/msg/String");
}
