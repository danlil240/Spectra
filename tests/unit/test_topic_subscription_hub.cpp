// Unit tests for TopicSubscriptionHub: one subscription and one deserialization per topic,
// whoever reads it.
//
// They need a sourced ROS 2 workspace.  A talker node publishes from its own thread, the way
// another process would.

#include "expression_series.hpp"
#include "message_introspector.hpp"
#include "ros2_bridge.hpp"
#include "ros_plot_manager.hpp"
#include "subplot_manager.hpp"
#include "topic_subscription_hub.hpp"
#include "ui/topic_echo_panel.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <std_msgs/msg/float64.hpp>

using namespace spectra::adapters::ros2;
using namespace std::chrono_literals;

namespace
{

constexpr const char* kFloat64 = "std_msgs/msg/Float64";
constexpr const char* kImu     = "sensor_msgs/msg/Imu";

template <typename Pred>
bool wait_until(Pred pred, std::chrono::milliseconds timeout = 5000ms)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (pred())
            return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

double value_of(const HubMessage& m)
{
    return static_cast<const std_msgs::msg::Float64*>(m.data)->data;
}

std_msgs::msg::Float64 float64(double v)
{
    std_msgs::msg::Float64 m;
    m.data = v;
    return m;
}

class RclcppEnvironment : public ::testing::Environment
{
   public:
    void SetUp() override
    {
        if (!rclcpp::ok())
            rclcpp::init(0, nullptr);
    }
    void TearDown() override
    {
        if (rclcpp::ok())
            rclcpp::shutdown();
    }
};

class TopicSubscriptionHubTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        static int        counter = 0;
        const std::string id      = std::to_string(counter++);
        prefix_                   = "/hub_test_" + id;
        node_                     = rclcpp::Node::make_shared("hub_test_node_" + id);
        talker_                   = rclcpp::Node::make_shared("hub_test_talker_" + id);
        hub_                      = std::make_unique<TopicSubscriptionHub>(node_);
        hub_->start();
    }

    void TearDown() override
    {
        hub_.reset();
        node_.reset();
        talker_.reset();
    }

    std::string name(const char* leaf) const { return prefix_ + "/" + leaf; }

    rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr publisher(const std::string& topic,
                                                                   const rclcpp::QoS& qos)
    {
        auto pub = talker_->create_publisher<std_msgs::msg::Float64>(topic, qos);
        // The hub picks its QoS from what discovery knows.
        EXPECT_TRUE(wait_until([&] { return node_->count_publishers(topic) >= 1; }));
        return pub;
    }

    uint64_t received(const std::string& topic) const
    {
        const auto s = hub_->subscription(topic);
        return s ? s->received_count() : 0;
    }

    std::string                           prefix_;
    rclcpp::Node::SharedPtr               node_;
    rclcpp::Node::SharedPtr               talker_;
    std::unique_ptr<TopicSubscriptionHub> hub_;
};

}   // namespace

// ===========================================================================
// Sharing
// ===========================================================================

TEST_F(TopicSubscriptionHubTest, ConsumersShareOneSubscriptionAndOneDecode)
{
    const std::string topic = name("shared");
    auto              pub   = publisher(topic, rclcpp::QoS(100).reliable());

    constexpr int              kConsumers = 5;
    constexpr int              kMessages  = 20;
    std::atomic<int>           calls{0};
    std::atomic<int>           wrong{0};
    std::vector<TopicConsumer> consumers;
    for (int i = 0; i < kConsumers; ++i)
    {
        consumers.push_back(hub_->attach(topic,
                                         kFloat64,
                                         {},
                                         [&](const HubMessage& m)
                                         {
                                             if (!m.data || value_of(m) != 4.5 || m.replayed)
                                                 ++wrong;
                                             ++calls;
                                         }));
        ASSERT_TRUE(consumers.back().valid());
    }

    EXPECT_EQ(hub_->subscription_count(), 1u);
    EXPECT_EQ(hub_->subscription(topic)->consumer_count(), static_cast<size_t>(kConsumers));
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
    EXPECT_EQ(talker_->count_subscribers(topic), 1u);

    for (int i = 0; i < kMessages; ++i)
        pub->publish(float64(4.5));
    EXPECT_TRUE(wait_until([&] { return calls.load() == kConsumers * kMessages; }));

    EXPECT_EQ(wrong.load(), 0);
    EXPECT_EQ(hub_->subscription(topic)->received_count(), static_cast<uint64_t>(kMessages));
    EXPECT_EQ(hub_->subscription(topic)->decoded_count(), static_cast<uint64_t>(kMessages));
}

