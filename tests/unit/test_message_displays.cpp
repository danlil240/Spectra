// The displays for odometry, pose arrays, poses with covariance, polygons,
// twists, wrenches and ranges: messages, covariances, drawing and settings.

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>

#include "display/occupancy_grid_display.hpp"
#include "display/odometry_display.hpp"
#include "display/polygon_display.hpp"
#include "display/pose_array_display.hpp"
#include "display/pose_covariance_display.hpp"
#include "display/range_display.hpp"
#include "display/vector_display.hpp"
#include "scene/covariance_ellipsoid.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

using namespace spectra::adapters::ros2;

namespace
{
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

std::array<double, 36> diagonal(double x, double y, double z)
{
    std::array<double, 36> covariance{};
    covariance[0]  = x;
    covariance[7]  = y;
    covariance[14] = z;
    return covariance;
}

nav_msgs::msg::Odometry make_odometry(double x, int32_t seconds)
{
    nav_msgs::msg::Odometry msg;
    msg.header.frame_id         = "odom";
    msg.header.stamp.sec        = seconds;
    msg.child_frame_id          = "base_link";
    msg.pose.pose.position.x    = x;
    msg.pose.pose.orientation.w = 1.0;
    msg.pose.covariance         = diagonal(0.04, 0.01, 0.0);
    msg.twist.twist.linear.x    = 1.5;
    return msg;
}

// A scene in "map" with "odom" 10 m along x.
struct Fixture
{
    TfBuffer       buffer;
    DisplayContext context;
    SceneManager   scene;

    Fixture()
    {
        TransformStamp stamp;
        stamp.parent_frame = "map";
        stamp.child_frame  = "odom";
        stamp.tx           = 10.0;
        stamp.qw           = 1.0;
        stamp.is_static    = true;
        stamp.recv_ns      = 1;
        stamp.stamp_ns     = 1;
        buffer.inject_transform(stamp);
        context.fixed_frame = "map";
        context.tf_buffer   = &buffer;
    }
    void draw(DisplayPlugin& display)
    {
        display.update_context(context);
        display.on_update(0.016f);
        scene.clear();
        display.submit_renderables(scene);
    }
    const SceneEntity* find(const std::string& type) const
    {
        for (const auto& entity : scene.entities())
        {
            if (entity.type == type)
                return &entity;
        }
        return nullptr;
    }
};

template <typename DisplayT>
std::string blob_after_round_trip(const std::string& blob)
{
    DisplayT first;
    first.deserialize_config_blob(blob);
    DisplayT second;
    second.deserialize_config_blob(first.serialize_config_blob());
    EXPECT_EQ(second.serialize_config_blob(), first.serialize_config_blob());
    return second.serialize_config_blob();
}

void expect_contains(const std::string& text, const std::string& part)
{
    EXPECT_NE(text.find(part), std::string::npos) << part << " in " << text;
}
}   // namespace

// ---- Covariance ----

TEST(CovarianceEllipsoid, DiagonalGivesSortedStandardDeviations)
{
    const auto ellipsoid = position_covariance_ellipsoid(diagonal(0.01, 0.09, 0.04));
    ASSERT_TRUE(ellipsoid);
    EXPECT_NEAR(ellipsoid->sigma.x, 0.3, 1e-9);
    EXPECT_NEAR(ellipsoid->sigma.y, 0.2, 1e-9);
    EXPECT_NEAR(ellipsoid->sigma.z, 0.1, 1e-9);
    const spectra::vec3 longest = spectra::quat_rotate(ellipsoid->rotation, {1.0, 0.0, 0.0});
    EXPECT_NEAR(std::abs(longest.y), 1.0, 1e-5);
}

