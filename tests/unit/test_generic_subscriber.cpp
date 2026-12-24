// Unit tests for GenericSubscriber — ROS2 generic topic subscription engine.
//
// These tests only compile and run when SPECTRA_USE_ROS2 is ON and a ROS2
// workspace is sourced.  They are registered in tests/CMakeLists.txt inside
// the if(SPECTRA_USE_ROS2) block.
//
// NOTE: rclcpp::init / rclcpp::shutdown may only be called once per process
// in older ROS2 versions.  We use a single shared initialisation via
// RclcppEnvironment so all tests share one rclcpp lifecycle.

#include "generic_subscriber.hpp"
#include "message_introspector.hpp"
#include "ros2_bridge.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <rclcpp/generic_publisher.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/float64.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_msgs/msg/bool.hpp>
#include <geometry_msgs/msg/twist.hpp>
#include <sensor_msgs/msg/imu.hpp>

using namespace spectra::adapters::ros2;
using namespace std::chrono_literals;

// ---------------------------------------------------------------------------
// Test environment: init rclcpp once for the whole binary.
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// Fixture: fresh node + bridge per test.
// ---------------------------------------------------------------------------

class GenericSubscriberTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (!rclcpp::ok())
            rclcpp::init(0, nullptr);

        static std::atomic<int> counter{0};
        const std::string       name = "gs_test_" + std::to_string(counter.fetch_add(1));

        bridge_ = std::make_unique<Ros2Bridge>();
        bridge_->init(name);
        bridge_->start_spin();

        // Separate publisher node.
        static std::atomic<int> pub_counter{0};
        const std::string       pub_name = "gs_pub_" + std::to_string(pub_counter.fetch_add(1));
        pub_node_                        = rclcpp::Node::make_shared(pub_name);
    }

    void TearDown() override
    {
        bridge_->shutdown();
        pub_node_.reset();
    }

    // Spin pub_node_ for up to timeout waiting for predicate to become true.
    template <typename Pred>
    bool spin_until(Pred pred, std::chrono::milliseconds timeout = 3000ms)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        rclcpp::executors::SingleThreadedExecutor exec;
        exec.add_node(pub_node_);
        while (std::chrono::steady_clock::now() < deadline)
        {
            exec.spin_once(10ms);
            if (pred())
                return true;
        }
        return pred();
    }

    // Publish one Imu whose header.stamp is `behind_ns` behind the node clock, wait
    // for it and pop the sample of extractor `id`.
    template <typename PubPtr>
    bool publish_stamped_imu(GenericSubscriber& sub,
                             int                id,
                             const PubPtr&      pub,
                             int64_t            behind_ns,
                             FieldSample&       out)
    {
        const int64_t         stamp_ns = bridge_->now_ns() - behind_ns;
        sensor_msgs::msg::Imu msg;
        msg.header.stamp.sec     = static_cast<int32_t>(stamp_ns / 1000000000LL);
        msg.header.stamp.nanosec = static_cast<uint32_t>(stamp_ns % 1000000000LL);
        msg.angular_velocity.x   = 2.5;
        pub->publish(msg);
        return spin_until([&] { return sub.pending(id) > 0; }, 2000ms) && sub.pop(id, out);
    }

    std::unique_ptr<Ros2Bridge> bridge_;
    rclcpp::Node::SharedPtr     pub_node_;
    MessageIntrospector         intr_;
};

// ===========================================================================
// Suite 1: RingBuffer
// ===========================================================================

TEST(RingBuffer, ConstructDefault)
{
    RingBuffer rb(16);
    EXPECT_EQ(rb.capacity(), 16u);
    EXPECT_EQ(rb.size(), 0u);
}

TEST(RingBuffer, RoundsUpToPow2)
{
    RingBuffer rb(10);
    EXPECT_EQ(rb.capacity(), 16u);   // 10 → 16
}

TEST(RingBuffer, RoundsUpLargeCapacity)
{
    RingBuffer rb(10000);
    EXPECT_EQ(rb.capacity(), 16384u);   // next pow2 after 10000
}

TEST(RingBuffer, PushPop)
{
    RingBuffer  rb(16);
    FieldSample s{12345678LL, 3.14};
    rb.push(s);
    EXPECT_EQ(rb.size(), 1u);

    FieldSample out;
    EXPECT_TRUE(rb.pop(out));
    EXPECT_EQ(out.timestamp_ns, 12345678LL);
    EXPECT_DOUBLE_EQ(out.value, 3.14);
    EXPECT_EQ(rb.size(), 0u);
}

TEST(RingBuffer, PopEmpty)
{
    RingBuffer  rb(16);
    FieldSample out;
    EXPECT_FALSE(rb.pop(out));
}

