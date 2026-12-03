// Unit tests for cdr_field_decoder: field values from serialized ROS 2 messages.
//
// The messages are serialized with rclcpp::Serialization, so the bytes are the
// real CDR layout (strings and sequences included), not a hand-written one.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/float64.hpp>

#include "cdr_field_decoder.hpp"
#include "message_introspector.hpp"

using namespace spectra::adapters::ros2;

namespace
{

template <typename Msg>
std::vector<uint8_t> to_cdr(const Msg& msg)
{
    rclcpp::Serialization<Msg> serializer;
    rclcpp::SerializedMessage  ser;
    serializer.serialize_message(&msg, &ser);
    const auto& rcl = ser.get_rcl_serialized_message();
    return std::vector<uint8_t>(rcl.buffer, rcl.buffer + rcl.buffer_length);
}

// One accessor per path, in order.
std::vector<FieldAccessor> make_accessors(MessageIntrospector&            intr,
                                          const std::string&              type,
                                          const std::vector<std::string>& paths)
{
    auto schema = intr.introspect(type);
    EXPECT_TRUE(schema) << type;
    std::vector<FieldAccessor> accs;
    if (!schema)
        return accs;
    for (const auto& p : paths)
    {
        accs.push_back(intr.make_accessor(*schema, p));
        EXPECT_TRUE(accs.back().valid()) << p;
    }
    return accs;
}

}   // namespace

TEST(CdrFieldDecoder, Float64Scalar)
{
    MessageIntrospector intr;
    auto                dec  = CdrMessageDecoder::create("std_msgs/msg/Float64");
    auto                accs = make_accessors(intr, "std_msgs/msg/Float64", {"data"});
    ASSERT_TRUE(dec);

    std_msgs::msg::Float64 m;
    m.data = 42.5;
    std::vector<double> out(1, 0.0);
    ASSERT_TRUE(decode_cdr_fields(*dec, to_cdr(m), accs, out));
    EXPECT_DOUBLE_EQ(out[0], 42.5);
}

TEST(CdrFieldDecoder, ImuFieldsAfterHeaderStringForEveryFrameIdLength)
{
    MessageIntrospector intr;
    auto                dec  = CdrMessageDecoder::create("sensor_msgs/msg/Imu");
    auto                accs = make_accessors(intr,
                               "sensor_msgs/msg/Imu",
                                              {"header.stamp.nanosec",
                                               "orientation.w",
                                               "angular_velocity.x",
                                               "angular_velocity.y",
                                               "angular_velocity.z",
                                               "linear_acceleration.x",
                                               "linear_acceleration.y",
                                               "linear_acceleration.z"});
    ASSERT_TRUE(dec);
    ASSERT_EQ(accs.size(), 8u);

    // The decoder (and its message object) is reused across all lengths.
    for (const size_t len : {0u, 1u, 7u, 40u})
    {
        sensor_msgs::msg::Imu imu;
        imu.header.stamp.nanosec  = 123456u;
        imu.header.frame_id       = std::string(len, 'x');
        imu.orientation.w         = 0.5;
        imu.angular_velocity.x    = 1.25;
        imu.angular_velocity.y    = -2.5;
        imu.angular_velocity.z    = 3.75;
        imu.linear_acceleration.x = 9.5;
        imu.linear_acceleration.y = -8.25;
        imu.linear_acceleration.z = 0.125;

        std::vector<double> out(accs.size(), 0.0);
        ASSERT_TRUE(decode_cdr_fields(*dec, to_cdr(imu), accs, out)) << "len " << len;
        EXPECT_DOUBLE_EQ(out[0], 123456.0) << "len " << len;
        EXPECT_DOUBLE_EQ(out[1], 0.5) << "len " << len;
        EXPECT_DOUBLE_EQ(out[2], 1.25) << "len " << len;
        EXPECT_DOUBLE_EQ(out[3], -2.5) << "len " << len;
        EXPECT_DOUBLE_EQ(out[4], 3.75) << "len " << len;
        EXPECT_DOUBLE_EQ(out[5], 9.5) << "len " << len;
        EXPECT_DOUBLE_EQ(out[6], -8.25) << "len " << len;
        EXPECT_DOUBLE_EQ(out[7], 0.125) << "len " << len;
    }
}

