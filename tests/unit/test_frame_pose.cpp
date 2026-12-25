// Poses of messages in the fixed frame: nearest-sample lookup, caching, and what
// the displays make of them.

#include <string>

#include <gtest/gtest.h>

#include "display/frame_pose.hpp"
#include "display/marker_display.hpp"
#include "display/occupancy_grid_display.hpp"
#include "display/path_display.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

using namespace spectra::adapters::ros2;

namespace
{
constexpr uint64_t kMs  = 1'000'000;
constexpr uint64_t kSec = 1'000'000'000;

void inject(TfBuffer&          buffer,
            const std::string& parent,
            const std::string& child,
            double             tx,
            uint64_t           stamp_ns,
            bool               is_static = false)
{
    TransformStamp stamp;
    stamp.parent_frame = parent;
    stamp.child_frame  = child;
    stamp.tx           = tx;
    stamp.qw           = 1.0;
    stamp.recv_ns      = stamp_ns;
    stamp.stamp_ns     = stamp_ns;
    stamp.is_static    = is_static;
    buffer.inject_transform(stamp);
}

PathFrame make_path(uint64_t stamp_ns)
{
    PathFrame frame;
    frame.topic      = "/plan";
    frame.frame_id   = "map";
    frame.stamp_ns   = stamp_ns;
    frame.pose_count = 2;
    frame.points     = {{-1.0, 0.0, 0.0}, {1.0, 0.0, 0.0}};
    return frame;
}

DisplayContext make_context(const std::string& fixed_frame, TfBuffer& buffer)
{
    DisplayContext context;
    context.fixed_frame = fixed_frame;
    context.tf_buffer   = &buffer;
    return context;
}
}   // namespace

TEST(TfBufferNearest, InterpolatesInsideAndClampsOutsideTheHistory)
{
    TfBuffer buffer;
    inject(buffer, "world", "base", 1.0, 1 * kSec);
    inject(buffer, "world", "base", 3.0, 2 * kSec);

    const auto inside = buffer.lookup_nearest("world", "base", 1 * kSec + 500 * kMs);
    ASSERT_TRUE(inside.ok);
    EXPECT_EQ(inside.time_error_ns, 0u);
    EXPECT_NEAR(inside.transform.translation.x, 2.0, 1e-6);

    const auto early = buffer.lookup_nearest("world", "base", 700 * kMs);
    ASSERT_TRUE(early.ok);
    EXPECT_EQ(early.time_error_ns, 300 * kMs);
    EXPECT_NEAR(early.transform.translation.x, 1.0, 1e-6);
    EXPECT_FALSE(early.can_improve);

    const auto late = buffer.lookup_nearest("world", "base", 2 * kSec + 40 * kMs);
    ASSERT_TRUE(late.ok);
    EXPECT_EQ(late.time_error_ns, 40 * kMs);
    EXPECT_NEAR(late.transform.translation.x, 3.0, 1e-6);
    EXPECT_TRUE(late.can_improve);   // the next sample may cover the stamp

    EXPECT_FALSE(buffer.lookup_nearest("world", "nowhere", 1 * kSec).ok);
}

TEST(TfBufferNearest, StaticFramesMatchAnyTime)
{
    TfBuffer buffer;
    inject(buffer, "base", "lidar", 0.5, 1 * kSec, true);
    const auto found = buffer.lookup_nearest("base", "lidar", 1000 * kSec);
    ASSERT_TRUE(found.ok);
    EXPECT_EQ(found.time_error_ns, 0u);
    EXPECT_NEAR(found.transform.translation.x, 0.5, 1e-9);
}

TEST(FramePose, ImprovesUntilTheStampIsCoveredAndThenStays)
{
    TfBuffer  buffer;
    FramePose pose;
    EXPECT_FALSE(pose.resolve(&buffer, "world", "base", 2 * kSec));
    EXPECT_NE(pose.problem().find("base"), std::string::npos);
    EXPECT_NE(pose.problem().find("world"), std::string::npos);

    inject(buffer, "world", "base", 1.0, 1 * kSec);
    ASSERT_TRUE(pose.resolve(&buffer, "world", "base", 2 * kSec));
    EXPECT_TRUE(pose.approximate());
    EXPECT_FALSE(pose.problem().empty());

    inject(buffer, "world", "base", 3.0, 3 * kSec);
    ASSERT_TRUE(pose.resolve(&buffer, "world", "base", 2 * kSec));
    EXPECT_FALSE(pose.approximate());
    EXPECT_TRUE(pose.problem().empty());
    EXPECT_NEAR(pose.transform().translation.x, 2.0, 1e-6);

    // The cache moves on; the pose of the message does not.
    inject(buffer, "world", "base", 50.0, 100 * kSec);
    inject(buffer, "world", "base", 51.0, 101 * kSec);
    ASSERT_TRUE(pose.resolve(&buffer, "world", "base", 2 * kSec));
    EXPECT_NEAR(pose.transform().translation.x, 2.0, 1e-6);
    buffer.clear();
    EXPECT_TRUE(pose.resolve(&buffer, "world", "base", 2 * kSec));
}