TEST(RingBuffer, FIFOOrder)
{
    RingBuffer rb(16);
    for (int i = 0; i < 5; ++i)
        rb.push({static_cast<int64_t>(i), static_cast<double>(i)});

    for (int i = 0; i < 5; ++i)
    {
        FieldSample s;
        ASSERT_TRUE(rb.pop(s));
        EXPECT_EQ(s.timestamp_ns, static_cast<int64_t>(i));
    }
}

// Only the consumer takes samples out: a full buffer refuses new ones, and says so.
TEST(RingBuffer, AFullBufferTakesNoMore)
{
    RingBuffer    rb(16);
    const int64_t capacity = static_cast<int64_t>(rb.capacity());
    for (int64_t i = 0; i < capacity; ++i)
        EXPECT_TRUE(rb.push({i, static_cast<double>(i)}));
    EXPECT_FALSE(rb.push({capacity, 0.0}));
    EXPECT_EQ(rb.size(), rb.capacity());

    FieldSample s;
    for (int64_t i = 0; i < capacity; ++i)
    {
        ASSERT_TRUE(rb.pop(s));
        EXPECT_EQ(s.timestamp_ns, i);
    }
    EXPECT_FALSE(rb.pop(s));
    EXPECT_TRUE(rb.push({capacity, 0.0}));
}

TEST(RingBuffer, Peek)
{
    RingBuffer rb(16);
    rb.push({1LL, 1.0});
    rb.push({2LL, 2.0});
    rb.push({3LL, 3.0});

    FieldSample out[3];
    size_t      count = rb.peek(out, 3);
    EXPECT_EQ(count, 3u);
    EXPECT_EQ(out[0].timestamp_ns, 1LL);
    EXPECT_EQ(out[1].timestamp_ns, 2LL);
    EXPECT_EQ(out[2].timestamp_ns, 3LL);

    // Peek does not consume.
    EXPECT_EQ(rb.size(), 3u);
}

TEST(RingBuffer, PeekPartial)
{
    RingBuffer rb(16);
    rb.push({1LL, 1.0});
    rb.push({2LL, 2.0});

    FieldSample out[5];
    size_t      count = rb.peek(out, 5);
    EXPECT_EQ(count, 2u);
}

TEST(RingBuffer, Clear)
{
    RingBuffer rb(16);
    rb.push({1LL, 1.0});
    rb.push({2LL, 2.0});
    rb.clear();
    EXPECT_EQ(rb.size(), 0u);

    FieldSample s;
    EXPECT_FALSE(rb.pop(s));
}

TEST(RingBuffer, MultipleRoundsNoDrop)
{
    RingBuffer rb(8);
    for (int round = 0; round < 4; ++round)
    {
        for (int i = 0; i < 4; ++i)
            rb.push({static_cast<int64_t>(i), static_cast<double>(i)});
        for (int i = 0; i < 4; ++i)
        {
            FieldSample s;
            ASSERT_TRUE(rb.pop(s));
        }
    }
    EXPECT_EQ(rb.size(), 0u);
}

// ===========================================================================
// Suite 2: Construction
// ===========================================================================

TEST_F(GenericSubscriberTest, ConstructNotRunning)
{
    GenericSubscriber sub(bridge_->node(), "/test_topic", "std_msgs/msg/Float64", intr_);
    EXPECT_FALSE(sub.is_running());
    EXPECT_EQ(sub.topic(), "/test_topic");
    EXPECT_EQ(sub.type_name(), "std_msgs/msg/Float64");
    EXPECT_EQ(sub.field_count(), 0u);
}

TEST_F(GenericSubscriberTest, DefaultBufferDepthPow2)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_, 10000);
    EXPECT_EQ(sub.buffer_depth(), 16384u);
}

TEST_F(GenericSubscriberTest, CustomBufferDepth)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_, 128);
    EXPECT_EQ(sub.buffer_depth(), 128u);
}

// ===========================================================================
// Suite 3: Field management
// ===========================================================================

TEST_F(GenericSubscriberTest, AddFieldByAccessor)
{
    auto schema = intr_.introspect("std_msgs/msg/Float64");
    ASSERT_NE(schema, nullptr);

    auto acc = intr_.make_accessor(*schema, "data");
    ASSERT_TRUE(acc.valid());

    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data", acc);
    EXPECT_GE(id, 0);
    EXPECT_EQ(sub.field_count(), 1u);
}

TEST_F(GenericSubscriberTest, AddFieldByPath)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    EXPECT_GE(id, 0);
    EXPECT_EQ(sub.field_count(), 1u);
}

TEST_F(GenericSubscriberTest, AddFieldInvalidPath)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("nonexistent_field");
    EXPECT_EQ(id, -1);
    EXPECT_EQ(sub.field_count(), 0u);
}