TEST_F(TopicSubscriptionHubTest, SubscriptionGoesAwayWithTheLastHandle)
{
    const std::string topic = name("refcount");
    auto              pub   = publisher(topic, rclcpp::QoS(10));

    TopicConsumer a = hub_->attach(topic, kFloat64, {}, {});
    {
        TopicConsumer b = hub_->attach(topic, kFloat64, {}, {});
        ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() == 1; }));
        EXPECT_TRUE(a.detach());
        EXPECT_FALSE(a.valid());
        EXPECT_TRUE(hub_->has_subscription(topic));
    }
    EXPECT_FALSE(hub_->has_subscription(topic));
    EXPECT_EQ(hub_->subscription_count(), 0u);
    EXPECT_TRUE(wait_until([&] { return pub->get_subscription_count() == 0; }));
}

TEST_F(TopicSubscriptionHubTest, RawConsumersNeverDecode)
{
    const std::string   topic = name("raw");
    auto                pub   = publisher(topic, rclcpp::QoS(10).reliable());
    std::atomic<size_t> bytes{0};
    std::atomic<bool>   had_data{false};
    const TopicConsumer raw = hub_->attach(topic,
                                           kFloat64,
                                           {.decode = false},
                                           [&](const HubMessage& m)
                                           {
                                               had_data = m.data != nullptr;
                                               bytes    = m.bytes();
                                           });
    // A consumer that only keeps the subscription alive.
    const TopicConsumer monitor = hub_->attach(topic, kFloat64, {.decode = false}, {});
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));

    pub->publish(float64(1.0));
    ASSERT_TRUE(wait_until([&] { return bytes.load() > 0; }));
    EXPECT_FALSE(had_data.load());
    EXPECT_EQ(hub_->subscription(topic)->decoded_count(), 0u);
}

TEST_F(TopicSubscriptionHubTest, UnknownTypeGivesAnInvalidHandle)
{
    EXPECT_FALSE(hub_->attach(name("x"), "no_such_pkg/msg/Nothing", {}, {}).valid());
    EXPECT_FALSE(hub_->attach(name("x"), "no_such_pkg/msg/Nothing", {.decode = false}, {}).valid());
    EXPECT_FALSE(hub_->attach("", kFloat64, {}, {}).valid());
    EXPECT_FALSE(hub_->attach(name("x"), "", {}, {}).valid());
    EXPECT_EQ(hub_->subscription_count(), 0u);
}

TEST_F(TopicSubscriptionHubTest, HandleMayOutliveTheHub)
{
    TopicConsumer consumer = hub_->attach(name("outlive"), kFloat64, {}, {});
    hub_.reset();
    EXPECT_TRUE(consumer.valid());
    EXPECT_TRUE(consumer.detach());
}

TEST_F(TopicSubscriptionHubTest, ObserverSeesEachMessageOnceUntilItIsRemoved)
{
    const std::string   topic = name("observer");
    auto                pub   = publisher(topic, rclcpp::QoS(10).reliable());
    std::atomic<int>    arrivals{0};
    std::atomic<size_t> bytes{0};
    hub_->set_arrival_observer(
        [&](const TopicArrival& a)
        {
            EXPECT_EQ(a.topic, topic);
            EXPECT_EQ(a.type, kFloat64);
            bytes = a.message.size();
            ++arrivals;
        });
    const TopicConsumer a = hub_->attach(topic, kFloat64, {}, {});
    const TopicConsumer b = hub_->attach(topic, kFloat64, {}, {});
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));

    pub->publish(float64(1.0));
    ASSERT_TRUE(wait_until([&] { return arrivals.load() == 1; }));
    EXPECT_GE(bytes.load(), sizeof(double));

    hub_->set_arrival_observer(nullptr);
    pub->publish(float64(2.0));
    ASSERT_TRUE(wait_until([&] { return received(topic) == 2; }));
    EXPECT_EQ(arrivals.load(), 1);
}