TEST(FramePose, StampZeroFollowsTheLatestTransform)
{
    TfBuffer  buffer;
    FramePose pose;
    inject(buffer, "world", "base", 1.0, 1 * kSec);
    ASSERT_TRUE(pose.resolve(&buffer, "world", "base", 0));
    EXPECT_NEAR(pose.transform().translation.x, 1.0, 1e-9);
    inject(buffer, "world", "base", 4.0, 2 * kSec);
    ASSERT_TRUE(pose.resolve(&buffer, "world", "base", 0));
    EXPECT_NEAR(pose.transform().translation.x, 4.0, 1e-9);
    EXPECT_TRUE(pose.problem().empty());
}

TEST(FramePose, NewFixedFrameResolvesAgain)
{
    TfBuffer buffer;
    inject(buffer, "world", "map", 10.0, 1 * kSec, true);
    inject(buffer, "map", "base", 1.0, 1 * kSec, true);
    FramePose pose;
    ASSERT_TRUE(pose.resolve(&buffer, "map", "base", 1 * kSec));
    EXPECT_NEAR(pose.transform().translation.x, 1.0, 1e-9);
    ASSERT_TRUE(pose.resolve(&buffer, "world", "base", 1 * kSec));
    EXPECT_NEAR(pose.transform().translation.x, 11.0, 1e-9);
}

TEST(DisplayPose, LatchedPathSurvivesTheTfCacheAndFollowsTheFixedFrame)
{
    TfBuffer buffer;
    inject(buffer, "world", "map", 10.0, 1 * kSec);

    PathDisplay display;
    auto        context = make_context("world", buffer);
    display.on_enable(context);
    display.ingest_path_frame(make_path(1 * kSec));   // resolved here, at arrival

    // Minutes later the sample at the stamp is gone.
    for (uint64_t t = 100; t < 130; ++t)
        inject(buffer, "world", "map", 99.0, t * kSec);
    display.update_context(context);
    display.on_update(0.016f);
    EXPECT_EQ(display.status(), DisplayStatus::Ok) << display.status_text();

    SceneManager scene;
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 1u);
    const double in_world = scene.entities()[0].transform.translation.x;
    EXPECT_NEAR(in_world, 10.0, 1e-6);

    // No on_disable(): the display keeps its data and its subscription.
    display.update_context(make_context("map", buffer));
    display.on_update(0.016f);
    scene.clear();
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 1u);
    EXPECT_NEAR(scene.entities()[0].transform.translation.x, 0.0, 1e-6);
    EXPECT_EQ(display.status(), DisplayStatus::Ok);
}

TEST(DisplayPose, FarSampleIsShownWithAWarning)
{
    TfBuffer buffer;
    inject(buffer, "world", "map", 10.0, 1 * kSec);
    PathDisplay display;
    display.on_enable(make_context("world", buffer));
    display.ingest_path_frame(make_path(5 * kSec));
    display.on_update(0.016f);

    EXPECT_EQ(display.status(), DisplayStatus::Warn);
    EXPECT_NE(display.status_text().find("4.0 s"), std::string::npos) << display.status_text();
    SceneManager scene;
    display.submit_renderables(scene);
    EXPECT_EQ(scene.entity_count(), 1u);
}

TEST(DisplayPose, MovingTransformKeepsTheGeometry)
{
    TfBuffer buffer;
    inject(buffer, "world", "map", 1.0, 1 * kSec);
    PathDisplay display;
    display.on_enable(make_context("world", buffer));
    display.deserialize_config_blob(
        "topic=/plan;line_width=2.00;alpha=1.00;pose_arrows=0;use_message_stamp=0");
    display.ingest_path_frame(make_path(1 * kSec));
    display.on_update(0.016f);

    SceneManager scene;
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 1u);
    const ScenePolyline before = *scene.entities()[0].polyline;

    inject(buffer, "world", "map", 2.0, 2 * kSec);
    display.on_update(0.016f);
    scene.clear();
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 1u);
    EXPECT_NEAR(scene.entities()[0].transform.translation.x, 2.0, 1e-6);
    EXPECT_EQ(scene.entities()[0].polyline->id, before.id);
    EXPECT_EQ(scene.entities()[0].polyline->data, before.data);

    // A new message is a new generation of the same key.
    display.ingest_path_frame(make_path(2 * kSec));
    display.on_update(0.016f);
    scene.clear();
    display.submit_renderables(scene);
    EXPECT_EQ(scene.entities()[0].polyline->id.key, before.id.key);
    EXPECT_GT(scene.entities()[0].polyline->id.generation, before.id.generation);
}

