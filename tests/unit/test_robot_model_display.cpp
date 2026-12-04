// Phase 5 robot model display tests — URDF collision shapes into scene entities.

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "display/robot_model_display.hpp"
#include "mesh/mesh_library.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "urdf/robot_kinematics.hpp"

using namespace spectra::adapters::ros2;

namespace
{
void show_collisions(RobotModelDisplay& display)
{
    display.deserialize_config_blob(
        "topic=/robot_description;show_visuals=0;show_collision_shapes=1");
}
}   // namespace

TEST(RobotModelDisplay, ConfigBlobRoundTrip)
{
    RobotModelDisplay display;
    display.deserialize_config_blob("parameter=my_robot_description;show_collision_shapes=0");

    const std::string blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("parameter=my_robot_description"), std::string::npos);
    EXPECT_NE(blob.find("show_collision_shapes=0"), std::string::npos);
}

TEST(RobotModelDisplay, CollisionEntitiesExposeJointMetadataForPicking)
{
    RobotModelDisplay display;
    DisplayContext    context;
    SceneManager      scene;

    show_collisions(display);
    display.on_enable(context);
    display.set_robot_description(R"(
<robot name="demo">
  <link name="base"/>
  <link name="arm">
    <collision>
      <geometry><box size="1 1 1"/></geometry>
    </collision>
  </link>
  <joint name="arm_joint" type="revolute">
    <parent link="base"/>
    <child link="arm"/>
    <axis xyz="0 0 1"/>
  </joint>
</robot>)");
    display.set_joint_positions({{"arm_joint", 0.42}});
    display.on_update(0.016f);
    display.submit_renderables(scene);

    ASSERT_EQ(scene.entity_count(), 1u);
    const auto& entity        = scene.entities().front();
    auto        find_property = [&](const char* key) -> std::string
    {
        for (const auto& property : entity.properties)
        {
            if (property.key == key)
                return property.value;
        }
        return {};
    };
    EXPECT_EQ(find_property("link"), "arm");
    EXPECT_EQ(find_property("joint"), "arm_joint");
    EXPECT_EQ(find_property("parent_link"), "base");
    EXPECT_EQ(find_property("joint_type"), "revolute");
    EXPECT_FALSE(find_property("joint_position").empty());
    EXPECT_NEAR(std::stod(find_property("joint_position")), 0.42, 1e-6);
}

TEST(RobotModelDisplay, ParsesUrdfAndSubmitsCollisionEntities)
{
    RobotModelDisplay display;
    DisplayContext    context;
    SceneManager      scene;

    show_collisions(display);
    display.on_enable(context);
    display.set_robot_description(R"(
<robot name="demo">
  <link name="base">
    <collision name="base_box">
      <origin xyz="1 0 0"/>
      <geometry><box size="1 2 3"/></geometry>
    </collision>
    <collision>
      <geometry><sphere radius="0.5"/></geometry>
    </collision>
  </link>
  <link name="arm">
    <collision>
      <geometry><cylinder radius="0.25" length="2.0"/></geometry>
    </collision>
  </link>
</robot>)");

    display.on_update(0.016f);
    ASSERT_EQ(display.collision_count(), 3u);
    display.submit_renderables(scene);

    ASSERT_EQ(scene.entity_count(), 3u);
    EXPECT_EQ(scene.entities()[0].type, "robot_box");
    EXPECT_EQ(scene.entities()[0].frame_id, "base");
    EXPECT_EQ(scene.entities()[0].display_name, "Robot Model");
    EXPECT_DOUBLE_EQ(scene.entities()[0].transform.translation.x, 1.0);
    EXPECT_EQ(scene.entities()[1].type, "robot_sphere");
    EXPECT_EQ(scene.entities()[2].type, "robot_cylinder");
}