// ===========================================================================
// QoS and latched topics
// ===========================================================================

TEST_F(TopicSubscriptionHubTest, MatchesWhatThePublisherOffers)
{
    struct Case
    {
        const char* leaf;
        rclcpp::QoS offer;
        TopicQos    want;
    };
    const std::vector<Case> cases{
        {"be", rclcpp::QoS(10).best_effort(), {false, false}},
        {"rel", rclcpp::QoS(10).reliable(), {true, false}},
        {"latched", rclcpp::QoS(1).reliable().transient_local(), {true, true}},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.leaf);
        const std::string   topic = name(c.leaf);
        auto                pub   = publisher(topic, c.offer);
        std::atomic<int>    calls{0};
        const TopicConsumer consumer =
            hub_->attach(topic, kFloat64, {}, [&](const HubMessage&) { ++calls; });
        EXPECT_EQ(hub_->subscription(topic)->qos(), c.want);
        ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
        pub->publish(float64(1.0));
        EXPECT_TRUE(wait_until([&] { return calls.load() >= 1; }));
    }
}

TEST_F(TopicSubscriptionHubTest, PublishersWithDifferentQosBothArrive)
{
    const std::string topic    = name("mixed");
    auto              reliable = publisher(topic, rclcpp::QoS(1).reliable().transient_local());
    auto              best_effort =
        talker_->create_publisher<std_msgs::msg::Float64>(topic, rclcpp::QoS(10).best_effort());
    ASSERT_TRUE(wait_until([&] { return node_->count_publishers(topic) == 2; }));

    std::atomic<int>    from_a{0};
    std::atomic<int>    from_b{0};
    const TopicConsumer consumer =
        hub_->attach(topic,
                     kFloat64,
                     {},
                     [&](const HubMessage& m) { ++(value_of(m) == 1.0 ? from_a : from_b); });
    EXPECT_EQ(hub_->subscription(topic)->qos(), (TopicQos{false, false}));
    ASSERT_TRUE(wait_until(
        [&] {
            return reliable->get_subscription_count() >= 1
                   && best_effort->get_subscription_count() >= 1;
        }));
    reliable->publish(float64(1.0));
    best_effort->publish(float64(2.0));
    EXPECT_TRUE(wait_until([&] { return from_a.load() >= 1 && from_b.load() >= 1; }));
}

TEST_F(TopicSubscriptionHubTest, LateConsumerGetsTheLastMessageOfALatchedTopic)
{
    const std::string topic = name("late");
    auto              pub   = publisher(topic, rclcpp::QoS(1).reliable().transient_local());
    pub->publish(float64(1.0));
    pub->publish(float64(7.0));

    // Attached after the message was published: DDS delivers it.
    std::atomic<int>    first_calls{0};
    const TopicConsumer first =
        hub_->attach(topic, kFloat64, {}, [&](const HubMessage&) { ++first_calls; });
    ASSERT_TRUE(wait_until([&] { return first_calls.load() == 1; }));

    // Attached to a subscription that already received it: the hub delivers it.
    std::atomic<double> late_value{0.0};
    std::atomic<int>    late_calls{0};
    std::atomic<bool>   late_replayed{false};
    const TopicConsumer late = hub_->attach(topic,
                                            kFloat64,
                                            {},
                                            [&](const HubMessage& m)
                                            {
                                                late_value    = value_of(m);
                                                late_replayed = m.replayed;
                                                ++late_calls;
                                            });
    ASSERT_TRUE(wait_until([&] { return late_calls.load() == 1; }));
    EXPECT_EQ(late_value.load(), 7.0);
    EXPECT_TRUE(late_replayed.load());
    EXPECT_EQ(hub_->subscription_count(), 1u);

    // Nobody got it twice, and nothing was decoded twice.
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(first_calls.load(), 1);
    EXPECT_EQ(late_calls.load(), 1);
    EXPECT_EQ(hub_->subscription(topic)->received_count(), 1u);
    EXPECT_EQ(hub_->subscription(topic)->decoded_count(), 1u);
}

