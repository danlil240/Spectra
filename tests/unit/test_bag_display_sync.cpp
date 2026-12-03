// test_bag_display_sync.cpp — BagDisplaySync reads each bag message once while
// the playhead moves forward, resets on a backward move, and reads nothing when
// nobody needs the result.
//
// The bag is a real rosbag2 bag: /tf (a frame moving along x), /tf_static (one
// fixed transform) and /other (messages the sync must not read).

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <geometry_msgs/msg/transform_stamped.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <rosbag2_cpp/writer.hpp>
#include <rosbag2_storage/serialized_bag_message.hpp>
#include <rosbag2_storage/storage_options.hpp>
#include <rosbag2_storage/topic_metadata.hpp>
#include <std_msgs/msg/float64.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "bag_display_sync.hpp"
#include "bag_message_compat.hpp"
#include "bag_player.hpp"
#include "message_introspector.hpp"
#include "ros2_bridge.hpp"
#include "ros_plot_manager.hpp"
#include "tf/tf_buffer.hpp"

using namespace spectra::adapters::ros2;

namespace fs = std::filesystem;

namespace
{

constexpr int64_t kStartNs   = 1000LL * 1000000000LL;
constexpr int64_t kStepNs    = 100000000LL;   // 0.1 s
constexpr int     kTfCount   = 101;           // 0.0 s .. 10.0 s
constexpr int     kOtherCount = 101;

template <typename MsgT>
void write_message(rosbag2_cpp::Writer& writer,
                   const std::string&   topic,
                   int64_t              time_ns,
                   const MsgT&          message)
{
    rclcpp::Serialization<MsgT> serializer;
    rclcpp::SerializedMessage   serialized;
    serializer.serialize_message(&message, &serialized);
    const auto& raw = serialized.get_rcl_serialized_message();

    auto bag_msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
    bag_msg->topic_name = topic;
    bag_compat::set_bag_message_timestamp(*bag_msg, time_ns);
    bag_msg->serialized_data                  = std::make_shared<rcutils_uint8_array_t>();
    bag_msg->serialized_data->allocator       = rcutils_get_default_allocator();
    bag_msg->serialized_data->buffer_length   = raw.buffer_length;
    bag_msg->serialized_data->buffer_capacity = raw.buffer_length;
    bag_msg->serialized_data->buffer          = new uint8_t[raw.buffer_length];
    std::memcpy(bag_msg->serialized_data->buffer, raw.buffer, raw.buffer_length);
    writer.write(bag_msg);
}

geometry_msgs::msg::TransformStamped make_transform(const std::string& parent,
                                                    const std::string& child,
                                                    int64_t            stamp_ns,
                                                    double             x)
{
    geometry_msgs::msg::TransformStamped ts;
    ts.header.frame_id            = parent;
    ts.child_frame_id             = child;
    ts.header.stamp.sec           = static_cast<int32_t>(stamp_ns / 1000000000LL);
    ts.header.stamp.nanosec       = static_cast<uint32_t>(stamp_ns % 1000000000LL);
    ts.transform.translation.x    = x;
    ts.transform.rotation.w       = 1.0;
    return ts;
}

std::string make_bag_dir(const std::string& name)
{
    const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::string("/tmp/spectra_bagsync_test_") + name + "_" + std::to_string(ns);
}

// /tf_static: base -> sensor (x = 1) at the start. /tf: map -> base (x = time in
// seconds) every 0.1 s. /other: a Float64 every 0.1 s.
std::string write_tf_bag(const std::string& name)
{
    const std::string dir = make_bag_dir(name);
    try
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = dir;
        opts.storage_id = "sqlite3";
        rosbag2_cpp::Writer writer;
        writer.open(opts);

        rosbag2_storage::TopicMetadata meta;
        meta.serialization_format = "cdr";
        meta.name                 = "/tf";
        meta.type                 = "tf2_msgs/msg/TFMessage";
        writer.create_topic(meta);
        meta.name = "/tf_static";
        writer.create_topic(meta);
        meta.name = "/other";
        meta.type = "std_msgs/msg/Float64";
        writer.create_topic(meta);

        tf2_msgs::msg::TFMessage static_msg;
        static_msg.transforms.push_back(make_transform("base", "sensor", kStartNs, 1.0));
        write_message(writer, "/tf_static", kStartNs, static_msg);

        for (int i = 0; i < kTfCount; ++i)
        {
            const int64_t            t_ns = kStartNs + i * kStepNs;
            tf2_msgs::msg::TFMessage tf_msg;
            tf_msg.transforms.push_back(
                make_transform("map", "base", t_ns, static_cast<double>(i) * 0.1));
            write_message(writer, "/tf", t_ns, tf_msg);

            if (i < kOtherCount)
            {
                std_msgs::msg::Float64 other;
                other.data = static_cast<double>(i);
                write_message(writer, "/other", t_ns, other);
            }
        }
    }
    catch (...)
    {
        return {};
    }
    return dir;
}

