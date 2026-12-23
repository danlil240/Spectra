// Pure helpers behind the topic monitor: table columns and header-stamp latency.
// No ROS runtime needed.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "adapters/ros2/ui/topic_header_stamp.hpp"
#include "adapters/ros2/ui/topic_table_columns.hpp"

using namespace spectra::adapters::ros2;

// ---------------------------------------------------------------------------
// Topic monitor columns
// ---------------------------------------------------------------------------

TEST(TopicTableColumns, WidePanelKeepsEveryWantedColumn)
{
    TopicColumnWants wants;
    wants.pubs = wants.subs = wants.bw = true;
    const auto plan                    = plan_topic_columns(1000.0f, wants);
    EXPECT_TRUE(plan.type && plan.hz && plan.age && plan.pubs && plan.subs && plan.bw);
    EXPECT_TRUE(plan.actions);
}

TEST(TopicTableColumns, NarrowPanelGivesTheNameItsMinimumFirst)
{
    for (float w : {200.0f, 260.0f, 300.0f, 360.0f, 420.0f, 520.0f})
    {
        const auto plan = plan_topic_columns(w, TopicColumnWants{});
        EXPECT_GE(topic_name_column_width(w, plan), std::min(w, kTopicNameMinW)) << "width " << w;
    }
}

TEST(TopicTableColumns, ColumnsDropInPriorityOrder)
{
    const TopicColumnWants wants;   // type, hz, age
    // Just room for the name and the rate.
    auto plan = plan_topic_columns(kTopicNameMinW + kTopicColHzW + 1.0f, wants);
    EXPECT_TRUE(plan.hz);
    EXPECT_FALSE(plan.age);
    EXPECT_FALSE(plan.type);
    EXPECT_FALSE(plan.actions);

    // No room: the name alone.
    plan = plan_topic_columns(kTopicNameMinW, wants);
    EXPECT_FALSE(plan.hz || plan.age || plan.type || plan.actions);
}

TEST(TopicTableColumns, IconsGoBeforeTheNameIsSqueezed)
{
    const TopicColumnWants wants;
    const float            w    = kTopicNameMinW + kTopicColHzW + kTopicColAgeW + kTopicColTypeW;
    const auto             plan = plan_topic_columns(w, wants);
    EXPECT_TRUE(plan.type);
    EXPECT_FALSE(plan.actions);   // 84 px more are needed for the icons
    EXPECT_GE(topic_name_column_width(w, plan), kTopicNameMinW);
}

TEST(TopicTableColumns, SwitchedOffColumnsStayOff)
{
    TopicColumnWants wants;
    wants.type      = false;
    wants.hz        = false;
    const auto plan = plan_topic_columns(2000.0f, wants);
    EXPECT_FALSE(plan.type);
    EXPECT_FALSE(plan.hz);
    EXPECT_TRUE(plan.age);
}

// ---------------------------------------------------------------------------
// Header stamp latency
// ---------------------------------------------------------------------------

namespace
{

FieldDescriptor leaf(const char* name, FieldType t)
{
    FieldDescriptor f;
    f.name = name;
    f.type = t;
    return f;
}

MessageSchema stamped_schema()
{
    FieldDescriptor stamp  = leaf("stamp", FieldType::Message);
    stamp.children         = {leaf("sec", FieldType::Int32), leaf("nanosec", FieldType::Uint32)};
    FieldDescriptor header = leaf("header", FieldType::Message);
    header.children        = {stamp, leaf("frame_id", FieldType::String)};
    MessageSchema s;
    s.type_name = "sensor_msgs/msg/Imu";
    s.fields    = {header, leaf("orientation", FieldType::Message)};
    return s;
}

std::vector<uint8_t> cdr_le(int32_t sec, uint32_t nsec)
{
    std::vector<uint8_t> b = {0x00, 0x01, 0x00, 0x00};
    for (uint32_t v : {static_cast<uint32_t>(sec), nsec})
        for (int i = 0; i < 4; ++i)
            b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
    b.push_back(0x05);   // the start of the next field
    return b;
}

}   // namespace

TEST(TopicHeaderStamp, ImuStyleSchemaHasAHeader)
{
    EXPECT_TRUE(schema_starts_with_header_stamp(stamped_schema()));
}

TEST(TopicHeaderStamp, SchemasWithoutALeadingStampedHeaderDoNot)
{
    MessageSchema twist;
    twist.type_name = "geometry_msgs/msg/Twist";
    twist.fields    = {leaf("linear", FieldType::Message), leaf("angular", FieldType::Message)};
    EXPECT_FALSE(schema_starts_with_header_stamp(twist));
    EXPECT_FALSE(schema_starts_with_header_stamp(MessageSchema{}));

    MessageSchema late = stamped_schema();
    std::swap(late.fields[0], late.fields[1]);   // header is not the first field
    EXPECT_FALSE(schema_starts_with_header_stamp(late));

    MessageSchema no_stamp = stamped_schema();
    no_stamp.fields[0].children.erase(no_stamp.fields[0].children.begin());
    EXPECT_FALSE(schema_starts_with_header_stamp(no_stamp));
}

TEST(TopicHeaderStamp, ReadsLittleEndianStamp)
{
    const auto bytes = cdr_le(1700000000, 250000000);
    const auto ns    = cdr_leading_header_stamp_ns(bytes);
    ASSERT_TRUE(ns.has_value());
    EXPECT_EQ(*ns, 1700000000LL * 1000000000LL + 250000000LL);
}

TEST(TopicHeaderStamp, ReadsBigEndianStamp)
{
    // sec = 5, nanosec = 7, big endian.
    const std::vector<uint8_t> bytes = {0x00, 0x00, 0x00, 0x00, 0, 0, 0, 5, 0, 0, 0, 7, 0x01};
    const auto                 ns    = cdr_leading_header_stamp_ns(bytes);
    ASSERT_TRUE(ns.has_value());
    EXPECT_EQ(*ns, 5LL * 1000000000LL + 7LL);
}

TEST(TopicHeaderStamp, RejectsShortOrUnknownEncodings)
{
    EXPECT_FALSE(cdr_leading_header_stamp_ns(std::vector<uint8_t>{0, 1, 0, 0, 1, 2, 3}));
    auto bytes = cdr_le(10, 10);
    bytes[1]   = 0x07;   // not plain CDR
    EXPECT_FALSE(cdr_leading_header_stamp_ns(bytes));
    EXPECT_FALSE(cdr_leading_header_stamp_ns(cdr_le(10, 2000000000u)));   // nanosec out of range
}

TEST(TopicHeaderStamp, LatencyIsArrivalMinusStamp)
{
    const int64_t stamp = 1700000000LL * 1000000000LL;
    EXPECT_EQ(header_latency_us(stamp + 2'500'000, stamp), 2500);
}

TEST(TopicHeaderStamp, UnusableStampsGiveNoLatency)
{
    const int64_t now = 1700000000LL * 1000000000LL;
    EXPECT_EQ(header_latency_us(now, 0), -1);                             // unstamped
    EXPECT_EQ(header_latency_us(now, now + 1'000'000), -1);               // from the future
    EXPECT_EQ(header_latency_us(now, now - 7200LL * 1000000000LL), -1);   // simulation / replay
}