TEST(RobotModelDisplay, InvalidUrdfSetsErrorState)
{
    RobotModelDisplay display;
    DisplayContext    context;
    SceneManager      scene;

    display.on_enable(context);
    display.set_robot_description("<robot><link></robot>");
    display.on_update(0.016f);
    EXPECT_EQ(display.status(), DisplayStatus::Error);
    EXPECT_TRUE(display.robot_description().links.empty());
    display.submit_renderables(scene);
    EXPECT_EQ(scene.entity_count(), 0u);
}

// --- Forward kinematics tests ---

static const char* FK_URDF = R"(
<robot name="fk_test">
  <link name="base_link">
    <collision><geometry><sphere radius="0.1"/></geometry></collision>
  </link>
  <joint name="joint1" type="revolute">
    <parent link="base_link"/>
    <child link="link1"/>
    <origin xyz="0 0 1" rpy="0 0 0"/>
    <axis xyz="0 0 1"/>
    <limit lower="-3.14" upper="3.14" effort="10" velocity="1"/>
  </joint>
  <link name="link1">
    <collision><geometry><box size="0.2 0.2 1.0"/></geometry></collision>
  </link>
  <joint name="joint2" type="revolute">
    <parent link="link1"/>
    <child link="link2"/>
    <origin xyz="0 0 1" rpy="0 0 0"/>
    <axis xyz="0 0 1"/>
    <limit lower="-3.14" upper="3.14" effort="10" velocity="1"/>
  </joint>
  <link name="link2">
    <collision><geometry><box size="0.2 0.2 1.0"/></geometry></collision>
  </link>
</robot>)";

TEST(RobotModelDisplay, FkIdentityWhenZeroJoints)
{
    RobotModelDisplay display;
    DisplayContext    context;

    display.on_enable(context);
    display.set_robot_description(FK_URDF);
    display.on_update(0.016f);

    // With zero joint positions, link1 should be at (0,0,1) from origin.
    spectra::Transform link1_tf = display.link_transform("link1");
    EXPECT_NEAR(link1_tf.translation.x, 0.0, 1e-6);
    EXPECT_NEAR(link1_tf.translation.y, 0.0, 1e-6);
    EXPECT_NEAR(link1_tf.translation.z, 1.0, 1e-6);

    // link2 at (0,0,2)
    spectra::Transform link2_tf = display.link_transform("link2");
    EXPECT_NEAR(link2_tf.translation.x, 0.0, 1e-6);
    EXPECT_NEAR(link2_tf.translation.y, 0.0, 1e-6);
    EXPECT_NEAR(link2_tf.translation.z, 2.0, 1e-6);
}

TEST(RobotModelDisplay, FkRevoluteRotatesChild)
{
    RobotModelDisplay display;
    DisplayContext    context;

    display.on_enable(context);
    display.set_robot_description(FK_URDF);
    display.on_update(0.016f);

    // Rotate joint1 by 90 degrees around Z axis.
    display.set_joint_positions({{"joint1", M_PI / 2.0}});
    display.on_update(0.016f);

    // link1 is at joint1 origin (0,0,1) — rotation doesn't move the child link origin.
    spectra::Transform link1_tf = display.link_transform("link1");
    EXPECT_NEAR(link1_tf.translation.z, 1.0, 1e-6);

    // link2: joint2 origin is (0,0,1) relative to link1, but link1 has 90-deg Z rotation,
    // so the second offset becomes (-1, 0, 0) rotated = (0,1,0) relative after rotation.
    // Actually: joint2 origin (0,0,1) in link1 frame, link1 rotated 90 around Z at (0,0,1).
    // World coord of link2: (0,0,1) + Rz(pi/2) * (0,0,1) = (0,0,1) + (0,0,1) = (0,0,2).
    // Z rotation doesn't affect Z-axis translations.
    spectra::Transform link2_tf = display.link_transform("link2");
    EXPECT_NEAR(link2_tf.translation.z, 2.0, 1e-6);
}