class RclcppEnvironment : public ::testing::Environment
{
   public:
    void SetUp() override
    {
        if (!rclcpp::ok())
        {
            int    argc = 0;
            char** argv = nullptr;
            rclcpp::init(argc, argv);
        }
    }
    void TearDown() override
    {
        if (rclcpp::ok())
            rclcpp::shutdown();
    }
};

class BagDisplaySyncTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        bag_dir_ = write_tf_bag("sync");
        ASSERT_FALSE(bag_dir_.empty());
    }

    void TearDown() override
    {
        sync_.close();
        std::error_code ec;
        fs::remove_all(bag_dir_, ec);
    }

    void sync_to(BagDisplaySync& sync, TfBuffer& buffer, double playhead_sec, bool tf_consumer)
    {
        sync.sync_to_playhead(playhead_sec, kStartNs, buffer, {}, tf_consumer);
    }

    static TransformResult lookup(const TfBuffer& buffer, double playhead_sec)
    {
        return buffer.lookup_transform("sensor",
                                       "map",
                                       static_cast<uint64_t>(kStartNs)
                                           + static_cast<uint64_t>(playhead_sec * 1e9));
    }

    std::string     bag_dir_;
    BagDisplaySync  sync_;
    TfBuffer        tf_;
};

}   // namespace

TEST_F(BagDisplaySyncTest, OpenOpensOnceAndReadsNothing)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    EXPECT_EQ(sync_.reader_open_count(), 1u);
    EXPECT_EQ(sync_.sync_messages_read(), 0u);
    EXPECT_EQ(sync_.static_messages_read(), 0u);
    EXPECT_EQ(sync_.static_transform_count(), 0u);
}

TEST_F(BagDisplaySyncTest, ForwardStepsReadEachMessageOnce)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    for (int i = 1; i <= 100; ++i)
        sync_to(sync_, tf_, static_cast<double>(i) * 0.1, true);

    // /tf has 101 messages; /other is filtered out. Quadratic re-reading would
    // be in the thousands.
    EXPECT_GE(sync_.sync_messages_read(), static_cast<uint64_t>(kTfCount - 1));
    EXPECT_LT(sync_.sync_messages_read(), static_cast<uint64_t>(2 * kTfCount));
    EXPECT_EQ(sync_.resync_count(), 1u);
    EXPECT_EQ(sync_.static_messages_read(), 1u);
    EXPECT_TRUE(lookup(tf_, 10.0).ok);
}

TEST_F(BagDisplaySyncTest, UnchangedPlayheadReadsNothing)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 5.0, true);
    const uint64_t after_first = sync_.sync_messages_read();
    sync_to(sync_, tf_, 5.0, true);
    EXPECT_EQ(sync_.sync_messages_read(), after_first);
    EXPECT_EQ(sync_.resync_count(), 1u);
}

