// Array element accessors of MessageIntrospector: "position[3]",
// "pose.covariance[35]", "points[2].x".  Uses real ROS messages; needs no
// running node.

#include <gtest/gtest.h>

#include <cmath>
#include <geometry_msgs/msg/polygon.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rosidl_typesupport_cpp/message_type_support.hpp>
#include <sensor_msgs/msg/joint_state.hpp>

#include "message_introspector.hpp"

using namespace spectra::adapters::ros2;

namespace
{
class ArrayAccessors : public ::testing::Test
{
   protected:
    MessageIntrospector intr_;

    std::shared_ptr<const MessageSchema> schema(const std::string& type)
    {
        auto s = intr_.introspect(type);
        EXPECT_NE(s, nullptr) << type;
        return s;
    }
};
}   // namespace

TEST_F(ArrayAccessors, DynamicArrayElement)
{
    auto s = schema("sensor_msgs/msg/JointState");
    ASSERT_NE(s, nullptr);
    sensor_msgs::msg::JointState msg;
    msg.position = {0.5, 1.5, 2.5, 3.5};

    const auto acc = intr_.make_accessor(*s, "position[3]");
    ASSERT_TRUE(acc.valid());
    double v = 0.0;
    ASSERT_TRUE(acc.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 3.5);

    const auto first = intr_.make_accessor(*s, "position[0]");
    ASSERT_TRUE(first.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 0.5);
}

TEST_F(ArrayAccessors, OutOfRangeGivesNoSampleAndNoCrash)
{
    auto s = schema("sensor_msgs/msg/JointState");
    ASSERT_NE(s, nullptr);
    sensor_msgs::msg::JointState msg;
    msg.position = {1.0, 2.0};

    const auto acc = intr_.make_accessor(*s, "position[5]");
    ASSERT_TRUE(acc.valid());   // the path is fine; this message is too short
    double v = 42.0;
    EXPECT_FALSE(acc.extract(&msg, v));
    EXPECT_TRUE(std::isnan(acc.extract_double(&msg)));

    // The same accessor works again once the array is long enough.
    msg.position.resize(6, 9.0);
    EXPECT_TRUE(acc.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 9.0);

    // An empty array and a null message are safe too.
    msg.position.clear();
    EXPECT_FALSE(acc.extract(&msg, v));
    EXPECT_FALSE(acc.extract(nullptr, v));
}

TEST_F(ArrayAccessors, FixedArrayElementAndBounds)
{
    auto s = schema("nav_msgs/msg/Odometry");
    ASSERT_NE(s, nullptr);
    nav_msgs::msg::Odometry msg;
    msg.pose.covariance[35] = 0.25;
    msg.pose.covariance[7]  = 0.75;

    double     v    = 0.0;
    const auto last = intr_.make_accessor(*s, "pose.covariance[35]");
    ASSERT_TRUE(last.valid());
    ASSERT_TRUE(last.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 0.25);

    const auto mid = intr_.make_accessor(*s, "pose.covariance[7]");
    ASSERT_TRUE(mid.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 0.75);

    // One past the end of a fixed array is a missing element, not a read.
    const auto past = intr_.make_accessor(*s, "pose.covariance[36]");
    if (past.valid())
    {
        EXPECT_FALSE(past.extract(&msg, v));
    }
}

TEST_F(ArrayAccessors, ElementOfAnArrayOfMessages)
{
    auto s = schema("geometry_msgs/msg/Polygon");
    ASSERT_NE(s, nullptr);
    geometry_msgs::msg::Polygon msg;
    msg.points.resize(3);
    msg.points[2].x = 7.0;
    msg.points[1].y = 5.0;

    double     v   = 0.0;
    const auto acc = intr_.make_accessor(*s, "points[2].x");
    ASSERT_TRUE(acc.valid());
    ASSERT_TRUE(acc.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 7.0);

    const auto y = intr_.make_accessor(*s, "points[1].y");
    ASSERT_TRUE(y.extract(&msg, v));
    EXPECT_DOUBLE_EQ(v, 5.0);

    const auto missing = intr_.make_accessor(*s, "points[3].x");
    ASSERT_TRUE(missing.valid());
    EXPECT_FALSE(missing.extract(&msg, v));
}

TEST_F(ArrayAccessors, IndexOnANonArrayIsInvalid)
{
    auto s = schema("nav_msgs/msg/Odometry");
    ASSERT_NE(s, nullptr);
    EXPECT_FALSE(intr_.make_accessor(*s, "pose.pose.position.x[0]").valid());
    EXPECT_FALSE(intr_.make_accessor(*s, "pose.covariance[x]").valid());
    EXPECT_FALSE(intr_.make_accessor(*s, "pose.covariance[").valid());
}

TEST_F(ArrayAccessors, UnindexedPathsKeepTheirMeaning)
{
    auto s = schema("sensor_msgs/msg/JointState");
    ASSERT_NE(s, nullptr);
    sensor_msgs::msg::JointState msg;
    msg.position = {4.0, 5.0};

    // No index: element 0, as before.
    const auto acc = intr_.make_accessor(*s, "position");
    ASSERT_TRUE(acc.valid());
    EXPECT_DOUBLE_EQ(acc.extract_double(&msg), 4.0);

    // The schema finds the array field from an indexed path.
    const FieldDescriptor* fd = s->find_field("position[1]");
    ASSERT_NE(fd, nullptr);
    EXPECT_EQ(fd->name, "position");
    EXPECT_TRUE(fd->is_array);
}
