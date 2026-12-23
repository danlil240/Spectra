// Phase 4 path + pose adapter/display tests.

#include <chrono>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

#include <geometry_msgs/msg/pose_stamped.hpp>
#include <nav_msgs/msg/path.hpp>
#include <rclcpp/rclcpp.hpp>

#include "display/path_display.hpp"
#include "display/pose_display.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

using namespace spectra::adapters::ros2;

namespace
{
nav_msgs::msg::Path make_path()
{
    nav_msgs::msg::Path msg;
    msg.header.frame_id      = "map";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 700;
    msg.poses.resize(3);
    msg.poses[0].pose.position.x = 0.0;
    msg.poses[1].pose.position.x = 1.0;
    msg.poses[2].pose.position.x = 3.0;
    return msg;
}

geometry_msgs::msg::PoseStamped make_pose()
{
    geometry_msgs::msg::PoseStamped msg;
    msg.header.frame_id      = "base_link";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 900;
    msg.pose.position.x      = 1.5;
    msg.pose.position.y      = -0.5;
    msg.pose.orientation.w   = 1.0;
    return msg;
}

TransformStamp make_tf(const std::string& parent,
                       const std::string& child,
                       double             tx,
                       uint64_t           recv_ns)
{
    TransformStamp stamp;
    stamp.parent_frame = parent;
    stamp.child_frame  = child;
    stamp.tx           = tx;
    stamp.qw           = 1.0;
    stamp.recv_ns      = recv_ns;
    stamp.stamp_ns     = recv_ns;
    return stamp;
}
}   // namespace

TEST(PathAdapter, ComputesLengthAndBounds)
{
    const auto frame = adapt_path_message(make_path(), "/plan");
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->pose_count, 3u);
    ASSERT_EQ(frame->points.size(), 3u);
    EXPECT_DOUBLE_EQ(frame->start_point.x, 0.0);
    EXPECT_DOUBLE_EQ(frame->end_point.x, 3.0);
    EXPECT_DOUBLE_EQ(frame->path_length_m, 3.0);
    EXPECT_NEAR(frame->centroid.x, 4.0 / 3.0, 1e-6);
}

TEST(PathDisplay, ResolvesPathCentroidIntoFixedFrame)
{
    TfBuffer buffer;
    buffer.inject_transform(make_tf("world", "map", 10.0, 700));

    PathDisplay    display;
    DisplayContext context;
    context.fixed_frame = "world";
    context.tf_buffer   = &buffer;
    display.on_enable(context);

    auto frame = adapt_path_message(make_path(), "/plan");
    ASSERT_TRUE(frame.has_value());
    display.ingest_path_frame(*frame);
    display.on_update(0.016f);

    SceneManager scene;
    display.submit_renderables(scene);

    ASSERT_EQ(scene.entity_count(), 1u);
    EXPECT_EQ(scene.entities().front().type, "path");
    ASSERT_TRUE(scene.entities().front().polyline.has_value());
    EXPECT_EQ(scene.entities().front().polyline->data->points.size(), 3u);
    EXPECT_NEAR(scene.entities().front().polyline->data->points.front().x, -(4.0 / 3.0), 1e-6);
    EXPECT_NEAR(scene.entities().front().transform.translation.x, 10.0 + (4.0 / 3.0), 1e-6);
}

TEST(PoseDisplay, ComposesPoseWithFixedFrameTransform)
{
    TfBuffer buffer;
    buffer.inject_transform(make_tf("world", "base_link", 4.0, 900));

    PoseDisplay    display;
    DisplayContext context;
    context.fixed_frame = "world";
    context.tf_buffer   = &buffer;
    display.on_enable(context);

    auto frame = adapt_pose_stamped_message(make_pose(), "/pose");
    ASSERT_TRUE(frame.has_value());
    display.ingest_pose_frame(*frame);
    display.on_update(0.016f);

    SceneManager scene;
    display.submit_renderables(scene);

    ASSERT_EQ(scene.entity_count(), 1u);
    EXPECT_EQ(scene.entities().front().type, "pose");
    ASSERT_TRUE(scene.entities().front().arrow.has_value());
    EXPECT_NEAR(scene.entities().front().arrow->shaft_length, 0.8, 1e-6);
    EXPECT_NEAR(scene.entities().front().transform.translation.x, 5.5, 1e-6);
    EXPECT_NEAR(scene.entities().front().transform.translation.y, -0.5, 1e-6);
}