TEST_F(BagDisplaySyncTest, BackwardSeekMatchesFreshSync)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 8.0, true);
    sync_to(sync_, tf_, 3.0, true);
    EXPECT_EQ(sync_.resync_count(), 2u);

    BagDisplaySync fresh;
    TfBuffer       fresh_buffer;
    ASSERT_TRUE(fresh.open(bag_dir_));
    sync_to(fresh, fresh_buffer, 3.0, true);

    const TransformResult a = lookup(tf_, 3.0);
    const TransformResult b = lookup(fresh_buffer, 3.0);
    ASSERT_TRUE(a.ok);
    ASSERT_TRUE(b.ok);
    EXPECT_DOUBLE_EQ(a.tx, b.tx);
    EXPECT_DOUBLE_EQ(a.ty, b.ty);
    EXPECT_DOUBLE_EQ(a.tz, b.tz);
    EXPECT_EQ(tf_.frame_count(), fresh_buffer.frame_count());
}

TEST_F(BagDisplaySyncTest, ForwardAfterBackwardKeepsReading)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 8.0, true);
    sync_to(sync_, tf_, 3.0, true);
    sync_to(sync_, tf_, 4.0, true);
    EXPECT_EQ(sync_.resync_count(), 2u);

    BagDisplaySync fresh;
    TfBuffer       fresh_buffer;
    ASSERT_TRUE(fresh.open(bag_dir_));
    sync_to(fresh, fresh_buffer, 4.0, true);
    EXPECT_DOUBLE_EQ(lookup(tf_, 4.0).tx, lookup(fresh_buffer, 4.0).tx);
}

TEST_F(BagDisplaySyncTest, NothingEnabledReadsNothing)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 5.0, false);
    sync_to(sync_, tf_, 2.0, false);

    EXPECT_EQ(sync_.sync_messages_read(), 0u);
    EXPECT_EQ(sync_.static_messages_read(), 0u);
    EXPECT_EQ(sync_.resync_count(), 0u);
    EXPECT_EQ(tf_.frame_count(), 0u);
}

TEST_F(BagDisplaySyncTest, StaticTransformSurvivesBackwardSeek)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 6.0, true);
    ASSERT_TRUE(tf_.has_frame("sensor"));

    sync_to(sync_, tf_, 0.0, true);
    EXPECT_TRUE(tf_.has_frame("sensor"));
    EXPECT_EQ(sync_.static_transform_count(), 1u);
    // Read once per open(), not once per seek.
    EXPECT_EQ(sync_.static_messages_read(), 1u);
    EXPECT_EQ(sync_.reader_open_count(), 1u);
}

TEST_F(BagDisplaySyncTest, ReopenReadsStaticAgain)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 1.0, true);
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_to(sync_, tf_, 1.0, true);
    EXPECT_EQ(sync_.static_messages_read(), 2u);
    EXPECT_EQ(sync_.reader_open_count(), 2u);
}

TEST_F(BagDisplaySyncTest, PlayerOpenReadsNoMessagesOnCallingThread)
{
    Ros2Bridge                           bridge;
    auto                                 intr = std::make_unique<MessageIntrospector>();
    auto                                 mgr  = std::make_unique<RosPlotManager>(bridge, *intr);
    auto                                 player = std::make_unique<BagPlayer>(*mgr, *intr);

    ASSERT_TRUE(player->open(bag_dir_));
    EXPECT_EQ(player->reader_messages_read(), 0u);

    // The activity scan is a worker's job: it has its own reader and the bands
    // are there once it is done.
    player->wait_for_activity_scan();
    EXPECT_EQ(player->reader_messages_read(), 0u);
    EXPECT_EQ(player->bag_open_count(), 2u);
    EXPECT_GE(player->scan_messages_read(), static_cast<uint64_t>(kTfCount));
    EXPECT_FALSE(player->topic_activity_bands().empty());
    EXPECT_FALSE(player->activity_scan_running());
}

TEST_F(BagDisplaySyncTest, PlayerCloseCancelsScan)
{
    Ros2Bridge                           bridge;
    auto                                 intr = std::make_unique<MessageIntrospector>();
    auto                                 mgr  = std::make_unique<RosPlotManager>(bridge, *intr);
    auto                                 player = std::make_unique<BagPlayer>(*mgr, *intr);

    ASSERT_TRUE(player->open(bag_dir_));
    player->close();
    EXPECT_FALSE(player->activity_scan_running());
    EXPECT_TRUE(player->topic_activity_bands().empty());
    player.reset();   // destructor joins nothing left behind
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment());
    return RUN_ALL_TESTS();
}