TEST(RobotModelDisplay, FkPrismaticTranslatesChild)
{
    const char* prismatic_urdf = R"(
<robot name="prismatic_test">
  <link name="base">
    <collision><geometry><sphere radius="0.1"/></geometry></collision>
  </link>
  <joint name="slide" type="prismatic">
    <parent link="base"/>
    <child link="slider"/>
    <origin xyz="0 0 0" rpy="0 0 0"/>
    <axis xyz="1 0 0"/>
    <limit lower="0" upper="2" effort="10" velocity="1"/>
  </joint>
  <link name="slider">
    <collision><geometry><box size="0.5 0.5 0.5"/></geometry></collision>
  </link>
</robot>)";

    RobotModelDisplay display;
    DisplayContext    context;

    display.on_enable(context);
    display.set_robot_description(prismatic_urdf);
    display.on_update(0.016f);

    display.set_joint_positions({{"slide", 1.5}});
    display.on_update(0.016f);

    spectra::Transform slider_tf = display.link_transform("slider");
    EXPECT_NEAR(slider_tf.translation.x, 1.5, 1e-6);
    EXPECT_NEAR(slider_tf.translation.y, 0.0, 1e-6);
    EXPECT_NEAR(slider_tf.translation.z, 0.0, 1e-6);
}

TEST(RobotModelDisplay, FkSubmitRenderablesUsesTransform)
{
    RobotModelDisplay display;
    DisplayContext    context;
    SceneManager      scene;

    show_collisions(display);
    display.on_enable(context);
    display.set_robot_description(FK_URDF);
    display.on_update(0.016f);
    display.submit_renderables(scene);

    // base_link collision at origin, link1 collision at (0,0,1), link2 at (0,0,2).
    ASSERT_EQ(scene.entity_count(), 3u);

    // base_link entity: identity FK * identity collision origin
    EXPECT_NEAR(scene.entities()[0].transform.translation.z, 0.0, 1e-6);
    // link1 entity: FK (0,0,1) * identity collision origin
    EXPECT_NEAR(scene.entities()[1].transform.translation.z, 1.0, 1e-6);
    // link2 entity: FK (0,0,2) * identity collision origin
    EXPECT_NEAR(scene.entities()[2].transform.translation.z, 2.0, 1e-6);
}

TEST(RobotModelDisplay, ConfigBlobRoundTripWithJointTopic)
{
    RobotModelDisplay display;
    display.deserialize_config_blob(
        "parameter=my_robot;show_collision_shapes=1;joint_topic=/joint_states");

    const std::string blob = display.serialize_config_blob();
    EXPECT_NE(blob.find("joint_topic=/joint_states"), std::string::npos);
}

// --- Visuals, collisions, TF and meshes ---

namespace
{
void add_tf(TfBuffer& buffer, const std::string& parent, const std::string& child, double x)
{
    TransformStamp stamp;
    stamp.parent_frame = parent;
    stamp.child_frame  = child;
    stamp.tx           = x;
    stamp.qw           = 1.0;
    stamp.recv_ns      = 1000;
    stamp.stamp_ns     = 1000;
    buffer.inject_transform(stamp);
}

// base -(wheel_joint, at x = 1)-> wheel -(fixed, at x = 1)-> cap
constexpr const char* kCart = R"(
<robot name="cart">
  <link name="base">
    <visual><geometry><box size="1 1 1"/></geometry>
      <material name="m"><color rgba="1 0 0 1"/></material></visual>
    <collision><geometry><sphere radius="1"/></geometry></collision>
  </link>
  <link name="wheel"><visual><origin xyz="0 0 0.5"/>
    <geometry><cylinder radius="0.5" length="0.1"/></geometry></visual></link>
  <link name="cap"><visual><geometry><sphere radius="0.1"/></geometry></visual></link>
  <joint name="wheel_joint" type="continuous">
    <parent link="base"/><child link="wheel"/><origin xyz="1 0 0"/><axis xyz="0 0 1"/></joint>
  <joint name="cap_joint" type="fixed">
    <parent link="wheel"/><child link="cap"/><origin xyz="1 0 0"/></joint>
</robot>)";