TEST_F(GenericSubscriberTest, AddFieldInvalidAccessor)
{
    FieldAccessor     bad;   // default-constructed = invalid
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data", bad);
    EXPECT_EQ(id, -1);
}

TEST_F(GenericSubscriberTest, AddMultipleFields)
{
    GenericSubscriber sub(bridge_->node(), "/test", "geometry_msgs/msg/Twist", intr_);
    int               id0 = sub.add_field("linear.x");
    int               id1 = sub.add_field("linear.y");
    int               id2 = sub.add_field("linear.z");
    int               id3 = sub.add_field("angular.x");
    EXPECT_GE(id0, 0);
    EXPECT_GE(id1, 0);
    EXPECT_GE(id2, 0);
    EXPECT_GE(id3, 0);
    EXPECT_EQ(sub.field_count(), 4u);
    // IDs must be distinct.
    EXPECT_NE(id0, id1);
    EXPECT_NE(id1, id2);
    EXPECT_NE(id2, id3);
}

TEST_F(GenericSubscriberTest, RemoveField)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    EXPECT_EQ(sub.field_count(), 1u);

    sub.remove_field(id);
    EXPECT_EQ(sub.field_count(), 0u);
}

TEST_F(GenericSubscriberTest, RemoveNonExistentField)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    // Should not crash.
    sub.remove_field(9999);
    EXPECT_EQ(sub.field_count(), 0u);
}

// ===========================================================================
// Suite 4: Lifecycle
// ===========================================================================

TEST_F(GenericSubscriberTest, StartStop)
{
    GenericSubscriber sub(bridge_->node(), "/test_lifecycle", "std_msgs/msg/Float64", intr_);
    sub.add_field("data");

    EXPECT_TRUE(sub.start());
    EXPECT_TRUE(sub.is_running());

    sub.stop();
    EXPECT_FALSE(sub.is_running());
}

TEST_F(GenericSubscriberTest, StartIdempotent)
{
    GenericSubscriber sub(bridge_->node(), "/test_idem", "std_msgs/msg/Float64", intr_);
    EXPECT_TRUE(sub.start());
    EXPECT_TRUE(sub.start());   // second call is no-op
    EXPECT_TRUE(sub.is_running());
    sub.stop();
}

TEST_F(GenericSubscriberTest, StopIdempotent)
{
    GenericSubscriber sub(bridge_->node(), "/test_stop_idem", "std_msgs/msg/Float64", intr_);
    sub.stop();   // stop when not running — should not crash
    EXPECT_FALSE(sub.is_running());
}

TEST_F(GenericSubscriberTest, DestructorStops)
{
    {
        GenericSubscriber sub(bridge_->node(), "/test_dtor", "std_msgs/msg/Float64", intr_);
        EXPECT_TRUE(sub.start());
    }
    // Destructor called — must not crash or hang.
}

// ===========================================================================
// Suite 5: Publish → ring buffer (integration)
// ===========================================================================

TEST_F(GenericSubscriberTest, Float64SingleField)
{
    const std::string topic = "/gs_test_float64_single";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    // Publisher on separate node.
    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 10);

    // Wait for discovery.
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    // Publish a known value.
    std_msgs::msg::Float64 msg;
    msg.data = 42.5;
    pub->publish(msg);

    // Wait for sample to arrive.
    bool got = spin_until([&] { return sub.pending(id) > 0; }, 2000ms);
    ASSERT_TRUE(got) << "No sample arrived within timeout";

    FieldSample s;
    ASSERT_TRUE(sub.pop(id, s));
    EXPECT_DOUBLE_EQ(s.value, 42.5);
    EXPECT_GT(s.timestamp_ns, 0LL);

    sub.stop();
}

TEST_F(GenericSubscriberTest, Float64MultiplePublishedValues)
{
    const std::string topic = "/gs_test_float64_multi";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 20);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    const int N = 10;
    for (int i = 0; i < N; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i);
        pub->publish(msg);
        std::this_thread::sleep_for(1ms);
    }

    // Wait for all samples.
    bool got = spin_until([&] { return sub.pending(id) >= static_cast<size_t>(N); }, 3000ms);
    ASSERT_TRUE(got) << "Only " << sub.pending(id) << " of " << N << " samples arrived";

    // Pop and verify values (order preserved).
    std::vector<double> values;
    FieldSample         s;
    while (sub.pop(id, s))
        values.push_back(s.value);

    ASSERT_EQ(values.size(), static_cast<size_t>(N));
    for (int i = 0; i < N; ++i)
        EXPECT_DOUBLE_EQ(values[i], static_cast<double>(i)) << "index " << i;

    sub.stop();
}

