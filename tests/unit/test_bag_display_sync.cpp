// test_bag_display_sync.cpp — BagDisplaySync reads each bag message once while
// the playhead moves forward, resets on a backward move, and reads nothing when
// nobody needs the result.
//
// The bag is a real rosbag2 bag: /tf (a frame moving along x), /tf_static (one
// fixed transform) and /other (messages the sync must not read).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <diagnostic_msgs/msg/diagnostic_array.hpp>
#include <geometry_msgs/msg/transform_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rcl_interfaces/msg/log.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <rosbag2_cpp/writer.hpp>
#include <rosbag2_storage/serialized_bag_message.hpp>
#include <rosbag2_storage/storage_options.hpp>
#include <rosbag2_storage/topic_metadata.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/float64.hpp>
#include <std_msgs/msg/string.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "bag_display_sync.hpp"
#include "bag_feed.hpp"
#include "bag_message_compat.hpp"
#include "bag_player.hpp"
#include "display/odometry_display.hpp"
#include "display/robot_model_display.hpp"
#include "message_introspector.hpp"
#include "plugin/ros_plugin_bag.hpp"
#include "ros2_bridge.hpp"
#include "ros_core.hpp"
#include "ros_log_viewer.hpp"
#include "ros_panels.hpp"
#include "tf/tf_buffer.hpp"

using namespace spectra::adapters::ros2;

namespace fs = std::filesystem;

namespace
{

constexpr int64_t kStartNs    = 1000LL * 1000000000LL;
constexpr int64_t kStepNs     = 100000000LL;   // 0.1 s
constexpr int     kTfCount    = 101;           // 0.0 s .. 10.0 s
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
    ts.header.frame_id         = parent;
    ts.child_frame_id          = child;
    ts.header.stamp.sec        = static_cast<int32_t>(stamp_ns / 1000000000LL);
    ts.header.stamp.nanosec    = static_cast<uint32_t>(stamp_ns % 1000000000LL);
    ts.transform.translation.x = x;
    ts.transform.rotation.w    = 1.0;
    return ts;
}

std::string make_bag_dir(const std::string& name)
{
    const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::string("/tmp/spectra_bagsync_test_") + name + "_" + std::to_string(ns);
}

// /tf_static: base -> sensor (x = 1) at the start. /tf: map -> base (x = time in
// seconds) every 0.1 s. /other: a Float64 every 0.1 s. /odom: the same motion as
// /tf. /robot_description at the start, /joint_states every 0.1 s.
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
        meta.name = "/odom";
        meta.type = "nav_msgs/msg/Odometry";
        writer.create_topic(meta);
        meta.name = "/robot_description";
        meta.type = "std_msgs/msg/String";
        writer.create_topic(meta);
        meta.name = "/joint_states";
        meta.type = "sensor_msgs/msg/JointState";
        writer.create_topic(meta);

        std_msgs::msg::String description;
        description.data = "<robot name='r'><link name='base'/><link name='arm'/>"
                           "<joint name='j' type='prismatic'><parent link='base'/>"
                           "<child link='arm'/><axis xyz='0 0 1'/></joint></robot>";
        write_message(writer, "/robot_description", kStartNs, description);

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

                nav_msgs::msg::Odometry odometry;
                odometry.header               = tf_msg.transforms.front().header;
                odometry.child_frame_id       = "base";
                odometry.pose.pose.position.x = static_cast<double>(i) * 0.1;
                write_message(writer, "/odom", t_ns, odometry);

                sensor_msgs::msg::JointState joints;
                joints.name     = {"j"};
                joints.position = {static_cast<double>(i)};
                write_message(writer, "/joint_states", t_ns, joints);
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
        return buffer.lookup_transform(
            "sensor",
            "map",
            static_cast<uint64_t>(kStartNs) + static_cast<uint64_t>(playhead_sec * 1e9));
    }

    std::string    bag_dir_;
    BagDisplaySync sync_;
    TfBuffer       tf_;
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

