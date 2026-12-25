// Unit tests for the rules behind on-demand topic monitoring: which topics are subscribed to
// measure their rate, which types are large, and which QoS a shared subscription asks for.
// Pure logic, no ROS.

#include "large_message_types.hpp"
#include "subscription_qos.hpp"
#include "topic_monitor_policy.hpp"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace spectra::adapters::ros2;

namespace
{

constexpr const char* kImu   = "sensor_msgs/msg/Imu";
constexpr const char* kImage = "sensor_msgs/msg/Image";

// Calls update() at 20 Hz of simulated time, the way the app does once per frame.
struct Driver
{
    explicit Driver(const TopicMonitorPolicy::Config& config = {}) : policy(config) {}

    // Show `rows` for `seconds`, collecting what starts and stops.
    void run(double seconds, const std::vector<MonitoredTopic>& rows)
    {
        started.clear();
        stopped.clear();
        for (const double end = now + seconds; now < end; now += 0.05)
        {
            const auto changes = policy.update(now, rows);
            for (const auto& t : changes.start)
                started.push_back(t.topic);
            stopped.insert(stopped.end(), changes.stop.begin(), changes.stop.end());
            EXPECT_LE(policy.monitored_count(), limit);
        }
    }

    TopicMonitorPolicy       policy;
    size_t                   limit{TopicMonitorPolicy::MAX_MONITORS};
    double                   now{100.0};
    std::vector<std::string> started;
    std::vector<std::string> stopped;
};

std::vector<MonitoredTopic> rows(int first, int count, const char* type = kImu)
{
    std::vector<MonitoredTopic> out;
    for (int i = first; i < first + count; ++i)
        out.push_back({"/t" + std::to_string(i), type});
    return out;
}

}   // namespace

// ===========================================================================
// TopicMonitorPolicy
// ===========================================================================

TEST(TopicMonitorPolicy, NothingShownMeansNothingMonitored)
{
    Driver d;
    d.run(10.0, {});
    EXPECT_TRUE(d.started.empty());
    EXPECT_EQ(d.policy.state("/a", kImu, false), TopicRateState::NotMeasured);
}

TEST(TopicMonitorPolicy, OnlyShownTopicsAreMonitored)
{
    Driver d;
    d.run(1.0, rows(0, 3));
    EXPECT_EQ(d.started, (std::vector<std::string>{"/t0", "/t1", "/t2"}));
    EXPECT_EQ(d.policy.state("/t0", kImu, false), TopicRateState::Measured);
    EXPECT_EQ(d.policy.state("/t7", kImu, false), TopicRateState::NotMeasured);
}

TEST(TopicMonitorPolicy, RowsThatFlyByAreNotSubscribed)
{
    Driver d;
    for (int i = 0; i < 100; ++i)
    {
        d.run(0.1, rows(i * 10, 10));
        EXPECT_TRUE(d.started.empty());
    }
}

TEST(TopicMonitorPolicy, GracePeriodBeforeASubscriptionIsDropped)
{
    Driver d;
    d.run(1.0, rows(0, 1));
    ASSERT_TRUE(d.policy.is_monitored("/t0"));

    // Out of view for a moment and back: the same subscription goes on.
    d.run(2.0, {});
    EXPECT_TRUE(d.stopped.empty());
    d.run(1.0, rows(0, 1));
    EXPECT_TRUE(d.started.empty());
    EXPECT_TRUE(d.stopped.empty());

    d.run(4.0, {});
    EXPECT_EQ(d.stopped, (std::vector<std::string>{"/t0"}));
    EXPECT_EQ(d.policy.monitored_count(), 0u);
}

TEST(TopicMonitorPolicy, NeverMoreThanTheLimit)
{
    Driver    d;
    const int limit = static_cast<int>(TopicMonitorPolicy::MAX_MONITORS);
    d.run(3.0, rows(0, limit + 10));
    EXPECT_EQ(d.policy.monitored_count(), TopicMonitorPolicy::MAX_MONITORS);
    // The first rows win, and the others say why they have no rate.
    EXPECT_EQ(d.policy.state("/t0", kImu, false), TopicRateState::Measured);
    EXPECT_EQ(d.policy.state("/t" + std::to_string(limit + 5), kImu, false),
              TopicRateState::LimitReached);
}