TEST(CdrFieldDecoder, FieldsAfterSequences)
{
    MessageIntrospector intr;
    auto                dec = CdrMessageDecoder::create("sensor_msgs/msg/JointState");
    auto                accs =
        make_accessors(intr, "sensor_msgs/msg/JointState", {"position", "velocity", "effort"});
    ASSERT_TRUE(dec);

    sensor_msgs::msg::JointState js;
    js.header.frame_id = "base";
    js.name            = {"a", "bb", "ccc"};
    js.position        = {1.0, 2.0, 3.0};
    js.velocity        = {10.0, 20.0, 30.0};
    js.effort          = {100.0, 200.0, 300.0};

    std::vector<double> out(accs.size(), 0.0);
    ASSERT_TRUE(decode_cdr_fields(*dec, to_cdr(js), accs, out));
    EXPECT_DOUBLE_EQ(out[0], 1.0);
    EXPECT_DOUBLE_EQ(out[1], 10.0);
    EXPECT_DOUBLE_EQ(out[2], 100.0);

    // Other elements through the decoded message object.
    EXPECT_DOUBLE_EQ(accs[1].extract_double(dec->message(), 2), 30.0);
    EXPECT_TRUE(std::isnan(accs[1].extract_double(dec->message(), 3)));

    // A following message with empty sequences: no values from the previous one.
    sensor_msgs::msg::JointState empty;
    ASSERT_TRUE(decode_cdr_fields(*dec, to_cdr(empty), accs, out));
    EXPECT_TRUE(std::isnan(out[0]));
    EXPECT_TRUE(std::isnan(out[1]));
    EXPECT_TRUE(std::isnan(out[2]));
}

TEST(CdrFieldDecoder, TruncatedBytesAreRejectedAndDecoderRecovers)
{
    MessageIntrospector intr;
    auto                dec  = CdrMessageDecoder::create("sensor_msgs/msg/Imu");
    auto                accs = make_accessors(intr, "sensor_msgs/msg/Imu", {"angular_velocity.x"});
    ASSERT_TRUE(dec);

    sensor_msgs::msg::Imu imu;
    imu.header.frame_id    = "imu_link";
    imu.angular_velocity.x = 6.5;
    const auto full        = to_cdr(imu);

    std::vector<double> out(1, -1.0);

    // Shorter than the CDR header.
    EXPECT_FALSE(decode_cdr_fields(*dec, std::span<const uint8_t>(full.data(), 3), accs, out));
    // Empty.
    EXPECT_FALSE(decode_cdr_fields(*dec, std::span<const uint8_t>(), accs, out));
    // Cut in the middle of the message.
    EXPECT_FALSE(
        decode_cdr_fields(*dec, std::span<const uint8_t>(full.data(), full.size() / 2), accs, out));
    EXPECT_DOUBLE_EQ(out[0], -1.0);   // untouched on failure

    // The same decoder still works afterwards.
    ASSERT_TRUE(decode_cdr_fields(*dec, full, accs, out));
    EXPECT_DOUBLE_EQ(out[0], 6.5);
}

TEST(CdrFieldDecoder, UnknownTypeHasNoDecoder)
{
    EXPECT_EQ(CdrMessageDecoder::create("no_such_pkg/msg/Nothing"), nullptr);
    EXPECT_EQ(CdrMessageDecoder::create("not-a-type"), nullptr);
}

TEST(CdrFieldDecoder, DecodablePathsCoverNestedAndSequenceFields)
{
    MessageIntrospector intr;
    auto                imu = intr.introspect("sensor_msgs/msg/Imu");
    ASSERT_TRUE(imu);
    const auto imu_paths = cdr_decodable_paths(*imu);
    EXPECT_NE(std::find(imu_paths.begin(), imu_paths.end(), "linear_acceleration.z"),
              imu_paths.end());
    EXPECT_NE(std::find(imu_paths.begin(), imu_paths.end(), "header.stamp.sec"), imu_paths.end());

    auto js = intr.introspect("sensor_msgs/msg/JointState");
    ASSERT_TRUE(js);
    const auto js_paths = cdr_decodable_paths(*js);
    EXPECT_NE(std::find(js_paths.begin(), js_paths.end(), "velocity"), js_paths.end());
}