TEST(CovarianceEllipsoid, CorrelatedCovarianceIsRebuiltFromItsAxes)
{
    auto covariance = diagonal(0.5, 0.3, 0.2);
    covariance[1] = covariance[6] = 0.2;
    covariance[2] = covariance[12] = -0.1;
    covariance[8] = covariance[13] = 0.05;
    const auto ellipsoid           = position_covariance_ellipsoid(covariance);
    ASSERT_TRUE(ellipsoid);

    // R * diag(sigma^2) * R^T
    const spectra::vec3 axes[3]{spectra::quat_rotate(ellipsoid->rotation, {1.0, 0.0, 0.0}),
                                spectra::quat_rotate(ellipsoid->rotation, {0.0, 1.0, 0.0}),
                                spectra::quat_rotate(ellipsoid->rotation, {0.0, 0.0, 1.0})};
    const double        sigma[3]{ellipsoid->sigma.x, ellipsoid->sigma.y, ellipsoid->sigma.z};
    for (int row = 0; row < 3; ++row)
    {
        for (int column = 0; column < 3; ++column)
        {
            double sum = 0.0;
            for (int k = 0; k < 3; ++k)
                sum += sigma[k] * sigma[k] * axes[k][row] * axes[k][column];
            EXPECT_NEAR(sum, covariance[static_cast<size_t>(row * 6 + column)], 1e-5);
        }
    }
}

TEST(CovarianceEllipsoid, UnknownAxesAreLeftOutAndBadInputIsRefused)
{
    // A planar estimator: z is "not measured", with a correlation that is noise.
    auto covariance = diagonal(0.04, 0.01, 1e6);
    covariance[2] = covariance[12] = 3.0;
    const auto planar              = position_covariance_ellipsoid(covariance);
    ASSERT_TRUE(planar);
    EXPECT_NEAR(planar->sigma.x, 0.2, 1e-9);
    EXPECT_NEAR(planar->sigma.y, 0.1, 1e-9);
    EXPECT_DOUBLE_EQ(planar->sigma.z, 0.0);

    EXPECT_FALSE(position_covariance_ellipsoid(diagonal(0.0, 0.0, 0.0)));
    EXPECT_FALSE(position_covariance_ellipsoid(diagonal(-1.0, 0.0, 0.0)));   // "unknown"
    EXPECT_FALSE(position_covariance_ellipsoid(diagonal(kNan, 1.0, 1.0)));
    EXPECT_FALSE(position_covariance_ellipsoid(diagonal(kInf, 1.0, 1.0)));
}

// ---- Odometry ----

TEST(OdometryDisplay, DrawsPoseCovarianceAndTrailInTheFixedFrame)
{
    Fixture         f;
    OdometryDisplay display;
    display.set_topic("/odom");
    display.on_enable(f.context);
    for (int i = 0; i < 5; ++i)
        display.ingest_frame(adapt_odometry(make_odometry(i, i + 1), "/odom"));
    f.draw(display);

    EXPECT_EQ(display.status(), DisplayStatus::Ok) << display.status_text();
    const SceneEntity* pose = f.find("odometry");
    ASSERT_NE(pose, nullptr);
    EXPECT_DOUBLE_EQ(pose->transform.translation.x, 14.0);
    EXPECT_TRUE(pose->arrow);
    EXPECT_EQ(pose->frame_id, "odom");

    const SceneEntity* covariance = f.find("pose_covariance");
    ASSERT_NE(covariance, nullptr);
    EXPECT_EQ(covariance->primitive, ScenePrimitive::Sphere);
    EXPECT_DOUBLE_EQ(covariance->transform.translation.x, 14.0);
    EXPECT_NEAR(covariance->scale.x, 0.8, 1e-9);   // 2 sigma to either side
    EXPECT_NEAR(covariance->scale.y, 0.4, 1e-9);
    EXPECT_GT(covariance->scale.z, 0.0);   // flat, not invisible

    const SceneEntity* trail = f.find("odometry_trail");
    ASSERT_NE(trail, nullptr);
    ASSERT_EQ(trail->polyline->point_count(), 5u);
    EXPECT_DOUBLE_EQ(trail->transform.translation.x, 10.0);
    EXPECT_FLOAT_EQ(trail->polyline->data->points.back().x, 4.0f);

    // Nothing new: the same buffers.
    const SceneResourceId id = trail->polyline->id;
    f.draw(display);
    EXPECT_EQ(f.find("odometry_trail")->polyline->id, id);

    // Another fixed frame moves everything, without a new message.
    f.context.fixed_frame = "odom";
    f.draw(display);
    EXPECT_DOUBLE_EQ(f.find("odometry")->transform.translation.x, 4.0);
    EXPECT_DOUBLE_EQ(f.find("odometry_trail")->transform.translation.x, 0.0);
}