TEST_F(BagDisplaySyncTest, ALongWayIsReadInParts)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    sync_.set_frame_budget(std::chrono::nanoseconds(0));   // one message per call

    sync_to(sync_, tf_, 8.0, true);
    EXPECT_LE(sync_.sync_messages_read(), 1u);
    EXPECT_TRUE(sync_.behind());

    // The playhead is dragged on and on: a jump under way is finished first, and then goes
    // to where the playhead is by then.
    for (int i = 0; i < 40; ++i)
        sync_to(sync_, tf_, 7.0 - 0.05 * i, true);
    EXPECT_EQ(sync_.resync_count(), 1u);

    int calls = 0;
    while (sync_.behind() && ++calls < 100000)
    {
        sync_to(sync_, tf_, 5.0, true);   // the playhead rests
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    EXPECT_FALSE(sync_.behind());
    EXPECT_EQ(sync_.resync_count(), 2u);

    BagDisplaySync fresh;
    TfBuffer       fresh_buffer;
    ASSERT_TRUE(fresh.open(bag_dir_));
    sync_to(fresh, fresh_buffer, 5.0, true);
    EXPECT_FALSE(fresh.behind());
    ASSERT_TRUE(lookup(tf_, 5.0).ok);
    EXPECT_DOUBLE_EQ(lookup(tf_, 5.0).tx, lookup(fresh_buffer, 5.0).tx);

    sync_to(sync_, tf_, 2.0, true);
    EXPECT_EQ(sync_.resync_count(), 3u);
}

// The bag was read from its start for every step back.
TEST_F(BagDisplaySyncTest, AStepBackReadsWhatThePlayheadNeeds)
{
    TfBuffer          fresh_buffer;
    RobotModelDisplay robot;
    OdometryDisplay   odometry;
    odometry.set_topic("/odom");
    DisplayContext context;
    context.fixed_frame = "map";
    context.tf_buffer   = &tf_;
    robot.on_enable(context);
    odometry.on_enable(context);

    tf_.set_cache_duration_s(2.0);
    ASSERT_TRUE(sync_.open(bag_dir_));
    const auto play_to = [&](double seconds, std::vector<DisplayPlugin*> displays)
    {
        sync_.sync_to_playhead(seconds, kStartNs, tf_, displays, true);
        for (DisplayPlugin* display : displays)
            display->on_update(0.0f);
    };
    play_to(9.5, {});
    const uint64_t before = sync_.sync_messages_read();
    play_to(9.0, {});
    EXPECT_LE(sync_.sync_messages_read() - before, 21u);   // 2 s of /tf at 10 Hz

    BagDisplaySync fresh;
    fresh_buffer.set_cache_duration_s(2.0);
    ASSERT_TRUE(fresh.open(bag_dir_));
    sync_to(fresh, fresh_buffer, 9.0, true);
    ASSERT_TRUE(lookup(tf_, 8.0).ok);
    EXPECT_DOUBLE_EQ(lookup(tf_, 8.0).tx, lookup(fresh_buffer, 8.0).tx);
    EXPECT_EQ(sync_.static_messages_read(), 1u);

    // Published once, at the start, and still the robot's description.
    play_to(8.5, {&robot});
    EXPECT_EQ(robot.robot_description().links.size(), 2u);
    EXPECT_NEAR(robot.link_transform("arm").translation.z, 85.0, 1e-9);

    // A display that is switched on while the playhead rests gets its picture.
    play_to(8.5, {&robot, &odometry});
    EXPECT_NEAR(odometry.trail().back().x, 8.5, 1e-9);
}