TEST_F(GenericSubscriberTest, TwistMultipleFields)
{
    const std::string topic = "/gs_test_twist";

    GenericSubscriber sub(bridge_->node(), topic, "geometry_msgs/msg/Twist", intr_);
    int               id_lx = sub.add_field("linear.x");
    int               id_ly = sub.add_field("linear.y");
    int               id_az = sub.add_field("angular.z");
    ASSERT_GE(id_lx, 0);
    ASSERT_GE(id_ly, 0);
    ASSERT_GE(id_az, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<geometry_msgs::msg::Twist>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    geometry_msgs::msg::Twist msg;
    msg.linear.x  = 1.1;
    msg.linear.y  = 2.2;
    msg.angular.z = 3.3;
    pub->publish(msg);

    bool got = spin_until(
        [&] { return sub.pending(id_lx) > 0 && sub.pending(id_ly) > 0 && sub.pending(id_az) > 0; },
        2000ms);
    ASSERT_TRUE(got) << "Not all fields arrived";

    FieldSample s;
    ASSERT_TRUE(sub.pop(id_lx, s));
    EXPECT_NEAR(s.value, 1.1, 1e-6);

    ASSERT_TRUE(sub.pop(id_ly, s));
    EXPECT_NEAR(s.value, 2.2, 1e-6);

    ASSERT_TRUE(sub.pop(id_az, s));
    EXPECT_NEAR(s.value, 3.3, 1e-6);

    sub.stop();
}

TEST_F(GenericSubscriberTest, Int32Field)
{
    const std::string topic = "/gs_test_int32";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Int32", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Int32>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    std_msgs::msg::Int32 msg;
    msg.data = -12345;
    pub->publish(msg);

    bool got = spin_until([&] { return sub.pending(id) > 0; }, 2000ms);
    ASSERT_TRUE(got);

    FieldSample s;
    ASSERT_TRUE(sub.pop(id, s));
    EXPECT_DOUBLE_EQ(s.value, -12345.0);

    sub.stop();
}

TEST_F(GenericSubscriberTest, BoolField)
{
    const std::string topic = "/gs_test_bool";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Bool", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Bool>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    std_msgs::msg::Bool msg;
    msg.data = true;
    pub->publish(msg);

    bool got = spin_until([&] { return sub.pending(id) > 0; }, 2000ms);
    ASSERT_TRUE(got);

    FieldSample s;
    ASSERT_TRUE(sub.pop(id, s));
    EXPECT_DOUBLE_EQ(s.value, 1.0);

    sub.stop();
}

// ===========================================================================
// Suite 6: pop_bulk
// ===========================================================================

TEST_F(GenericSubscriberTest, PopBulk)
{
    const std::string topic = "/gs_test_bulk";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 20);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    const int N = 5;
    for (int i = 0; i < N; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i) * 10.0;
        pub->publish(msg);
        std::this_thread::sleep_for(1ms);
    }

    bool got = spin_until([&] { return sub.pending(id) >= static_cast<size_t>(N); }, 2000ms);
    ASSERT_TRUE(got);

    FieldSample buf[10];
    size_t      count = sub.pop_bulk(id, buf, 10);
    EXPECT_EQ(count, static_cast<size_t>(N));

    for (size_t i = 0; i < count; ++i)
        EXPECT_DOUBLE_EQ(buf[i].value, static_cast<double>(i) * 10.0);

    sub.stop();
}

TEST_F(GenericSubscriberTest, PopBulkInvalidId)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    FieldSample       buf[10];
    EXPECT_EQ(sub.pop_bulk(9999, buf, 10), 0u);
}

// ===========================================================================
// Suite 7: Stats
// ===========================================================================

TEST_F(GenericSubscriberTest, StatsInitiallyZero)
{
    GenericSubscriber sub(bridge_->node(), "/test_stats", "std_msgs/msg/Float64", intr_);
    auto              s = sub.stats();
    EXPECT_EQ(s.messages_received, 0u);
    EXPECT_EQ(s.messages_dropped, 0u);
    EXPECT_EQ(s.samples_written, 0u);
    EXPECT_EQ(s.samples_dropped, 0u);
}

TEST_F(GenericSubscriberTest, StatsAfterMessages)
{
    const std::string topic = "/gs_test_stats";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    const int N = 3;
    for (int i = 0; i < N; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i);
        pub->publish(msg);
        std::this_thread::sleep_for(1ms);
    }

    spin_until([&] { return sub.pending(id) >= static_cast<size_t>(N); }, 2000ms);

    auto s = sub.stats();
    EXPECT_GE(s.messages_received, static_cast<uint64_t>(N));
    EXPECT_GE(s.samples_written, static_cast<uint64_t>(N));
    EXPECT_EQ(s.samples_dropped, 0u);

    sub.stop();
}

// ===========================================================================
// Suite 8: MessageCallback
// ===========================================================================