TEST(OdometryDisplay, TrailIsBoundedAndSkipsStandingStill)
{
    Fixture         f;
    OdometryDisplay display;
    display.deserialize_config_blob("topic=/odom;trail_points=100;trail_spacing=0.5");
    display.on_enable(f.context);
    for (int i = 0; i < 2000; ++i)
    {
        display.ingest_frame(adapt_odometry(make_odometry(i, i + 1), "/odom"));
        display.ingest_frame(adapt_odometry(make_odometry(i + 0.1, i + 1), "/odom"));
        if (i % 50 == 0)
            f.draw(display);
    }
    f.draw(display);
    EXPECT_GE(display.trail().size(), 100u);
    EXPECT_LE(display.trail().size(), 112u);
    EXPECT_DOUBLE_EQ(display.trail().back().x, 1999.0);
}

TEST(OdometryDisplay, TrailStartsOverWhenTimeGoesBackOrTheFrameChanges)
{
    Fixture         f;
    OdometryDisplay display;
    display.set_topic("/odom");
    display.on_enable(f.context);
    const auto send = [&](const nav_msgs::msg::Odometry& msg)
    {
        display.ingest_frame(adapt_odometry(msg, "/odom"));
        f.draw(display);
    };
    send(make_odometry(1.0, 100));
    send(make_odometry(2.0, 101));
    EXPECT_EQ(display.trail().size(), 2u);
    send(make_odometry(3.0, 5));
    EXPECT_EQ(display.trail().size(), 1u);
    auto other            = make_odometry(4.0, 6);
    other.header.frame_id = "map";
    send(other);
    EXPECT_EQ(display.trail().size(), 1u);
    display.clear_playback();
    EXPECT_TRUE(display.trail().empty());
    f.draw(display);
    EXPECT_EQ(f.scene.entity_count(), 0u);
}

TEST(OdometryDisplay, PoseThatIsNotFiniteIsReportedAndNotDrawn)
{
    Fixture         f;
    OdometryDisplay display;
    display.set_topic("/odom");
    display.on_enable(f.context);
    display.ingest_frame(adapt_odometry(make_odometry(kNan, 1), "/odom"));
    f.draw(display);
    EXPECT_EQ(display.status(), DisplayStatus::Warn);
    EXPECT_EQ(f.scene.entity_count(), 0u);
    EXPECT_TRUE(display.trail().empty());
}

TEST(OdometryDisplay, MissingTransformIsReported)
{
    Fixture         f;
    OdometryDisplay display;
    display.set_topic("/odom");
    display.on_enable(f.context);
    auto msg            = make_odometry(1.0, 1);
    msg.header.frame_id = "nowhere";
    display.ingest_frame(adapt_odometry(msg, "/odom"));
    f.draw(display);
    EXPECT_EQ(display.status(), DisplayStatus::Warn);
    expect_contains(display.status_text(), "nowhere");
    EXPECT_EQ(f.scene.entity_count(), 0u);
}

// ---- Pose array, pose with covariance, polygon ----

TEST(PoseArrayDisplay, DrawsEveryFinitePose)
{
    geometry_msgs::msg::PoseArray msg;
    msg.header.frame_id = "odom";
    for (int i = 0; i < 4; ++i)
    {
        geometry_msgs::msg::Pose pose;
        pose.position.x    = 1e6 + i;   // far away: floats alone would not do
        pose.orientation.w = 0.0;       // all zero: no rotation
        if (i == 3)
            pose.position.y = kInf;
        msg.poses.push_back(pose);
    }
    Fixture          f;
    PoseArrayDisplay display;
    display.deserialize_config_blob("topic=/particles;length=1");
    display.on_enable(f.context);
    display.ingest_frame(adapt_pose_array(msg, "/particles"));
    f.draw(display);

    ASSERT_EQ(f.scene.entity_count(), 2u);
    const SceneEntity& shafts = f.scene.entities()[0];
    EXPECT_EQ(shafts.primitive, ScenePrimitive::Cylinder);
    EXPECT_EQ(f.scene.entities()[1].primitive, ScenePrimitive::Cone);
    ASSERT_EQ(shafts.instances->data->instances.size(), 3u);
    EXPECT_DOUBLE_EQ(shafts.transform.translation.x, 1e6 + 10.0);
    // The second one: a metre further, the cylinder's Z along X.
    const auto& rows = shafts.instances->data->instances[1].rows;
    EXPECT_NEAR(rows[3], 1.0 + 0.35, 1e-5);
    EXPECT_NEAR(rows[2], 0.7, 1e-5);
    expect_contains(display.status_text(), "3 poses");
    expect_contains(display.status_text(), "1 not finite");
}