// --- Phase 6 expanded coverage ---

TEST(PathDisplay, AnEmptyPathRemovesTheOldOne)
{
    nav_msgs::msg::Path msg;
    msg.header.frame_id      = "map";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 100;

    PathDisplay    display;
    DisplayContext context;
    context.fixed_frame = "map";
    display.on_enable(context);
    const auto drawn = [&](const nav_msgs::msg::Path& path)
    {
        if (auto frame = adapt_path_message(path, "/plan"))
            display.ingest_path_frame(std::move(*frame));
        display.on_update(0.016f);
        SceneManager scene;
        display.submit_renderables(scene);
        return scene.entity_count();
    };
    nav_msgs::msg::Path plan = msg;
    plan.poses.resize(2);
    plan.poses[1].pose.position.x = 1.0;
    EXPECT_EQ(drawn(plan), 1u);
    EXPECT_EQ(drawn(msg), 0u);
}

TEST(PathAdapter, SinglePosePathHasZeroLength)
{
    nav_msgs::msg::Path msg;
    msg.header.frame_id      = "map";
    msg.header.stamp.sec     = 0;
    msg.header.stamp.nanosec = 100;
    msg.poses.resize(1);
    msg.poses[0].pose.position.x = 5.0;
    msg.poses[0].pose.position.y = 3.0;

    const auto frame = adapt_path_message(msg, "/plan");
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->pose_count, 1u);
    EXPECT_DOUBLE_EQ(frame->path_length_m, 0.0);
    EXPECT_DOUBLE_EQ(frame->start_point.x, 5.0);
    EXPECT_DOUBLE_EQ(frame->end_point.x, 5.0);
}

TEST(PathDisplay, ConfigBlobRoundTrip)
{
    PathDisplay display;
    display.deserialize_config_blob(
        "topic=/global_plan;line_width=3.00;alpha=0.80;pose_arrows=1;use_message_stamp=0;"
        "color=1,0,0,1");

    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("topic=/global_plan"), std::string::npos);
    EXPECT_NE(blob.find("line_width=3;"), std::string::npos);
    EXPECT_NE(blob.find("alpha=0.8;"), std::string::npos);
    EXPECT_NE(blob.find("color=1,0,0,1"), std::string::npos);
    EXPECT_NE(blob.find("pose_arrows=1"), std::string::npos);
    EXPECT_NE(blob.find("use_message_stamp=0"), std::string::npos);
}

TEST(PathDisplay, ConfigBlobEmptyNoOp)
{
    PathDisplay display;
    display.deserialize_config_blob("");
    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("line_width=2;"), std::string::npos);
}

TEST(PathDisplay, LatestFrameReturnsIngested)
{
    PathDisplay    display;
    DisplayContext context;
    context.fixed_frame = "world";
    display.on_enable(context);

    EXPECT_FALSE(display.latest_frame());

    auto frame = adapt_path_message(make_path(), "/plan");
    ASSERT_TRUE(frame.has_value());
    display.ingest_path_frame(*frame);

    ASSERT_TRUE(display.latest_frame());
    EXPECT_EQ(display.latest_frame()->pose_count, 3u);
}

TEST(PoseDisplay, ConfigBlobRoundTrip)
{
    PoseDisplay display;
    display.deserialize_config_blob("topic=/"
                                    "goal_pose;shaft_length=1.20;shaft_width=0.10;head_length=0.30;"
                                    "head_width=0.20;use_message_stamp=0;color=0,1,0,0.5");

    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("topic=/goal_pose"), std::string::npos);
    EXPECT_NE(blob.find("shaft_length=1.2;"), std::string::npos);
    EXPECT_NE(blob.find("head_length=0.3;"), std::string::npos);
    EXPECT_NE(blob.find("color=0,1,0,0.5"), std::string::npos);
    EXPECT_NE(blob.find("use_message_stamp=0"), std::string::npos);
}