TEST_F(GenericSubscriberTest, MessageCallbackInvoked)
{
    const std::string topic = "/gs_test_callback";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    sub.add_field("data");
    ASSERT_TRUE(sub.start());

    std::atomic<int> cb_count{0};
    sub.set_message_callback([&](const SubscriberStats&) { cb_count.fetch_add(1); });

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    std_msgs::msg::Float64 msg;
    msg.data = 1.0;
    pub->publish(msg);

    bool got = spin_until([&] { return cb_count.load() >= 1; }, 2000ms);
    EXPECT_TRUE(got);

    sub.stop();
}

// ===========================================================================
// Suite 9: Pending / empty access
// ===========================================================================

TEST_F(GenericSubscriberTest, PendingInvalidId)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    EXPECT_EQ(sub.pending(9999), 0u);
}

TEST_F(GenericSubscriberTest, PopInvalidId)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    FieldSample       s;
    EXPECT_FALSE(sub.pop(9999, s));
}

TEST_F(GenericSubscriberTest, PeekInvalidId)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    FieldSample       buf[4];
    EXPECT_EQ(sub.peek(9999, buf, 4), 0u);
}

TEST_F(GenericSubscriberTest, PendingBeforeStart)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    EXPECT_EQ(sub.pending(id), 0u);
}

// ===========================================================================
// Suite 10: High-frequency stress (ring buffer overflow behaviour)
// ===========================================================================

TEST_F(GenericSubscriberTest, RingBufferOverflowIsCounted)
{
    const std::string topic = "/gs_test_overflow";
    const size_t      depth = 16;   // tiny buffer

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_, depth);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 100);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    const int N = 100;   // >> buffer depth
    for (int i = 0; i < N; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i);
        pub->publish(msg);
        std::this_thread::sleep_for(1ms);
    }

    // Give executor time to drain incoming queue.
    spin_until([&] { return sub.stats().messages_received >= static_cast<uint64_t>(N); }, 3000ms);

    // Buffer should be full but not exceed capacity.
    EXPECT_LE(sub.pending(id), depth);

    // Every sample is in the buffer or counted as lost.
    const SubscriberStats stats = sub.stats();
    EXPECT_GT(stats.samples_dropped, 0u);
    EXPECT_EQ(stats.samples_written + stats.samples_dropped, stats.messages_received);
    EXPECT_EQ(sub.pending(id), stats.samples_written);

    sub.stop();
}

// ===========================================================================
// Suite 11: IMU nested field (header + angular_velocity)
// ===========================================================================

TEST_F(GenericSubscriberTest, ImuAngularVelocityX)
{
    const std::string topic = "/gs_test_imu";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    int               id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    sensor_msgs::msg::Imu msg;
    msg.angular_velocity.x = 0.123;
    msg.angular_velocity.y = 0.456;
    msg.angular_velocity.z = 0.789;
    pub->publish(msg);

    bool got = spin_until([&] { return sub.pending(id) > 0; }, 2000ms);
    ASSERT_TRUE(got);

    FieldSample s;
    ASSERT_TRUE(sub.pop(id, s));
    EXPECT_NEAR(s.value, 0.123, 1e-6);

    sub.stop();
}