TEST(PoseCovarianceDisplay, EllipsoidFollowsTheFrameNotThePose)
{
    geometry_msgs::msg::PoseWithCovarianceStamped msg;
    msg.header.frame_id         = "odom";
    msg.pose.pose.position.x    = 2.0;
    msg.pose.pose.orientation.z = std::sqrt(0.5);   // 90 degrees of yaw
    msg.pose.pose.orientation.w = std::sqrt(0.5);
    msg.pose.covariance         = diagonal(0.25, 0.01, 0.0);

    Fixture               f;
    PoseCovarianceDisplay display;
    display.set_topic("/pose");
    display.on_enable(f.context);
    display.ingest_frame(adapt_pose_covariance(msg, "/pose"));
    f.draw(display);

    const SceneEntity* ellipsoid = f.find("pose_covariance");
    ASSERT_NE(ellipsoid, nullptr);
    const spectra::vec3 longest = ellipsoid->transform.transform_vector({1.0, 0.0, 0.0});
    EXPECT_NEAR(std::abs(longest.x), 1.0, 1e-5);
    const spectra::vec3 heading = f.find("pose")->transform.transform_vector({1.0, 0.0, 0.0});
    EXPECT_NEAR(heading.y, 1.0, 1e-6);

    display.deserialize_config_blob("covariance=0;shape=axes");
    f.draw(display);
    EXPECT_EQ(f.find("pose_covariance"), nullptr);
    EXPECT_TRUE(f.find("pose")->axes);
    EXPECT_FALSE(f.find("pose")->arrow);
}

TEST(PolygonDisplay, OutlineIsClosed)
{
    geometry_msgs::msg::PolygonStamped msg;
    msg.header.frame_id = "odom";
    for (const auto& [x, y] : {std::pair{1.0f, 0.0f}, {2.0f, 0.0f}, {2.0f, 1.0f}})
    {
        geometry_msgs::msg::Point32 point;
        point.x = x;
        point.y = y;
        msg.polygon.points.push_back(point);
    }
    Fixture        f;
    PolygonDisplay display;
    display.set_topic("/footprint");
    display.on_enable(f.context);
    display.ingest_frame(adapt_polygon(msg, "/footprint"));
    f.draw(display);
    ASSERT_EQ(f.scene.entity_count(), 1u);
    const SceneEntity& entity = f.scene.entities()[0];
    ASSERT_EQ(entity.polyline->point_count(), 4u);
    EXPECT_EQ(entity.polyline->data->points.front().x, entity.polyline->data->points.back().x);
    EXPECT_EQ(entity.polyline->data->points.front().y, entity.polyline->data->points.back().y);
    EXPECT_DOUBLE_EQ(entity.transform.translation.x, 11.0);

    msg.polygon.points.clear();
    display.ingest_frame(adapt_polygon(msg, "/footprint"));
    f.draw(display);
    EXPECT_EQ(f.scene.entity_count(), 0u);
}

// ---- Twist, wrench, range ----

TEST(VectorDisplays, ArrowLengthFollowsTheVector)
{
    geometry_msgs::msg::TwistStamped twist;
    twist.header.frame_id = "odom";
    twist.twist.linear.y  = 2.0;
    Fixture      f;
    TwistDisplay display;
    display.deserialize_config_blob("topic=/twist;linear_scale=0.5");
    display.on_enable(f.context);
    display.ingest_frame(adapt_twist(twist, "/twist"));
    f.draw(display);

    ASSERT_EQ(f.scene.entity_count(), 1u);   // no angular velocity, no arrow
    const SceneArrow& arrow = *f.scene.entities()[0].arrow;
    EXPECT_NEAR(arrow.shaft_length + arrow.head_length, 1.0, 1e-9);
    EXPECT_DOUBLE_EQ(arrow.direction.y, 2.0);

    geometry_msgs::msg::WrenchStamped wrench;
    wrench.header.frame_id = "odom";
    wrench.wrench.force.z  = 10.0;
    wrench.wrench.torque.x = 5.0;
    WrenchDisplay forces;
    forces.set_topic("/wrench");
    forces.on_enable(f.context);
    forces.ingest_frame(adapt_wrench(wrench, "/wrench"));
    f.draw(forces);
    EXPECT_EQ(f.scene.entity_count(), 2u);

    wrench.wrench.force.z = kNan;
    forces.ingest_frame(adapt_wrench(wrench, "/wrench"));
    f.draw(forces);
    EXPECT_EQ(f.scene.entity_count(), 0u);
    EXPECT_EQ(forces.status(), DisplayStatus::Warn);
}