TEST(PoseDisplay, ConfigBlobEmptyNoOp)
{
    PoseDisplay display;
    display.deserialize_config_blob("");
    const auto blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("shaft_length=0.8;"), std::string::npos);
}

TEST(PoseDisplay, LatestFrameReturnsIngested)
{
    PoseDisplay    display;
    DisplayContext context;
    context.fixed_frame = "world";
    display.on_enable(context);

    EXPECT_FALSE(display.latest_frame());

    auto frame = adapt_pose_stamped_message(make_pose(), "/pose");
    ASSERT_TRUE(frame.has_value());
    display.ingest_pose_frame(*frame);

    ASSERT_TRUE(display.latest_frame());
}

TEST(PathDisplay, ChosenColourIsDrawn)
{
    PathDisplay    display;
    DisplayContext context;
    context.fixed_frame = "world";
    display.deserialize_config_blob("topic=/plan;alpha=0.5;color=1,0,0,1");
    display.on_enable(context);
    display.ingest_path_frame(*adapt_path_message(make_path(), "/plan"));
    display.on_update(0.016f);
    SceneManager scene;
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 1u);
    EXPECT_FLOAT_EQ(scene.entities()[0].color.r, 1.0f);
    EXPECT_FLOAT_EQ(scene.entities()[0].color.g, 0.0f);
    EXPECT_FLOAT_EQ(scene.entities()[0].color.a, 0.5f);
}

// A planner that restarts with another QoS must not leave the old plan on screen.
TEST(PathDisplay, FollowsAPublisherThatComesBackWithAnotherQos)
{
    if (!rclcpp::ok())
        rclcpp::init(0, nullptr);
    {
        auto           node = std::make_shared<rclcpp::Node>("path_qos_display_test");
        TopicDiscovery discovery(node);
        TfBuffer       buffer;

        const auto latched = rclcpp::QoS(rclcpp::KeepLast(1)).reliable().transient_local();
        const auto plain   = rclcpp::QoS(rclcpp::KeepLast(1)).best_effort();

        rclcpp::Publisher<nav_msgs::msg::Path>::SharedPtr publisher;

        PathDisplay display;
        display.set_topic("/qos_plan");
        DisplayContext context;
        context.node            = node;
        context.topic_discovery = &discovery;
        context.tf_buffer       = &buffer;
        context.fixed_frame     = "map";
        display.on_enable(context);

        // Runs the display until it shows a path with `poses` poses.
        const auto shows = [&](size_t poses, bool publish)
        {
            nav_msgs::msg::Path msg = make_path();
            msg.poses.resize(poses);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (std::chrono::steady_clock::now() < deadline)
            {
                if (publish)
                    publisher->publish(msg);
                discovery.refresh();
                display.on_update(0.016f);
                rclcpp::executors::SingleThreadedExecutor().spin_node_some(node);
                const auto frame = display.latest_frame();
                if (frame && frame->points.size() == poses)
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            return false;
        };

        publisher = node->create_publisher<nav_msgs::msg::Path>("/qos_plan", latched);
        ASSERT_TRUE(shows(3, true));

        // Weaker than what the display asked for: the two do not match.
        publisher = node->create_publisher<nav_msgs::msg::Path>("/qos_plan", plain);
        EXPECT_TRUE(shows(4, true));

        // Latched again, with its only message sent before the display looks.
        publisher = node->create_publisher<nav_msgs::msg::Path>("/qos_plan", latched);
        nav_msgs::msg::Path last = make_path();
        last.poses.resize(5);
        publisher->publish(last);
        EXPECT_TRUE(shows(5, false));

        display.on_disable();
    }
    rclcpp::shutdown();
}