TEST_F(GenericSubscriberTest, ImuMultipleFields)
{
    const std::string topic = "/gs_test_imu_multi";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    int               id_ax = sub.add_field("linear_acceleration.x");
    int               id_ay = sub.add_field("linear_acceleration.y");
    int               id_az = sub.add_field("linear_acceleration.z");
    ASSERT_GE(id_ax, 0);
    ASSERT_GE(id_ay, 0);
    ASSERT_GE(id_az, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    sensor_msgs::msg::Imu msg;
    msg.linear_acceleration.x = 9.81;
    msg.linear_acceleration.y = 0.01;
    msg.linear_acceleration.z = -0.05;
    pub->publish(msg);

    bool got = spin_until(
        [&] { return sub.pending(id_ax) > 0 && sub.pending(id_ay) > 0 && sub.pending(id_az) > 0; },
        2000ms);
    ASSERT_TRUE(got);

    FieldSample s;
    sub.pop(id_ax, s);
    EXPECT_NEAR(s.value, 9.81, 1e-4);
    sub.pop(id_ay, s);
    EXPECT_NEAR(s.value, 0.01, 1e-6);
    sub.pop(id_az, s);
    EXPECT_NEAR(s.value, -0.05, 1e-6);

    sub.stop();
}

// ===========================================================================
// Suite 12: Edge cases
// ===========================================================================

TEST_F(GenericSubscriberTest, ZeroExtractorsStillReceivesMessages)
{
    const std::string topic = "/gs_test_no_fields";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    // No field extractors registered.
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    std_msgs::msg::Float64 msg;
    msg.data = 1.0;
    pub->publish(msg);

    bool got = spin_until([&] { return sub.stats().messages_received >= 1; }, 2000ms);
    EXPECT_TRUE(got);

    sub.stop();
}

TEST_F(GenericSubscriberTest, SameIdNotReused)
{
    GenericSubscriber sub(bridge_->node(), "/test", "std_msgs/msg/Float64", intr_);
    int               id0 = sub.add_field("data");
    sub.remove_field(id0);
    int id1 = sub.add_field("data");
    // After removal and re-add, new ID must be different (monotone counter).
    EXPECT_GT(id1, id0);
}

TEST_F(GenericSubscriberTest, StopClearsSubscriptionNotBuffer)
{
    const std::string topic = "/gs_test_stop_buf";

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    int               id = sub.add_field("data");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    std_msgs::msg::Float64 msg;
    msg.data = 77.0;
    pub->publish(msg);

    spin_until([&] { return sub.pending(id) > 0; }, 2000ms);

    sub.stop();
    EXPECT_FALSE(sub.is_running());

    // Samples should still be poppable after stop().
    FieldSample s;
    ASSERT_TRUE(sub.pop(id, s));
    EXPECT_DOUBLE_EQ(s.value, 77.0);
}

TEST_F(GenericSubscriberTest, ZeroHeaderStampFallsBackToWallClock)
{
    const std::string topic = "/gs_test_zero_stamp";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    int               id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    sensor_msgs::msg::Imu msg;   // header.stamp is 0/0
    msg.angular_velocity.x = 1.5;
    pub->publish(msg);

    ASSERT_TRUE(spin_until([&] { return sub.pending(id) > 0; }, 2000ms));

    FieldSample s;
    ASSERT_TRUE(sub.pop(id, s));
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
    EXPECT_LT(std::abs(now_ns - s.timestamp_ns), int64_t(1000000000));
    sub.stop();
}

// ===========================================================================
// Time base: receive time vs header stamp
// ===========================================================================

TEST(TimeSourceRule, ReceiveIgnoresTheStamp)
{
    const int64_t now = 100'000'000'000LL;
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Receive, now - 1'000'000'000'000LL, now), now);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Receive, 0, now), now);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Receive, now + 1, now), now);
}

TEST(TimeSourceRule, HeaderStampUsesStampWhenPresent)
{
    const int64_t now   = 100'000'000'000LL;
    const int64_t stamp = now - 1'000'000'000'000LL;
    EXPECT_EQ(choose_sample_time_ns(TimeSource::HeaderStamp, stamp, now), stamp);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::HeaderStamp, 0, now), now);
}

TEST(TimeSourceRule, AutoUsesStampOnlyNearTheClock)
{
    const int64_t now = 100'000'000'000LL;
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, now - 100'000'000LL, now),
              now - 100'000'000LL);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, now + 100'000'000LL, now),
              now + 100'000'000LL);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, now - 5'000'000'000LL, now),
              now - 5'000'000'000LL);   // the window edge is inclusive
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, now - 5'000'000'001LL, now), now);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, now + 5'000'000'001LL, now), now);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, now - 1'000'000'000'000LL, now), now);
    EXPECT_EQ(choose_sample_time_ns(TimeSource::Auto, 0, now), now);
}

TEST(TimeSourceRule, NamesRoundTripAndUnknownIsReceive)
{
    for (const TimeSource source : {TimeSource::Receive, TimeSource::HeaderStamp, TimeSource::Auto})
    {
        EXPECT_EQ(time_source_from_name(time_source_name(source)), source);
    }
    EXPECT_EQ(time_source_from_name(""), TimeSource::Receive);
    EXPECT_EQ(time_source_from_name("bogus"), TimeSource::Receive);
}

TEST_F(GenericSubscriberTest, ReceiveTimeKeepsSamplesNearNowWhenStampsAreFarBehind)
{
    const std::string topic = "/gs_test_time_receive";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    const int         id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    EXPECT_EQ(sub.field_time_source(id), TimeSource::Receive);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    FieldSample s;
    ASSERT_TRUE(publish_stamped_imu(sub, id, pub, 1000LL * 1000000000LL, s));

    EXPECT_EQ(s.timestamp_ns, s.receive_ns);
    EXPECT_LT(std::abs(bridge_->now_ns() - s.timestamp_ns), int64_t(5000000000));
    // Both times are recorded: the stamp is about 1000 s behind the receive time.
    EXPECT_NE(s.stamp_ns, 0LL);
    EXPECT_NEAR(static_cast<double>(s.receive_ns - s.stamp_ns) * 1e-9, 1000.0, 5.0);
    sub.stop();
}