TEST(RangeDisplay, ConeHasItsTipAtTheSensor)
{
    sensor_msgs::msg::Range msg;
    msg.header.frame_id = "odom";
    msg.field_of_view   = static_cast<float>(std::numbers::pi / 2.0);
    msg.min_range       = 0.1f;
    msg.max_range       = 4.0f;
    msg.range           = 2.0f;
    Fixture      f;
    RangeDisplay display;
    display.set_topic("/range");
    display.on_enable(f.context);
    display.ingest_frame(adapt_range(msg, "/range"));
    f.draw(display);

    ASSERT_EQ(f.scene.entity_count(), 1u);
    const SceneEntity& cone = f.scene.entities()[0];
    EXPECT_NEAR(cone.scale.x, 4.0, 1e-5);   // 2 * 2 m * tan(45 deg)
    const spectra::vec3 tip  = cone.transform.transform_point({0.0, 0.0, cone.scale.z * 0.5});
    const spectra::vec3 base = cone.transform.transform_point({0.0, 0.0, -cone.scale.z * 0.5});
    EXPECT_NEAR(tip.x, 10.0, 1e-5);
    EXPECT_NEAR(base.x, 12.0, 1e-5);

    msg.range = std::numeric_limits<float>::infinity();
    display.ingest_frame(adapt_range(msg, "/range"));
    f.draw(display);
    EXPECT_EQ(f.scene.entity_count(), 0u);
    EXPECT_EQ(display.status(), DisplayStatus::Ok);
    expect_contains(display.status_text(), "Nothing in range");
}

TEST(RangeAdapter, FixedDistanceDetectors)
{
    sensor_msgs::msg::Range msg;
    msg.min_range = msg.max_range = 0.5f;
    msg.range                     = -std::numeric_limits<float>::infinity();
    const auto near               = adapt_range(msg, "");
    EXPECT_TRUE(static_cast<const RangeFrame&>(*near).detected);
    EXPECT_DOUBLE_EQ(static_cast<const RangeFrame&>(*near).distance, 0.5);
    msg.range      = std::numeric_limits<float>::infinity();
    const auto far = adapt_range(msg, "");
    EXPECT_FALSE(static_cast<const RangeFrame&>(*far).detected);
    msg.range = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(adapt_range(msg, "")->problem.empty());
}

// ---- Shared behaviour ----

TEST(MessageDisplays, SettingsSurviveARoundTrip)
{
    const std::string odometry = blob_after_round_trip<OdometryDisplay>(
        "topic=/odom;use_message_stamp=0;shape=axes;length=2.5;covariance=0;covariance_sigmas=3;"
        "trail=0;trail_points=77;trail_spacing=0.25;trail_width=4;trail_color=1,0,0.5,1");
    for (const char* part : {"topic=/odom",
                             "use_message_stamp=0",
                             "shape=axes",
                             "length=2.5",
                             "covariance=0",
                             "covariance_sigmas=3",
                             "trail=0",
                             "trail_points=77",
                             "trail_spacing=0.25",
                             "trail_width=4",
                             "trail_color=1,0,0.5,1"})
        expect_contains(odometry, part);
    expect_contains(blob_after_round_trip<PoseArrayDisplay>("topic=/p;length=0.5;color=0,1,0,1"),
                    "length=0.5;color=0,1,0,1");
    expect_contains(
        blob_after_round_trip<PoseCovarianceDisplay>("topic=/p;covariance_color=0,0,1,0.5"),
        "covariance_color=0,0,1,0.5");
    expect_contains(blob_after_round_trip<PolygonDisplay>("topic=/p;line_width=5"), "line_width=5");
    expect_contains(blob_after_round_trip<TwistDisplay>("topic=/t;angular=0;linear_scale=2"),
                    "angular=0");
    expect_contains(blob_after_round_trip<WrenchDisplay>("topic=/w;force_scale=0.02"),
                    "force_scale=0.02");
    expect_contains(blob_after_round_trip<RangeDisplay>("topic=/r;color=1,1,1,0.25"),
                    "color=1,1,1,0.25");
}