TEST(TopicMonitorPolicy, RowsOffScreenMakeRoomBeforeTheirGraceEnds)
{
    Driver d({.max_monitors = 4});
    d.limit = 4;
    d.run(1.0, rows(0, 4));
    d.run(1.0, rows(10, 4));
    EXPECT_EQ(d.started.size(), 4u);
    EXPECT_EQ(d.stopped.size(), 4u);
    EXPECT_TRUE(d.policy.is_monitored("/t10"));
    EXPECT_FALSE(d.policy.is_monitored("/t0"));
}

TEST(TopicMonitorPolicy, StartsAreSpreadOverUpdates)
{
    Driver     d({.dwell_s = 0.0, .max_starts_per_update = 2});
    const auto r = rows(0, 5);
    EXPECT_EQ(d.policy.update(1.00, r).start.size(), 2u);
    EXPECT_EQ(d.policy.update(1.01, r).start.size(), 2u);
    EXPECT_EQ(d.policy.update(1.02, r).start.size(), 1u);
    EXPECT_TRUE(d.policy.update(1.03, r).start.empty());
}

TEST(TopicMonitorPolicy, LargeTypesOnlyOnRequest)
{
    Driver                            d;
    const std::vector<MonitoredTopic> r{{"/cam", kImage}};
    d.run(5.0, r);
    EXPECT_TRUE(d.started.empty());
    EXPECT_EQ(d.policy.state("/cam", kImage, false), TopicRateState::LargeType);

    // Something else subscribes to it: the rate is there for free.
    EXPECT_EQ(d.policy.state("/cam", kImage, true), TopicRateState::Measured);

    d.policy.set_requested("/cam", true);
    d.run(1.0, r);
    EXPECT_EQ(d.started, (std::vector<std::string>{"/cam"}));
    EXPECT_EQ(d.policy.state("/cam", kImage, false), TopicRateState::Measured);

    d.policy.set_requested("/cam", false);
    d.run(0.2, r);
    EXPECT_EQ(d.stopped, (std::vector<std::string>{"/cam"}));
    EXPECT_EQ(d.policy.state("/cam", kImage, false), TopicRateState::LargeType);
}

TEST(TopicMonitorPolicy, ARequestedTopicGetsRoomFromOneThatNobodyAskedFor)
{
    Driver d({.max_monitors = 3});
    d.limit = 3;
    auto r  = rows(0, 3);
    r.push_back({"/cam", kImage});
    d.run(1.0, r);
    d.policy.set_requested("/cam", true);
    d.run(1.0, r);
    EXPECT_TRUE(d.policy.is_monitored("/cam"));
    EXPECT_FALSE(d.policy.is_monitored("/t2"));   // the last row
    EXPECT_EQ(d.policy.monitored_count(), 3u);
}

TEST(TopicMonitorPolicy, FailedStartIsNotRetriedUntilTheTopicComesBack)
{
    Driver d;
    d.run(0.4, rows(0, 1, "unknown_pkg/msg/Thing"));
    ASSERT_EQ(d.started.size(), 1u);
    d.policy.start_failed("/t0");
    EXPECT_EQ(d.policy.monitored_count(), 0u);
    EXPECT_EQ(d.policy.state("/t0", "unknown_pkg/msg/Thing", false), TopicRateState::NotMeasured);
    d.run(5.0, rows(0, 1, "unknown_pkg/msg/Thing"));
    EXPECT_TRUE(d.started.empty());

    EXPECT_FALSE(d.policy.forget("/t0"));
    d.run(1.0, rows(0, 1));
    EXPECT_EQ(d.started.size(), 1u);
    EXPECT_TRUE(d.policy.forget("/t0"));
    EXPECT_EQ(d.policy.monitored_count(), 0u);
}