TEST_F(GenericSubscriberTest, HeaderStampSourceUsesStampAndReportsSkew)
{
    const std::string topic = "/gs_test_time_stamp";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    const int         id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    sub.set_field_time_source(id, TimeSource::HeaderStamp);
    EXPECT_EQ(sub.field_time_source(id), TimeSource::HeaderStamp);
    EXPECT_DOUBLE_EQ(sub.stamp_skew_s(id), 0.0);   // nothing received yet
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    FieldSample s;
    ASSERT_TRUE(publish_stamped_imu(sub, id, pub, 1000LL * 1000000000LL, s));

    EXPECT_EQ(s.timestamp_ns, s.stamp_ns);
    EXPECT_NEAR(sub.stamp_skew_s(id), 1000.0, 5.0);
    sub.stop();
}

TEST_F(GenericSubscriberTest, AutoSourcePicksReceiveTimeForFarStampAndStampForNearStamp)
{
    const std::string topic = "/gs_test_time_auto";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    const int         id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    sub.set_field_time_source(id, TimeSource::Auto);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    FieldSample far_sample;
    ASSERT_TRUE(publish_stamped_imu(sub, id, pub, 1000LL * 1000000000LL, far_sample));
    EXPECT_EQ(far_sample.timestamp_ns, far_sample.receive_ns);

    FieldSample near_sample;
    ASSERT_TRUE(publish_stamped_imu(sub, id, pub, 100LL * 1000000LL, near_sample));
    EXPECT_EQ(near_sample.timestamp_ns, near_sample.stamp_ns);
    sub.stop();
}

TEST_F(GenericSubscriberTest, TimeSourceChangeAppliesToNewSamplesOnly)
{
    const std::string topic = "/gs_test_time_switch";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    const int         id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, 10);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    // Publish one sample under Receive, switch, publish another, pop both.
    sensor_msgs::msg::Imu first;
    first.header.stamp.sec = 123;
    pub->publish(first);
    ASSERT_TRUE(spin_until([&] { return sub.pending(id) >= 1; }, 2000ms));

    sub.set_field_time_source(id, TimeSource::HeaderStamp);
    sensor_msgs::msg::Imu second;
    second.header.stamp.sec = 456;
    pub->publish(second);
    ASSERT_TRUE(spin_until([&] { return sub.pending(id) >= 2; }, 2000ms));

    FieldSample a;
    FieldSample b;
    ASSERT_TRUE(sub.pop(id, a));
    ASSERT_TRUE(sub.pop(id, b));
    EXPECT_EQ(a.timestamp_ns, a.receive_ns);   // already buffered: keeps receive time
    EXPECT_EQ(b.timestamp_ns, 456LL * 1000000000LL);
    sub.stop();
}