struct Cart
{
    TfBuffer          buffer;
    MeshLibrary       meshes;
    DisplayContext    context;
    SceneManager      scene;
    RobotModelDisplay display;

    explicit Cart(const std::string& urdf = kCart)
    {
        context.fixed_frame = "map";
        context.tf_buffer   = &buffer;
        context.meshes      = &meshes;
        display.on_enable(context);
        display.set_robot_description(urdf);
    }
    void draw()
    {
        display.update_context(context);
        display.on_update(0.016f);
        scene.clear();
        display.submit_renderables(scene);
    }
    void draw_loaded()
    {
        for (int i = 0; i < 500; ++i)
        {
            draw();
            if (display.status_text().find("Loading") == std::string::npos)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
};
}   // namespace

TEST(RobotModelDisplay, ShowsVisualsOrCollisionsWithAlpha)
{
    Cart cart;
    add_tf(cart.buffer, "map", "base", 0.0);
    cart.display.set_joint_positions({{"wheel_joint", 0.0}});
    cart.draw();
    EXPECT_EQ(cart.display.visual_count(), 3u);
    EXPECT_EQ(cart.display.collision_count(), 1u);
    ASSERT_EQ(cart.scene.entity_count(), 3u);
    EXPECT_FLOAT_EQ(cart.scene.entities()[0].color.r, 1.0f);
    EXPECT_FLOAT_EQ(cart.scene.entities()[0].color.g, 0.0f);
    EXPECT_DOUBLE_EQ(cart.scene.entities()[1].transform.translation.z, 0.5);   // visual origin
    EXPECT_EQ(cart.display.status(), DisplayStatus::Ok) << cart.display.status_text();

    cart.display.deserialize_config_blob(
        "topic=/robot_description;show_visuals=0;show_collision_shapes=1;alpha=0.5");
    cart.draw();
    ASSERT_EQ(cart.scene.entity_count(), 1u);
    EXPECT_EQ(cart.scene.entities()[0].type, "robot_sphere");
    EXPECT_FLOAT_EQ(cart.scene.entities()[0].color.a, 0.5f);
}

TEST(RobotModelDisplay, TfWinsAndJointStatesFillTheGaps)
{
    Cart cart;
    add_tf(cart.buffer, "map", "base", 5.0);
    cart.display.set_joint_positions({{"wheel_joint", M_PI / 2.0}});
    cart.draw();
    EXPECT_EQ(cart.display.link_pose_source("base"), LinkPoseSource::Tf);
    EXPECT_EQ(cart.display.link_pose_source("wheel"), LinkPoseSource::Joints);
    EXPECT_EQ(cart.display.link_pose_source("cap"), LinkPoseSource::Joints);
    EXPECT_NEAR(cart.display.link_transform("wheel").translation.x, 6.0, 1e-9);
    EXPECT_NEAR(cart.display.link_transform("cap").translation.x, 6.0, 1e-9);
    EXPECT_NEAR(cart.display.link_transform("cap").translation.y, 1.0, 1e-9);

    // TF has the wheel now, somewhere else than the joint says.
    add_tf(cart.buffer, "base", "wheel", 3.0);
    cart.draw();
    EXPECT_EQ(cart.display.link_pose_source("wheel"), LinkPoseSource::Tf);
    EXPECT_NEAR(cart.display.link_transform("wheel").translation.x, 8.0, 1e-9);
    EXPECT_NEAR(cart.display.link_transform("cap").translation.x, 9.0, 1e-9);

    // The fixed frame may be a link itself.
    cart.context.fixed_frame = "base";
    cart.draw();
    EXPECT_NEAR(cart.display.link_transform("base").translation.x, 0.0, 1e-9);
    EXPECT_NEAR(cart.display.link_transform("wheel").translation.x, 3.0, 1e-9);
}

TEST(RobotModelDisplay, MissingTransformsAreReported)
{
    Cart cart;
    cart.draw();   // no TF at all
    EXPECT_EQ(cart.display.status(), DisplayStatus::Warn);
    EXPECT_NE(cart.display.status_text().find("3 of 3 links"), std::string::npos)
        << cart.display.status_text();

    add_tf(cart.buffer, "map", "base", 0.0);   // but no joint states
    cart.draw();
    EXPECT_EQ(cart.display.link_pose_source("wheel"), LinkPoseSource::Missing);
    EXPECT_NE(cart.display.status_text().find("2 of 3 links, first wheel"), std::string::npos)
        << cart.display.status_text();
    EXPECT_EQ(cart.scene.entity_count(), 3u);
}

TEST(RobotModelDisplay, TfPrefixIsPutBeforeTheLinkNames)
{
    Cart cart;
    cart.draw();
    add_tf(cart.buffer, "map", "r1/base", 7.0);
    cart.display.deserialize_config_blob("topic=/r1/robot_description;tf_prefix=r1/");
    cart.draw();
    EXPECT_EQ(cart.display.link_pose_source("base"), LinkPoseSource::Tf);
    EXPECT_NEAR(cart.display.link_transform("base").translation.x, 7.0, 1e-9);
}

TEST(RobotModelDisplay, NewDescriptionReplacesTheOldOne)
{
    Cart cart;
    cart.draw();
    ASSERT_EQ(cart.display.robot_description().links.size(), 3u);
    cart.display.set_robot_description(R"(<robot name="b"><link name="only"/></robot>)");
    cart.draw();
    EXPECT_EQ(cart.display.robot_description().links.size(), 1u);
    cart.display.set_robot_description("<robot name='c'><link/></robot>");
    cart.draw();
    EXPECT_EQ(cart.display.status(), DisplayStatus::Error);
    EXPECT_EQ(cart.scene.entity_count(), 0u);
    cart.display.set_robot_description(kCart);
    cart.draw();
    EXPECT_EQ(cart.display.robot_description().links.size(), 3u);
}

TEST(RobotModelDisplay, MeshesAreSharedScaledAndReportedWhenMissing)
{
    namespace fs = std::filesystem;
    const fs::path dir =
        fs::temp_directory_path()
        / ("spectra_robot_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    std::ofstream(dir / "a.obj") << "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";

    const std::string uri = "file://" + (dir / "a.obj").string();
    Cart              cart(R"(<robot name="m">
<link name="a"><visual><geometry><mesh filename=")"
              + uri + R"(" scale="2 3 4"/></geometry>
  <material name="m"><color rgba="0 0 1 1"/></material></visual></link>
<link name="b"><visual><geometry><mesh filename=")"
              + uri + R"("/></geometry></visual>
  <visual><geometry><mesh filename="http://example.com/b.stl"/></geometry></visual></link>
</robot>)");
    add_tf(cart.buffer, "map", "a", 1.0);
    add_tf(cart.buffer, "map", "b", 2.0);
    cart.draw_loaded();

    ASSERT_EQ(cart.scene.entity_count(), 2u);
    const SceneEntity& a = cart.scene.entities()[0];
    const SceneEntity& b = cart.scene.entities()[1];
    EXPECT_EQ(a.type, "robot_mesh");
    EXPECT_DOUBLE_EQ(a.scale.y, 3.0);
    EXPECT_FLOAT_EQ(a.color.b, 1.0f);
    EXPECT_FLOAT_EQ(a.color.r, 0.0f);
    EXPECT_EQ(a.mesh->id, b.mesh->id);   // one buffer for both
    EXPECT_EQ(cart.display.status(), DisplayStatus::Warn);
    EXPECT_NE(cart.display.status_text().find("1 meshes not loaded"), std::string::npos);
    EXPECT_NE(cart.display.status_text().find("http"), std::string::npos);

    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(RobotModelDisplay, SettingsSurviveARoundTrip)
{
    RobotModelDisplay first;
    EXPECT_EQ(first.topic(), "/robot_description");
    first.deserialize_config_blob(
        "topic=/arm/description;source=parameter;node=/arm/rsp;parameter=urdf;joint_topic=/arm/js;"
        "tf_prefix=arm/;show_visuals=0;show_collision_shapes=1;show_frame_axes=1;show_joint_axes=1;"
        "ignore_up_axis=1;alpha=0.25");
    RobotModelDisplay second;
    second.deserialize_config_blob(first.serialize_config_blob());
    EXPECT_EQ(second.serialize_config_blob(), first.serialize_config_blob());
    EXPECT_EQ(second.topic(), "/arm/description");
    EXPECT_EQ(second.source(), RobotModelDisplay::Source::Parameter);
    EXPECT_EQ(second.playback_topics(), (std::vector<std::string>{"/arm/description", "/arm/js"}));
    EXPECT_NE(second.serialize_config_blob().find("alpha=0.25"), std::string::npos);
}

TEST(RobotModelDisplay, SessionsFromBeforeTheTopicSourceGetTheDefaultTopic)
{
    RobotModelDisplay display;
    display.set_topic("");   // what the session restores first
    display.deserialize_config_blob(
        "parameter=robot_description;show_collision_shapes=1;joint_topic=/js");
    EXPECT_EQ(display.topic(), "/robot_description");
    EXPECT_EQ(display.source(), RobotModelDisplay::Source::Topic);
    EXPECT_NE(display.serialize_config_blob().find("show_visuals=1;show_collision_shapes=0"),
              std::string::npos);
}

TEST(RobotKinematics, MimicJointsFollowTheOther)
{
    const auto parsed = UrdfParser::parse_string(R"(
<robot name="g"><link name="a"/><link name="l"/><link name="r"/>
  <joint name="left" type="prismatic"><parent link="a"/><child link="l"/><axis xyz="1 0 0"/></joint>
  <joint name="right" type="prismatic"><parent link="a"/><child link="r"/><axis xyz="1 0 0"/>
    <mimic joint="left" multiplier="-2" offset="0.5"/></joint>
</robot>)");
    ASSERT_TRUE(parsed) << parsed.error;
    const auto poses = RobotKinematics(parsed.robot).resolve({{"left", 0.25}}, {});
    EXPECT_DOUBLE_EQ(poses[1].pose.translation.x, 0.25);
    EXPECT_DOUBLE_EQ(poses[2].pose.translation.x, 0.0);
    EXPECT_EQ(poses[2].source, LinkPoseSource::Joints);
}

TEST(RobotKinematics, LoopsAndSecondParentsAreIgnored)
{
    const auto parsed = UrdfParser::parse_string(R"(
<robot name="loop"><link name="a"/><link name="b"/><link name="c"/>
  <joint name="ab" type="fixed"><parent link="a"/><child link="b"/><origin xyz="1 0 0"/>
    <mimic joint="ab"/></joint>
  <joint name="ba" type="fixed"><parent link="b"/><child link="a"/><origin xyz="1 0 0"/></joint>
  <joint name="ca" type="fixed"><parent link="c"/><child link="a"/></joint>
  <joint name="cc" type="fixed"><parent link="c"/><child link="c"/></joint>
  <joint name="xx" type="fixed"><parent link="c"/><child link="nowhere"/></joint>
</robot>)");
    ASSERT_TRUE(parsed) << parsed.error;
    const RobotKinematics kinematics(parsed.robot);
    EXPECT_EQ(kinematics.resolve({}, {}).size(), 3u);
    EXPECT_GE(kinematics.ignored_joints(), 3u);
}