TEST_F(BagDisplaySyncTest, ThePlayerReadsOnlyTheTopicsThatAreShown)
{
    BagPlayer player;
    player.set_topics({});
    ASSERT_TRUE(player.open(bag_dir_));
    std::vector<std::pair<std::string, int64_t>> given;
    player.set_on_raw_message(
        [&](const BagMessage& m)
        { given.emplace_back(m.topic, (m.timestamp_ns - kStartNs) / kStepNs); });
    player.play();
    player.advance(6.0);
    EXPECT_EQ(player.reader_messages_read(), 0u);
    EXPECT_DOUBLE_EQ(player.playhead_sec(), 6.0);
    player.pause();

    // The panel opens, or shows another topic, at rest: the message of that time.
    player.set_topics({{"/other"}});
    EXPECT_TRUE(player.behind());
    player.advance(0.0);
    EXPECT_FALSE(player.behind());
    using Given = std::vector<std::pair<std::string, int64_t>>;
    EXPECT_EQ(given, (Given{{"/other", 60}}));

    // A drag: only the place where a frame is drawn counts.
    given.clear();
    for (int i = 0; i < 50; ++i)
        player.seek(5.0 - 0.05 * i);
    player.seek(3.05);
    player.advance(0.0);
    EXPECT_EQ(given, (Given{{"/other", 30}}));

    given.clear();
    player.play();
    player.advance(0.2);
    EXPECT_EQ(given, (Given{{"/other", 31}, {"/other", 32}}));
    player.advance(100.0);
    EXPECT_EQ(given.size(), 70u);
    EXPECT_EQ(given.back().second, 100);
}