TEST(SimTimeClock, NodeClockFollowsClockTopic)
{
    if (!rclcpp::ok())
        rclcpp::init(0, nullptr);

    Ros2Bridge bridge;
    bridge.set_use_sim_time(true);
    ASSERT_TRUE(bridge.init("gs_test_sim_time_node"));
    EXPECT_TRUE(bridge.use_sim_time());
    ASSERT_TRUE(bridge.start_spin());

    auto pub_node = rclcpp::Node::make_shared("gs_test_sim_time_pub");
    auto pub =
        pub_node->create_generic_publisher("/clock", "rosgraph_msgs/msg/Clock", rclcpp::ClockQoS());

    // rosgraph_msgs/msg/Clock = builtin_interfaces/Time { int32 sec; uint32 nanosec }:
    // CDR little-endian header, then t = 5 s.
    const uint8_t clock_cdr[12] =
        {0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    rclcpp::SerializedMessage clock_msg;
    clock_msg.reserve(sizeof(clock_cdr));
    std::memcpy(clock_msg.get_rcl_serialized_message().buffer, clock_cdr, sizeof(clock_cdr));
    clock_msg.get_rcl_serialized_message().buffer_length = sizeof(clock_cdr);

    // Before the first /clock message a sim-time node reports 0.  Publish until the
    // node has seen one (discovery takes a moment) or give up after 2 s.
    const auto deadline = std::chrono::steady_clock::now() + 2000ms;
    while (std::chrono::steady_clock::now() < deadline && bridge.now_seconds() < 1.0)
    {
        pub->publish(clock_msg);
        std::this_thread::sleep_for(20ms);
    }

    if (bridge.now_seconds() < 1.0)
        GTEST_SKIP() << "/clock did not reach the node within 2 s";

    EXPECT_NEAR(bridge.now_seconds(), 5.0, 0.5);
}

TEST_F(GenericSubscriberTest, ThousandMessagesWithStringFieldKeepValues)
{
    const std::string topic = "/gs_test_thousand";

    GenericSubscriber sub(bridge_->node(), topic, "sensor_msgs/msg/Imu", intr_);
    int               id = sub.add_field("angular_velocity.x");
    ASSERT_GE(id, 0);
    ASSERT_TRUE(sub.start());

    auto qos = rclcpp::QoS(rclcpp::KeepLast(2000)).reliable();
    auto pub = pub_node_->create_publisher<sensor_msgs::msg::Imu>(topic, qos);
    spin_until([&] { return pub->get_subscription_count() >= 1; }, 2000ms);

    constexpr int kCount = 1000;
    for (int i = 0; i < kCount; ++i)
    {
        sensor_msgs::msg::Imu msg;
        // Varying string length exercises init/fini of the reused buffer.
        msg.header.frame_id      = std::string(static_cast<size_t>(i % 64) + 1, 'a');
        msg.header.stamp.sec     = 100;
        msg.header.stamp.nanosec = static_cast<uint32_t>(i + 1);
        msg.angular_velocity.x   = static_cast<double>(i);
        pub->publish(msg);
        if (i % 50 == 49)
        {
            const size_t want = static_cast<size_t>(i + 1);
            spin_until([&] { return sub.pending(id) >= want; }, 3000ms);
        }
    }
    ASSERT_TRUE(spin_until([&] { return sub.pending(id) >= size_t(kCount); }, 5000ms));

    for (int i = 0; i < kCount; ++i)
    {
        FieldSample s;
        ASSERT_TRUE(sub.pop(id, s));
        EXPECT_DOUBLE_EQ(s.value, static_cast<double>(i));
    }
    FieldSample extra;
    EXPECT_FALSE(sub.pop(id, extra));
    sub.stop();
}

// ===========================================================================
// Thread safety
// ===========================================================================

namespace
{

// Publishes Float64 messages from its own thread until destroyed.
class BackgroundPublisher
{
   public:
    explicit BackgroundPublisher(rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr pub)
        : thread_(
              [this, pub]
              {
                  std_msgs::msg::Float64 msg;
                  while (!done_.load())
                  {
                      msg.data += 1.0;
                      pub->publish(msg);
                      std::this_thread::sleep_for(200us);
                  }
              })
    {
    }
    ~BackgroundPublisher()
    {
        done_.store(true);
        thread_.join();
    }

   private:
    std::atomic<bool> done_{false};
    std::thread       thread_;
};

template <typename Pred>
bool wait_for(Pred pred, std::chrono::milliseconds timeout = 1500ms)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    return pred();
}

}   // namespace

TEST_F(GenericSubscriberTest, FieldChangesAndStopWhilePublishing)
{
    const std::string     topic = "/gs_test_churn";
    std::atomic<uint64_t> delivered{0};

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_, 64);
    const int         base = sub.add_field("data");
    ASSERT_GE(base, 0);
    sub.set_field_callback(base, [&delivered](double, double) { delivered.fetch_add(1); });
    ASSERT_TRUE(sub.start());

    auto                pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 100);
    BackgroundPublisher publisher(pub);
    ASSERT_TRUE(wait_for([&] { return delivered.load() > 0; }));

    for (int i = 0; i < 1000; ++i)
    {
        const int id = sub.add_field("data");
        ASSERT_GE(id, 0);
        if (i % 2 == 0)
        {
            // Freed right after remove_field(): a late call would use freed memory.
            auto sink = std::make_unique<std::atomic<double>>(0.0);
            sub.set_field_callback(id, [p = sink.get()](double, double value) { p->store(value); });
            sub.remove_field(id);
        }
        else
        {
            sub.remove_field(id);
        }
    }
    EXPECT_EQ(sub.field_count(), 1u);

    sub.stop();
    const uint64_t after_stop = delivered.load();
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(delivered.load(), after_stop);
}

TEST_F(GenericSubscriberTest, StopFromInsideCallbackDoesNotDeadlock)
{
    const std::string topic = "/gs_test_self_stop";
    std::atomic<bool> stopped{false};

    GenericSubscriber sub(bridge_->node(), topic, "std_msgs/msg/Float64", intr_);
    const int         id = sub.add_field("data");
    ASSERT_GE(id, 0);
    sub.set_field_callback(id,
                           [&](double, double)
                           {
                               sub.stop();
                               stopped.store(true);
                           });
    ASSERT_TRUE(sub.start());

    auto                pub = pub_node_->create_publisher<std_msgs::msg::Float64>(topic, 10);
    BackgroundPublisher publisher(pub);
    EXPECT_TRUE(wait_for([&] { return stopped.load(); }));
    EXPECT_FALSE(sub.is_running());
    sub.stop();
}

// ===========================================================================
// main — register shared RclcppEnvironment
// ===========================================================================

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment);
    return RUN_ALL_TESTS();
}