TEST(MessageDisplays, NonsenseInASessionIsIgnored)
{
    OdometryDisplay   display;
    const std::string before = display.serialize_config_blob();
    display.deserialize_config_blob("");
    display.deserialize_config_blob(";;=;length;length=abc;color=1,2;trail_points=1e99;=x");
    EXPECT_EQ(display.serialize_config_blob(), before);
    display.deserialize_config_blob("length=-5;trail_points=2000000000;covariance_sigmas=nan");
    expect_contains(display.serialize_config_blob(), "trail_points=100000");
    expect_contains(display.serialize_config_blob(), "length=0.02");
}

TEST(MessageDisplays, PlaybackMessagesArriveAsCdr)
{
    const auto                message = make_odometry(3.0, 7);
    rclcpp::SerializedMessage serialized;
    rclcpp::Serialization<nav_msgs::msg::Odometry>().serialize_message(&message, &serialized);
    const auto&                    raw = serialized.get_rcl_serialized_message();
    const std::span<const uint8_t> cdr(raw.buffer, raw.buffer_length);

    Fixture         f;
    OdometryDisplay display;
    display.set_topic("/odom");
    display.on_enable(f.context);
    EXPECT_EQ(display.playback_topics(), std::vector<std::string>{"/odom"});
    EXPECT_EQ(display.compatible_message_types(),
              std::vector<std::string>{"nav_msgs/msg/Odometry"});

    display.ingest_playback_message("/odom", "nav_msgs/msg/Odometry", cdr.first(cdr.size() / 2));
    display.ingest_playback_message("/odom", "nav_msgs/msg/Odometry", {});
    display.ingest_playback_message("/odom", "std_msgs/msg/String", cdr);
    f.draw(display);
    EXPECT_EQ(f.scene.entity_count(), 0u);

    display.ingest_playback_message("/odom", "nav_msgs/msg/Odometry", cdr);
    f.draw(display);
    ASSERT_NE(f.find("odometry"), nullptr);
    EXPECT_DOUBLE_EQ(f.find("odometry")->transform.translation.x, 13.0);
}

TEST(MessageDisplays, ANewTopicForgetsTheOldOne)
{
    Fixture         f;
    OdometryDisplay display;
    display.set_topic("/odom");
    display.on_enable(f.context);
    display.ingest_frame(adapt_odometry(make_odometry(1.0, 1), "/odom"));
    f.draw(display);
    EXPECT_GT(f.scene.entity_count(), 0u);
    display.set_topic("/odom2");
    f.draw(display);
    EXPECT_EQ(f.scene.entity_count(), 0u);
    EXPECT_EQ(display.status(), DisplayStatus::Warn);
}

TEST(OccupancyGridDisplay, ConfigBlobPreservesTopicAndAlpha)
{
    OccupancyGridDisplay first;
    first.set_topic("/nav/costmap");
    first.deserialize_config_blob("topic=/nav/costmap;alpha=0.650");
    const std::string blob = first.serialize_config_blob();
    expect_contains(blob, "topic=/nav/costmap");
    expect_contains(blob, "alpha=0.650");

    OccupancyGridDisplay second;
    second.deserialize_config_blob(blob);
    EXPECT_EQ(second.topic(), "/nav/costmap");
    EXPECT_EQ(second.serialize_config_blob(), blob);

    // Backwards compatibility with legacy alpha-only blobs.
    OccupancyGridDisplay legacy;
    legacy.deserialize_config_blob("alpha=0.400");
    EXPECT_EQ(legacy.topic(), "/map");
    expect_contains(legacy.serialize_config_blob(), "alpha=0.400");
}