// Without waiting for the reader: the frame is not held, and nothing is lost.
TEST_F(BagDisplaySyncTest, TheFrameDoesNotWaitForTheReader)
{
    BagPlayerConfig config;
    config.frame_budget = std::chrono::milliseconds(5);
    BagPlayer player(config);
    ASSERT_TRUE(player.open(bag_dir_));
    std::vector<int64_t> times;
    player.set_on_raw_message([&](const BagMessage& m) { times.push_back(m.timestamp_ns); });
    player.play();
    for (int i = 0; i < 5000 && player.is_playing(); ++i)
    {
        player.advance(1.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(player.is_stopped());
    EXPECT_EQ(times.size(), player.metadata().message_count);
    EXPECT_TRUE(std::is_sorted(times.begin(), times.end()));
}

// The next message does not fit, but the queue is not filled to its last byte either: the
// reader waited for room and the jump for the rest of it.
TEST_F(BagDisplaySyncTest, AJumpLongerThanTheQueueArrives)
{
    BagReader reader;
    ASSERT_TRUE(reader.open(bag_dir_));
    BagFeed feed;
    feed.open(std::move(reader));
    feed.set_queue_bytes(100);   // eight messages of 12 bytes
    feed.set_topics({{"/other", BagFeedTopic::ALL}});

    int        restarts = 0;
    int        messages = 0;
    bool       done     = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done && std::chrono::steady_clock::now() < deadline)
    {
        done = feed.move_to(
            kStartNs + 5 * 1000000000LL,
            std::chrono::milliseconds(5),
            [&] { ++restarts; },
            [&](BagMessage&&)
            {
                ++messages;
                return true;
            });
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    EXPECT_TRUE(done);
    EXPECT_EQ(restarts, 1);
    EXPECT_EQ(messages, 51);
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

TEST_F(BagDisplaySyncTest, FeedsOdometryAndRobotModel)
{
    ASSERT_TRUE(sync_.open(bag_dir_));
    DisplayContext context;
    context.fixed_frame = "map";
    context.tf_buffer   = &tf_;
    OdometryDisplay odometry;
    odometry.set_topic("/odom");
    odometry.on_enable(context);
    RobotModelDisplay robot;
    robot.on_enable(context);

    const auto play_to = [&](double seconds)
    {
        sync_.sync_to_playhead(seconds, kStartNs, tf_, {&odometry, &robot}, false);
        odometry.on_update(0.0f);
        robot.on_update(0.0f);
    };
    play_to(5.0);
    EXPECT_NEAR(odometry.trail().back().x, 5.0, 1e-9);
    EXPECT_NEAR(static_cast<double>(odometry.trail().size()), 51.0, 1.0);
    EXPECT_EQ(robot.robot_description().links.size(), 2u);
    EXPECT_NEAR(robot.link_transform("arm").translation.x, 5.0, 1e-9);    // base from /tf
    EXPECT_NEAR(robot.link_transform("arm").translation.z, 50.0, 1e-9);   // /joint_states

    play_to(1.0);   // back: no trail from the future
    EXPECT_NEAR(odometry.trail().back().x, 1.0, 1e-9);
    EXPECT_NEAR(static_cast<double>(odometry.trail().size()), 11.0, 1.0);
    EXPECT_NEAR(robot.link_transform("arm").translation.z, 10.0, 1e-9);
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

TEST_F(BagDisplaySyncTest, PlayerOpenReadsNoMessages)
{
    auto player = std::make_unique<BagPlayer>();

    ASSERT_TRUE(player->open(bag_dir_));
    EXPECT_EQ(player->reader_messages_read(), 0u);
    EXPECT_EQ(player->bag_open_count(), 1u);
}

// Live and recorded messages of one topic must not mix in the 3D view.
TEST_F(BagDisplaySyncTest, DisplaysLeaveTheLiveTopicsWhileABagIsOpen)
{
    RosCoreConfig config;
    config.node_name = "bag_or_live";
    RosCore core(config);
    ASSERT_TRUE(core.init(0, nullptr));
    auto node      = rclcpp::Node::make_shared("bag_or_live_publisher");
    auto publisher = node->create_publisher<nav_msgs::msg::Odometry>("/odom", 10);

    auto odometry = core.display_registry().create("odometry");
    ASSERT_NE(odometry, nullptr);
    odometry->set_topic("/odom");
    core.add_display(std::move(odometry));

    const auto subscribed = [&](bool wanted)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while ((publisher->get_subscription_count() > 0) != wanted
               && std::chrono::steady_clock::now() < deadline)
        {
            core.discovery()->refresh();
            core.refresh_scene(0.016f, RosSceneFrame{});
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return publisher->get_subscription_count() > 0;
    };
    EXPECT_TRUE(subscribed(true));

    ASSERT_TRUE(core.bag_player()->open(bag_dir_));
    ASSERT_TRUE(core.bag_display_sync()->open(bag_dir_));
    EXPECT_FALSE(subscribed(false));
    EXPECT_EQ(core.display_context(nullptr).node, nullptr);
    EXPECT_NE(core.display_context(nullptr).live_node, nullptr);

    core.bag_player()->close();
    core.bag_display_sync()->close();
    core.reset_bag_display_state();
    EXPECT_TRUE(subscribed(true));
}

struct NoActions final : RosPanelActions
{
    void request_select_topic(const std::string&, const std::string&) override {}
    void request_plot(const std::string&, const std::string&) override {}
    void request_plot_field(const std::string&, const std::string&, const std::string&) override {}
    void request_plot_drop(const FieldDragPayload&, PlotTarget) override {}
    void request_show_panel(const char*) override {}
    void request_show_log_time(int64_t) override {}
    bool request_open_bag(const std::string&) override { return false; }
    void request_close_bag() override {}
    bool is_favorite_topic(const std::string&) const override { return false; }
    void toggle_favorite_topic(const std::string&) override {}
    void request_fixed_frame(const std::string&) override {}
};

// /rosout: a message each second for 10 s, stamped 2 s before it was recorded.
// /diagnostics: "a" and "b" take turns every 0.5 s; "a" warns from 5 s on.
std::string write_log_bag()
{
    const std::string               dir = make_bag_dir("log");
    rosbag2_storage::StorageOptions opts;
    opts.uri        = dir;
    opts.storage_id = "sqlite3";
    rosbag2_cpp::Writer writer;
    writer.open(opts);
    rosbag2_storage::TopicMetadata meta;
    meta.serialization_format = "cdr";
    meta.name                 = "/rosout";
    meta.type                 = "rcl_interfaces/msg/Log";
    writer.create_topic(meta);
    meta.name = "/diagnostics";
    meta.type = "diagnostic_msgs/msg/DiagnosticArray";
    writer.create_topic(meta);
    for (int i = 0; i < 20; ++i)
    {
        const int64_t t_ns = kStartNs + i * 5 * kStepNs;
        if (i % 2 == 0)
        {
            rcl_interfaces::msg::Log log;
            log.stamp.sec = static_cast<int32_t>(t_ns / 1000000000LL) - 2;
            log.level     = 30;
            log.name      = "driver";
            log.msg       = "recorded " + std::to_string(i / 2);
            write_message(writer, "/rosout", t_ns, log);
        }
        diagnostic_msgs::msg::DiagnosticArray  array;
        diagnostic_msgs::msg::DiagnosticStatus status;
        status.name    = i % 2 == 0 ? "a" : "b";
        status.level   = i % 2 == 0 && i >= 10 ? 1 : 0;
        status.message = std::to_string(i);
        array.status.push_back(status);
        write_message(writer, "/diagnostics", t_ns, array);
    }
    return dir;
}

TEST(BagPanels, LogViewerAndDiagnosticsShowTheOpenBag)
{
    const std::string dir = write_log_bag();
    RosCoreConfig     config;
    config.node_name = "bag_panels";
    RosCore core(config);
    ASSERT_TRUE(core.init(0, nullptr));
    ASSERT_TRUE(core.start());
    NoActions    actions;
    RosPluginBag bag(core);
    RosPanels    panels(core, actions);
    bag.add_window(panels);

    auto node = rclcpp::Node::make_shared("bag_panels_robot");
    auto live = node->create_publisher<diagnostic_msgs::msg::DiagnosticArray>("/diagnostics", 10);
    const auto until = [&](const auto& pred)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (!pred() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return pred();
    };
    EXPECT_TRUE(until([&] { return live->get_subscription_count() == 1; }));

    std::string error;
    ASSERT_TRUE(bag.open(dir, error)) << error;
    EXPECT_FALSE(core.log_viewer()->is_subscribed());
    EXPECT_TRUE(until([&] { return live->get_subscription_count() == 0; }));

    // Nobody looks at the panels: nothing is read.
    double     now_s = 0.0;
    const auto frame = [&](bool shown, double dt = 0.0)
    {
        now_s += 0.02;
        if (shown)
        {
            panels.log_viewer().note_shown();
            panels.diagnostics().note_shown();
        }
        panels.poll(now_s, 0.02f);
        bag.advance(dt);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    for (int i = 0; i < 20; ++i)
        frame(false);
    EXPECT_TRUE(panels.log_viewer().shown_entries().empty());
    EXPECT_FALSE(bag.reading_log());

    // The whole log, for finding a place in the bag.
    const auto settle = [&]
    {
        frame(true);
        for (int i = 0; i < 1000 && (bag.reading_log() || core.bag_player()->behind()); ++i)
            frame(true);
    };
    settle();
    EXPECT_EQ(core.log_viewer()->source(), RosLogViewer::Source::Bag);
    const std::vector<LogEntry> entries = panels.log_viewer().shown_entries();
    ASSERT_EQ(entries.size(), 10u);
    EXPECT_EQ(entries.front().message, "recorded 0");
    EXPECT_EQ(entries.front().severity, LogSeverity::Warn);
    EXPECT_EQ(entries.front().bag_ns, kStartNs);
    EXPECT_EQ(entries.front().stamp_ns, kStartNs - 2000000000LL);
    EXPECT_EQ(entries.back().message, "recorded 9");

    // The components at the playhead, of every node that reported.
    const auto state = [&](const char* name) -> std::string
    {
        const auto& components = panels.diagnostics().model().components;
        const auto  it         = components.find(name);
        return it == components.end()
                   ? "none"
                   : diag_level_name(it->second.level) + (" " + it->second.message);
    };
    EXPECT_EQ(state("a"), "OK 0");
    EXPECT_EQ(state("b"), "none");
    core.bag_player()->seek(7.2);
    settle();
    EXPECT_EQ(state("a"), "WARN 14");
    EXPECT_EQ(state("b"), "OK 13");
    core.bag_player()->seek(3.2);
    settle();
    EXPECT_EQ(state("a"), "OK 6");
    EXPECT_EQ(state("b"), "OK 5");
    core.bag_player()->play();
    frame(true, 0.5);
    settle();
    EXPECT_EQ(state("b"), "OK 7");
    EXPECT_EQ(panels.diagnostics().model().count_stale, 0);

    bag.close();
    EXPECT_TRUE(panels.log_viewer().shown_entries().empty());
    EXPECT_EQ(state("a"), "none");
    EXPECT_TRUE(core.log_viewer()->is_subscribed());
    EXPECT_TRUE(until([&] { return live->get_subscription_count() == 1; }));

    bag.remove_window(panels);
    panels.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment());
    return RUN_ALL_TESTS();
}