TEST(TopicMonitorPolicy, ChangedTypeIsSubscribedAgain)
{
    Driver d;
    d.run(1.0, rows(0, 1, kImu));
    d.run(1.0, rows(0, 1, "std_msgs/msg/Float64"));
    EXPECT_EQ(d.stopped.size(), 1u);
    EXPECT_EQ(d.started.size(), 1u);
    EXPECT_EQ(d.policy.monitored_count(), 1u);
}

TEST(TopicMonitorPolicy, ATopicListedTwiceKeepsItsFirstPosition)
{
    Driver d({.max_monitors = 1});
    d.limit = 1;
    d.run(1.0, {{"/a", kImu}, {"/b", kImu}, {"/a", kImu}});
    EXPECT_TRUE(d.policy.is_monitored("/a"));
}

// ===========================================================================
// Large types
// ===========================================================================

TEST(LargeMessageTypes, ImagesCloudsAndMaps)
{
    for (const char* type : {"sensor_msgs/msg/Image",
                             "sensor_msgs/msg/CompressedImage",
                             "sensor_msgs/msg/PointCloud2",
                             "sensor_msgs/msg/PointCloud",
                             "stereo_msgs/msg/DisparityImage",
                             "nav_msgs/msg/OccupancyGrid"})
        EXPECT_TRUE(is_large_message_type(type)) << type;
    for (const char* type : {"sensor_msgs/msg/Imu",
                             "sensor_msgs/msg/LaserScan",
                             "sensor_msgs/msg/CameraInfo",
                             "std_msgs/msg/Float64",
                             "tf2_msgs/msg/TFMessage",
                             ""})
        EXPECT_FALSE(is_large_message_type(type)) << type;
}

// ===========================================================================
// QoS
// ===========================================================================

TEST(SubscriptionQos, StrongestRequestThatEveryPublisherSatisfies)
{
    const TopicQos best_effort{false, false};
    const TopicQos reliable{true, false};
    const TopicQos latched{true, true};

    EXPECT_EQ(choose_subscription_qos({}), best_effort);
    EXPECT_EQ(choose_subscription_qos(std::vector{best_effort}), best_effort);
    EXPECT_EQ(choose_subscription_qos(std::vector{reliable}), reliable);
    EXPECT_EQ(choose_subscription_qos(std::vector{latched, latched}), latched);
    EXPECT_EQ(choose_subscription_qos(std::vector{latched, reliable}), reliable);
    EXPECT_EQ(choose_subscription_qos(std::vector{latched, best_effort}), best_effort);
}

TEST(SubscriptionQos, MadeAgainOnlyWhenMessagesWouldBeMissed)
{
    const TopicQos best_effort{false, false};
    const TopicQos reliable{true, false};
    const TopicQos latched{true, true};

    EXPECT_FALSE(subscription_qos_outdated(latched, {}));   // the publisher may come back
    EXPECT_FALSE(subscription_qos_outdated(reliable, std::vector{reliable}));
    EXPECT_FALSE(subscription_qos_outdated(best_effort, std::vector{reliable}));
    EXPECT_TRUE(subscription_qos_outdated(best_effort, std::vector{latched}));
    EXPECT_TRUE(subscription_qos_outdated(reliable, std::vector{best_effort}));
    EXPECT_TRUE(subscription_qos_outdated(latched, std::vector{reliable}));
}

// 25 messages in 4.8 s have 24 intervals: as `ros2 topic hz` counts.
TEST(RecordedRate, RateIsThatOfTheIntervals)
{
    EXPECT_DOUBLE_EQ(recorded_rate(25, 4.8).hz, 5.0);
    EXPECT_EQ(recorded_rate(25, 4.8).messages, 25u);
    EXPECT_EQ(recorded_rate(1, 4.8).hz, 0.0);
    EXPECT_EQ(recorded_rate(0, 4.8).hz, 0.0);
    EXPECT_EQ(recorded_rate(25, 0.0).hz, 0.0);
}