TEST(DisplayPose, MarkersOfOneMessageKeepTheirPlaceAfterTheCacheExpires)
{
    TfBuffer buffer;
    inject(buffer, "world", "map", 10.0, 1 * kSec);
    MarkerDisplay display;
    display.on_enable(make_context("world", buffer));
    MarkerData marker;
    marker.ns        = "a";
    marker.primitive = MarkerPrimitive::Cube;
    marker.frame_id  = "map";
    marker.stamp_ns  = 1 * kSec;
    display.ingest_marker_data(marker);
    marker.id           = 1;
    marker.frame_locked = true;   // follows its frame
    display.ingest_marker_data(marker);

    for (uint64_t t = 100; t < 130; ++t)
        inject(buffer, "world", "map", 20.0, t * kSec);
    display.on_update(0.016f);
    SceneManager scene;
    display.submit_renderables(scene);
    ASSERT_EQ(scene.entity_count(), 2u);
    EXPECT_NEAR(scene.entities()[0].transform.translation.x, 10.0, 1e-6);
    EXPECT_NEAR(scene.entities()[1].transform.translation.x, 20.0, 1e-6);
}

TEST(OccupancyGridDisplay, PlacesTheMapByItsLowerLeftCorner)
{
    nav_msgs::msg::OccupancyGrid msg;
    msg.header.frame_id           = "map";
    msg.info.width                = 4;
    msg.info.height               = 2;
    msg.info.resolution           = 0.5f;
    msg.info.origin.position.x    = -1.0;
    msg.info.origin.orientation.w = 1.0;
    msg.data                      = {0, 100, -1, 0, 0, 0, 0, 0};

    TfBuffer             buffer;
    OccupancyGridDisplay display;
    display.on_enable(make_context("map", buffer));
    display.ingest_grid_frame(decode_occupancy_grid(msg, "/map"));
    display.on_update(0.016f);
    SceneManager scene;
    display.submit_renderables(scene);

    ASSERT_EQ(scene.entity_count(), 1u);
    const SceneEntity& entity = scene.entities()[0];
    EXPECT_NEAR(entity.scale.x, 2.0, 1e-6);
    EXPECT_NEAR(entity.scale.y, 1.0, 1e-6);
    EXPECT_NEAR(entity.transform.translation.x, 0.0, 1e-6);
    EXPECT_NEAR(entity.transform.translation.y, 0.5, 1e-6);
    ASSERT_TRUE(entity.image.has_value());
    EXPECT_TRUE(entity.image->flip_v);
    const auto& rgba = entity.image->data->rgba;
    ASSERT_EQ(rgba.size(), 32u);
    EXPECT_GT(rgba[0], rgba[4]);   // free is brighter than occupied
    EXPECT_NE(rgba[8], rgba[0]);   // unknown differs from free
}

// A map is sent once: it goes with its frame, not with the time it was made.
TEST(OccupancyGridDisplay, AMapSentOnceFollowsItsFrame)
{
    nav_msgs::msg::OccupancyGrid msg;
    msg.header.frame_id           = "map";
    msg.header.stamp.sec          = 1;
    msg.info.width                = 1;
    msg.info.height               = 1;
    msg.info.resolution           = 2.0f;
    msg.info.origin.orientation.w = 1.0;
    msg.data                      = {0};

    TfBuffer buffer;
    inject(buffer, "base", "map", 1.0, 100 * kSec);
    OccupancyGridDisplay display;
    display.on_enable(make_context("base", buffer));
    display.ingest_grid_frame(decode_occupancy_grid(msg, "/map"));

    const auto x_after = [&](double x, uint64_t stamp)
    {
        inject(buffer, "base", "map", x, stamp);
        display.on_update(0.016f);
        SceneManager scene;
        display.submit_renderables(scene);
        return scene.entity_count() == 1 ? scene.entities()[0].transform.translation.x : -1.0;
    };
    EXPECT_NEAR(x_after(5.0, 101 * kSec), 6.0, 1e-6);   // the centre is 1 m from the corner
    EXPECT_EQ(display.status(), DisplayStatus::Ok) << display.status_text();
    EXPECT_NEAR(x_after(7.0, 102 * kSec), 8.0, 1e-6);

    // At the time of the message, on request; the setting is saved.
    OccupancyGridDisplay copy;
    display.deserialize_config_blob("topic=/map;alpha=0.500;use_message_stamp=1");
    copy.deserialize_config_blob(display.serialize_config_blob());
    EXPECT_EQ(copy.serialize_config_blob(), "topic=/map;alpha=0.500;use_message_stamp=1");
    EXPECT_NEAR(x_after(9.0, 103 * kSec), 2.0, 1e-6);
    EXPECT_NE(display.status_text().find("99.0 s"), std::string::npos) << display.status_text();
}