TEST_F(TopicSubscriptionHubTest, DecodingConsumerAfterARawOneGetsTheLatchedMessage)
{
    const std::string topic = name("late_decode");
    auto              pub   = publisher(topic, rclcpp::QoS(1).reliable().transient_local());
    pub->publish(float64(3.0));
    const TopicConsumer raw = hub_->attach(topic, kFloat64, {.decode = false}, {});
    ASSERT_TRUE(wait_until([&] { return received(topic) == 1; }));
    EXPECT_EQ(hub_->subscription(topic)->decoded_count(), 0u);

    std::atomic<double> value{0.0};
    const TopicConsumer late =
        hub_->attach(topic, kFloat64, {}, [&](const HubMessage& m) { value = value_of(m); });
    EXPECT_TRUE(wait_until([&] { return value.load() == 3.0; }));
}

TEST_F(TopicSubscriptionHubTest, VolatileTopicIsNotReplayed)
{
    const std::string   topic = name("volatile");
    auto                pub   = publisher(topic, rclcpp::QoS(10).reliable());
    const TopicConsumer first = hub_->attach(topic, kFloat64, {}, {});
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
    pub->publish(float64(1.0));
    ASSERT_TRUE(wait_until([&] { return received(topic) == 1; }));

    std::atomic<int>    calls{0};
    const TopicConsumer late =
        hub_->attach(topic, kFloat64, {}, [&](const HubMessage&) { ++calls; });
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(TopicSubscriptionHubTest, UpdateQosFollowsAPublisherThatAppearsLater)
{
    const std::string   topic = name("appears");
    std::atomic<double> value{0.0};
    const TopicConsumer consumer =
        hub_->attach(topic, kFloat64, {}, [&](const HubMessage& m) { value = value_of(m); });
    EXPECT_EQ(hub_->subscription(topic)->qos(), (TopicQos{false, false}));

    // Published before the hub asks for transient-local durability: only a subscription made
    // again can get it.
    auto pub = publisher(topic, rclcpp::QoS(1).reliable().transient_local());
    pub->publish(float64(9.0));
    hub_->update_qos();
    EXPECT_EQ(hub_->subscription(topic)->qos(), (TopicQos{true, true}));
    EXPECT_TRUE(wait_until([&] { return value.load() == 9.0; }));
    EXPECT_EQ(hub_->subscription_count(), 1u);

    // The publisher comes back with a weaker offer, which the subscription no longer matches.
    pub.reset();
    ASSERT_TRUE(wait_until([&] { return node_->count_publishers(topic) == 0; }));
    pub = publisher(topic, rclcpp::QoS(10).best_effort());
    hub_->update_qos();
    EXPECT_EQ(hub_->subscription(topic)->qos(), (TopicQos{false, false}));
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
    pub->publish(float64(10.0));
    EXPECT_TRUE(wait_until([&] { return value.load() == 10.0; }));
}

// ===========================================================================
// Threads and teardown
// ===========================================================================

TEST_F(TopicSubscriptionHubTest, DetachWaitsForARunningCallback)
{
    const std::string topic = name("detach_waits");
    auto              pub   = publisher(topic, rclcpp::QoS(10).reliable());
    std::atomic<bool> entered{false};
    std::atomic<bool> finished{false};
    TopicConsumer     consumer = hub_->attach(topic,
                                          kFloat64,
                                              {},
                                          [&](const HubMessage&)
                                          {
                                              entered = true;
                                              std::this_thread::sleep_for(100ms);
                                              finished = true;
                                          });
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
    pub->publish(float64(1.0));
    ASSERT_TRUE(wait_until([&] { return entered.load(); }));
    EXPECT_TRUE(consumer.detach());
    EXPECT_TRUE(finished.load());
}

TEST_F(TopicSubscriptionHubTest, ConsumerMayDetachFromItsOwnCallback)
{
    const std::string topic = name("self_detach");
    auto              pub   = publisher(topic, rclcpp::QoS(10).reliable());
    std::atomic<int>  calls{0};
    std::atomic<bool> waited{true};
    TopicConsumer     consumer;
    std::mutex        consumer_ready;
    {
        std::lock_guard<std::mutex> lk(consumer_ready);
        consumer = hub_->attach(topic,
                                kFloat64,
                                {},
                                [&](const HubMessage&)
                                {
                                    std::lock_guard<std::mutex> lk_c(consumer_ready);
                                    waited = consumer.detach();
                                    ++calls;
                                });
    }
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
    pub->publish(float64(1.0));
    ASSERT_TRUE(wait_until([&] { return calls.load() == 1; }));
    EXPECT_FALSE(waited.load());   // it cannot wait for itself
    EXPECT_TRUE(wait_until([&] { return !hub_->has_subscription(topic); }));
}

// Consumers come and go on several threads while messages arrive.  Each callback writes to
// memory that is freed right after detach(); the sanitizers see a callback that runs late.
TEST_F(TopicSubscriptionHubTest, AttachAndDetachDuringDelivery)
{
    const std::string topic = name("churn");
    auto              pub   = publisher(topic, rclcpp::QoS(100).best_effort());

    std::atomic<bool> stop{false};
    std::thread       talker(
        [&]
        {
            while (!stop.load())
            {
                pub->publish(float64(1.0));
                std::this_thread::sleep_for(100us);
            }
        });

    std::atomic<uint64_t> kept_calls{0};
    const TopicConsumer   kept =
        hub_->attach(topic, kFloat64, {}, [&](const HubMessage&) { ++kept_calls; });

    std::atomic<uint64_t>    short_calls{0};
    std::atomic<int>         late_calls{0};
    std::vector<std::thread> workers;
    for (int w = 0; w < 3; ++w)
    {
        workers.emplace_back(
            [&]
            {
                const auto deadline = std::chrono::steady_clock::now() + 1500ms;
                while (std::chrono::steady_clock::now() < deadline)
                {
                    auto              alive = std::make_unique<std::vector<double>>(64, 0.0);
                    std::atomic<bool> detached{false};
                    TopicConsumer     consumer = hub_->attach(
                        topic,
                        kFloat64,
                        {},
                        [&short_calls, &late_calls, &detached, p = alive.get()](const HubMessage& m)
                        {
                            if (detached.load())
                                ++late_calls;
                            for (double& v : *p)
                                v += value_of(m);
                            ++short_calls;
                        });
                    std::this_thread::sleep_for(500us);
                    consumer.detach();
                    detached = true;
                    alive.reset();
                }
            });
    }
    for (auto& w : workers)
        w.join();
    const uint64_t before = kept_calls.load();
    EXPECT_TRUE(wait_until([&] { return kept_calls.load() > before; }));
    stop = true;
    talker.join();

    EXPECT_GT(short_calls.load(), 0u);
    EXPECT_EQ(late_calls.load(), 0);
    EXPECT_EQ(hub_->subscription(topic)->consumer_count(), 1u);
}

TEST_F(TopicSubscriptionHubTest, StartAndStopRepeatedlyNeverHangs)
{
    for (int i = 0; i < 50; ++i)
    {
        hub_->stop();
        hub_->start();
    }
    hub_->stop();
    hub_->stop();
}

// A consumer that is slow does not hold up the rest of the node, and the other way round.
TEST(TopicSubscriptionHubThreads, HubAndNodeExecutorDoNotBlockEachOther)
{
    Ros2Bridge bridge;
    ASSERT_TRUE(bridge.init("hub_threads_node"));
    ASSERT_TRUE(bridge.start_spin());
    auto talker = rclcpp::Node::make_shared("hub_threads_talker");
    auto pub    = talker->create_publisher<std_msgs::msg::Float64>("/hub_threads", 10);

    std::atomic<bool> release{false};
    std::atomic<bool> in_callback{false};
    TopicConsumer     consumer = bridge.hub()->attach("/hub_threads",
                                                  kFloat64,
                                                      {},
                                                  [&](const HubMessage&)
                                                  {
                                                      in_callback = true;
                                                      wait_until([&] { return release.load(); });
                                                  });
    ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
    pub->publish(float64(1.0));
    ASSERT_TRUE(wait_until([&] { return in_callback.load(); }));

    std::atomic<int> ticks{0};
    auto             timer = bridge.node()->create_wall_timer(5ms, [&] { ++ticks; });
    EXPECT_TRUE(wait_until([&] { return ticks.load() >= 3; }, 2000ms));
    release = true;
    consumer.detach();

    // Now the node executor is busy and the hub delivers.
    timer->cancel();
    release = false;
    std::atomic<int> calls{0};
    TopicConsumer    second =
        bridge.hub()->attach("/hub_threads", kFloat64, {}, [&](const HubMessage&) { ++calls; });
    std::atomic<bool> busy{false};
    auto              blocker = bridge.node()->create_wall_timer(1ms,
                                                    [&]
                                                    {
                                                        busy = true;
                                                        wait_until([&] { return release.load(); });
                                                    });
    ASSERT_TRUE(wait_until([&] { return busy.load(); }));
    pub->publish(float64(2.0));
    EXPECT_TRUE(wait_until([&] { return calls.load() >= 1; }, 2000ms));
    release = true;
    blocker->cancel();
    second.detach();
    timer.reset();
    blocker.reset();
    bridge.shutdown();
}

// ===========================================================================
// The real consumers
// ===========================================================================

TEST(TopicSubscriptionHubConsumers, PlotsExpressionAndEchoShareOneSubscription)
{
    const std::string topic = "/hub_consumers/imu";
    Ros2Bridge        bridge;
    ASSERT_TRUE(bridge.init("hub_consumers_node"));
    ASSERT_TRUE(bridge.start_spin());
    MessageIntrospector intr;
    auto                talker = rclcpp::Node::make_shared("hub_consumers_talker");
    auto pub = talker->create_publisher<sensor_msgs::msg::Imu>(topic, rclcpp::QoS(100).reliable());
    ASSERT_TRUE(wait_until([&] { return bridge.node()->count_publishers(topic) >= 1; }));

    {
        SubplotManager mgr(bridge, intr, 3, 1);
        ASSERT_TRUE(mgr.add_plot(1, topic, "linear_acceleration.x", kImu).valid());
        ASSERT_TRUE(mgr.add_plot(2, topic, "linear_acceleration.y", kImu).valid());
        ASSERT_TRUE(mgr.add_plot(3, topic, "angular_velocity.z", kImu).valid());

        std::string error;
        ASSERT_GE(mgr.add_expression_series(1,
                                            "$ax * 2",
                                            "",
                                            {{"$ax", topic, "linear_acceleration.x", kImu}},
                                            &error),
                  0)
            << error;

        RosPlotManager plots(bridge, intr);
        ASSERT_TRUE(plots.add_plot(topic, "orientation.w", kImu).valid());

        TopicEchoPanel echo(bridge.node(), intr, bridge.hub());
        echo.set_topic(topic, kImu);
        ASSERT_TRUE(echo.is_subscribed());

        ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
        EXPECT_EQ(bridge.hub()->subscription_count(), 1u);
        EXPECT_EQ(talker->count_subscribers(topic), 1u);

        constexpr int         kMessages = 10;
        sensor_msgs::msg::Imu imu;
        imu.linear_acceleration.x = 1.5;
        for (int i = 0; i < kMessages; ++i)
        {
            pub->publish(imu);
            std::this_thread::sleep_for(2ms);
        }
        const auto all = [&]
        {
            mgr.poll();
            plots.poll();
            for (int slot = 1; slot <= 3; ++slot)
            {
                for (int i = 0; const auto* entry = mgr.slot_series(slot, i); ++i)
                {
                    if (!entry->series || entry->series->point_count() < size_t{kMessages})
                        return false;
                }
            }
            return echo.message_count() == size_t{kMessages};
        };
        EXPECT_TRUE(wait_until(all));
        EXPECT_NE(mgr.slot_series(1, 1), nullptr);   // the expression next to the field
        const auto subscription = bridge.hub()->subscription(topic);
        ASSERT_TRUE(subscription);
        EXPECT_EQ(subscription->received_count(), static_cast<uint64_t>(kMessages));
        EXPECT_EQ(subscription->decoded_count(), static_cast<uint64_t>(kMessages));

        // The echo panel lets go while nobody looks at it.
        echo.set_wanted(false);
        EXPECT_FALSE(echo.is_subscribed());
        echo.set_wanted(true);
        EXPECT_TRUE(echo.is_subscribed());
        EXPECT_EQ(echo.message_count(), size_t{kMessages});
    }
    EXPECT_EQ(bridge.hub()->subscription_count(), 0u);
    bridge.shutdown();
}

TEST(TopicSubscriptionHubConsumers, EchoAsksBeforeItReceivesImages)
{
    constexpr const char* kImage = "sensor_msgs/msg/Image";
    Ros2Bridge            bridge;
    ASSERT_TRUE(bridge.init("hub_echo_large"));
    ASSERT_TRUE(bridge.start_spin());
    MessageIntrospector intr;
    {
        TopicEchoPanel echo(bridge.node(), intr, bridge.hub());
        echo.set_ask_before_large(true);
        echo.set_topic("/hub_echo_large/image", kImage);
        EXPECT_FALSE(echo.is_subscribed());
        EXPECT_TRUE(echo.waits_for_permission());
        echo.allow_large();
        EXPECT_TRUE(echo.is_subscribed());

        // The permission is for that topic only.
        echo.set_topic("/hub_echo_large/other", kImage);
        EXPECT_FALSE(echo.is_subscribed());

        // Subscribed by something else: receiving it here too costs nothing more.
        const TopicConsumer other =
            bridge.hub()->attach("/hub_echo_large/other", kImage, {.decode = false}, {});
        echo.set_wanted(true);
        EXPECT_TRUE(echo.is_subscribed());
    }
    bridge.shutdown();
}

// A plot is removed while its data callback asks the manager about it, as a statistics panel
// does.  remove_plot() used to hold the lock that handle() takes while it waited for the
// callback.
TEST(TopicSubscriptionHubConsumers, RemovePlotWhileItsDataCallbackReadsTheManager)
{
    const std::string topic = "/hub_remove_plot";
    Ros2Bridge        bridge;
    ASSERT_TRUE(bridge.init("hub_remove_plot_node"));
    ASSERT_TRUE(bridge.start_spin());
    MessageIntrospector intr;
    auto                talker = rclcpp::Node::make_shared("hub_remove_plot_talker");
    auto                pub    = talker->create_publisher<std_msgs::msg::Float64>(topic, 10);
    {
        RosPlotManager    plots(bridge, intr);
        std::atomic<bool> in_callback{false};
        std::atomic<bool> removing{false};
        plots.set_on_data(
            [&](int id, double, double)
            {
                in_callback = true;
                wait_until([&] { return removing.load(); });
                std::this_thread::sleep_for(50ms);   // remove_plot() is waiting by now
                (void)plots.handle(id);
            });
        const PlotHandle h = plots.add_plot(topic, "data", kFloat64);
        ASSERT_TRUE(h.valid());
        ASSERT_TRUE(wait_until([&] { return pub->get_subscription_count() >= 1; }));
        pub->publish(float64(1.0));
        ASSERT_TRUE(wait_until([&] { return in_callback.load(); }));

        std::atomic<bool> removed{false};
        std::thread       remover(
            [&]
            {
                removing = true;
                plots.remove_plot(h.id);
                removed = true;
            });
        const bool ok = wait_until([&] { return removed.load(); });
        if (!ok)
        {
            // Nothing can be torn down any more.
            std::fputs("remove_plot() deadlocked\n", stderr);
            std::_Exit(1);
        }
        remover.join();
        EXPECT_EQ(plots.plot_count(), 0u);
    }
    bridge.shutdown();
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment);
    return RUN_ALL_TESTS();
}
