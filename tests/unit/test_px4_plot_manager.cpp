// Unit tests for Px4PlotManager — field management and data extraction.
//
// Tests plot field add/remove, ULog data loading, and topic/field listing.
// No GPU, no ImGui context, no network needed.

#include <gtest/gtest.h>

#include "px4_plot_manager.hpp"
#include "ulog_builder.hpp"
#include "ulog_reader.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace spectra::adapters::px4;

static std::string temp_path(const std::string& name)
{
    return "/tmp/spectra_pm_test_" + name + ".ulg";
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

TEST(Px4PlotManagerTest, DefaultState)
{
    Px4PlotManager mgr;
    EXPECT_EQ(mgr.field_count(), 0u);
    EXPECT_FALSE(mgr.is_live_mode());
    EXPECT_FALSE(mgr.has_ulog_data());
    EXPECT_TRUE(mgr.available_topics().empty());
}

TEST(Px4PlotManagerTest, AddAndRemoveField)
{
    Px4PlotManager mgr;

    size_t idx = mgr.add_field("attitude", "roll");
    EXPECT_EQ(mgr.field_count(), 1u);
    EXPECT_EQ(mgr.fields()[idx].topic, "attitude");
    EXPECT_EQ(mgr.fields()[idx].field, "roll");
    EXPECT_EQ(mgr.fields()[idx].label, "attitude.roll");

    mgr.add_field("attitude", "pitch");
    EXPECT_EQ(mgr.field_count(), 2u);

    mgr.remove_field(0);
    EXPECT_EQ(mgr.field_count(), 1u);
    EXPECT_EQ(mgr.fields()[0].field, "pitch");

    mgr.remove_topic("attitude");
    EXPECT_EQ(mgr.field_count(), 0u);
}

TEST(Px4PlotManagerTest, AddArrayField)
{
    Px4PlotManager mgr;
    size_t         idx = mgr.add_field("quat_msg", "q", 2, 0);
    EXPECT_EQ(mgr.fields()[idx].label, "quat_msg.q[2]");
    EXPECT_EQ(mgr.fields()[idx].array_idx, 2);
}

TEST(Px4PlotManagerTest, AddMultiInstanceField)
{
    Px4PlotManager mgr;
    size_t         idx = mgr.add_field("sensor", "temp", -1, 1);
    EXPECT_EQ(mgr.fields()[idx].label, "sensor.temp (1)");
}

TEST(Px4PlotManagerTest, AddLiveField)
{
    Px4PlotManager mgr;
    size_t         idx = mgr.add_live_field("ATTITUDE", "roll");
    EXPECT_EQ(mgr.fields()[idx].topic, "ATTITUDE");
    EXPECT_EQ(mgr.fields()[idx].field, "roll");
    EXPECT_EQ(mgr.fields()[idx].label, "ATTITUDE.roll");
}

TEST(Px4PlotManagerTest, LoadULogAndExtractData)
{
    ULogBuilder builder;
    builder.add_format("test_topic:uint64_t timestamp;float value");
    builder.add_subscription(0, 1, "test_topic");

    float v1 = 42.0f, v2 = 84.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&v1), sizeof(float));
    builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(&v2), sizeof(float));

    std::string path = builder.write_to_file(temp_path("load"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));

    Px4PlotManager mgr;
    mgr.load_ulog(reader);
    EXPECT_TRUE(mgr.has_ulog_data());

    // Available topics.
    auto topics = mgr.available_topics();
    ASSERT_EQ(topics.size(), 1u);
    EXPECT_EQ(topics[0], "test_topic");

    // Available fields.
    // The per-message timestamp is the time axis, not a field.
    auto fields = mgr.topic_fields("test_topic");
    ASSERT_EQ(fields.size(), 1u);
    EXPECT_EQ(fields[0], "value");

    // Add field and check data.
    size_t idx = mgr.add_field("test_topic", "value");
    auto&  pf  = mgr.fields()[idx];
    ASSERT_EQ(pf.times.size(), 2u);
    ASSERT_EQ(pf.values.size(), 2u);
    EXPECT_FLOAT_EQ(pf.values[0], 42.0f);
    EXPECT_FLOAT_EQ(pf.values[1], 84.0f);

    std::remove(path.c_str());
}

namespace
{

template <typename T>
void put(std::vector<uint8_t>& p, T v)
{
    // resize + memcpy rather than a range insert: GCC 13 reports a false
    // -Wnonnull on vector::insert here when the vector starts out empty.
    const size_t n = p.size();
    p.resize(n + sizeof(T));
    std::memcpy(p.data() + n, &v, sizeof(T));
}

void add_row(ULogBuilder& b, uint16_t msg_id, uint64_t ts, const std::vector<uint8_t>& payload)
{
    b.add_data(msg_id, ts, payload.data(), payload.size());
}

}   // namespace

TEST(Px4PlotManagerTest, MultiInstanceTopicsListAndPlot)
{
    ULogBuilder b;
    b.add_format("multi:uint64_t timestamp;float v");
    b.add_subscription(0, 1, "multi");
    b.add_subscription(1, 2, "multi");
    for (int i = 0; i < 3; ++i)
    {
        std::vector<uint8_t> p0, p1;
        put(p0, static_cast<float>(i));
        put(p1, static_cast<float>(100 + i));
        add_row(b, 1, 1000000 + static_cast<uint64_t>(i) * 1000, p0);
        add_row(b, 2, 1000000 + static_cast<uint64_t>(i) * 1000, p1);
    }
    const std::string path = b.write_to_file(temp_path("multi"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    EXPECT_EQ(mgr.available_topics(), (std::vector<std::string>{"multi", "multi[1]"}));
    EXPECT_EQ(Px4PlotManager::split_topic_key("multi[1]"),
              (std::pair<std::string, uint8_t>{"multi", 1}));
    EXPECT_EQ(Px4PlotManager::split_topic_key("multi"),
              (std::pair<std::string, uint8_t>{"multi", 0}));
    EXPECT_EQ(mgr.topic_fields("multi", 0), (std::vector<std::string>{"v"}));
    EXPECT_EQ(mgr.topic_fields("multi", 1), (std::vector<std::string>{"v"}));

    const size_t i0 = mgr.add_field("multi", "v", -1, 0);
    const size_t i1 = mgr.add_field("multi", "v", -1, 1);
    ASSERT_NE(i0, i1);
    ASSERT_EQ(mgr.fields()[i0].values.size(), 3u);
    ASSERT_EQ(mgr.fields()[i1].values.size(), 3u);
    EXPECT_FLOAT_EQ(mgr.fields()[i0].values[2], 2.0f);
    EXPECT_FLOAT_EQ(mgr.fields()[i1].values[2], 102.0f);

    std::remove(path.c_str());
}

TEST(Px4PlotManagerTest, IntegerArrayElementPlotsRealValues)
{
    ULogBuilder b;
    b.add_format("arr:uint64_t timestamp;uint16_t[4] w");
    b.add_subscription(0, 1, "arr");
    for (uint16_t i = 0; i < 3; ++i)
    {
        std::vector<uint8_t> p;
        for (uint16_t k = 0; k < 4; ++k)
            put<uint16_t>(p, static_cast<uint16_t>(k * 100 + i));
        add_row(b, 1, 1000000 + static_cast<uint64_t>(i) * 1000, p);
    }
    const std::string path = b.write_to_file(temp_path("u16arr"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    EXPECT_EQ(mgr.topic_fields("arr"), (std::vector<std::string>{"w[0]", "w[1]", "w[2]", "w[3]"}));
    const size_t idx = mgr.add_field("arr", "w", 2);
    ASSERT_EQ(mgr.fields()[idx].values.size(), 3u);
    EXPECT_FLOAT_EQ(mgr.fields()[idx].values[0], 200.0f);
    EXPECT_FLOAT_EQ(mgr.fields()[idx].values[2], 202.0f);

    std::remove(path.c_str());
}

TEST(Px4PlotManagerTest, NestedFieldReachableByFlattenedPath)
{
    ULogBuilder b;
    b.add_format("inner:float a;float b");
    b.add_format("outer:uint64_t timestamp;inner pos;float z");
    b.add_subscription(0, 1, "outer");
    for (int i = 0; i < 3; ++i)
    {
        std::vector<uint8_t> p;
        put(p, 1.0f + static_cast<float>(i));    // pos.a
        put(p, 10.0f + static_cast<float>(i));   // pos.b
        put(p, 0.5f);                            // z
        add_row(b, 1, 1000000 + static_cast<uint64_t>(i) * 1000, p);
    }
    const std::string path = b.write_to_file(temp_path("nested"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    EXPECT_EQ(mgr.topic_fields("outer"), (std::vector<std::string>{"pos.a", "pos.b", "z"}));
    const size_t idx = mgr.add_field("outer", "pos.b");
    ASSERT_EQ(mgr.fields()[idx].values.size(), 3u);
    EXPECT_FLOAT_EQ(mgr.fields()[idx].values[1], 11.0f);

    std::remove(path.c_str());
}

TEST(Px4PlotManagerTest, BootTimeStampsKeepMillisecondSpacing)
{
    // 2 h since boot, 1 ms apart: float seconds cannot resolve this.
    constexpr uint64_t t0 = 7200ull * 1000000ull;
    ULogBuilder        b;
    b.add_format("fast:uint64_t timestamp;float v");
    b.add_subscription(0, 1, "fast");
    for (uint64_t i = 0; i < 50; ++i)
    {
        std::vector<uint8_t> p;
        put(p, static_cast<float>(i));
        add_row(b, 1, t0 + i * 1000, p);
    }
    const std::string path = b.write_to_file(temp_path("boot"));

    ULogReader reader;
    ASSERT_TRUE(reader.open(path));
    Px4PlotManager mgr;
    mgr.load_ulog(reader);

    const size_t idx = mgr.add_field("fast", "v");
    const auto&  t   = mgr.fields()[idx].times;
    ASSERT_EQ(t.size(), 50u);
    for (size_t i = 1; i < t.size(); ++i)
    {
        ASSERT_GT(t[i], t[i - 1]);
        EXPECT_NEAR(t[i] - t[i - 1], 1e-3, 1e-6);
    }

    std::remove(path.c_str());
}

TEST(Px4PlotManagerTest, AddingSameFieldTwiceKeepsOneEntry)
{
    Px4PlotManager mgr;
    const size_t   a = mgr.add_field("attitude", "roll");
    const size_t   b = mgr.add_field("attitude", "roll");
    EXPECT_EQ(a, b);
    EXPECT_EQ(mgr.field_count(), 1u);

    // A different instance or array element is a different field.
    EXPECT_NE(mgr.add_field("attitude", "roll", -1, 1), a);
    EXPECT_NE(mgr.add_field("attitude", "q", 0), a);
    EXPECT_EQ(mgr.field_count(), 3u);
}

TEST(Px4PlotManagerTest, Clear)
{
    Px4PlotManager mgr;
    mgr.add_field("topic1", "field1");
    mgr.add_field("topic2", "field2");
    EXPECT_EQ(mgr.field_count(), 2u);

    mgr.clear();
    EXPECT_EQ(mgr.field_count(), 0u);
    EXPECT_FALSE(mgr.has_ulog_data());
    EXPECT_FALSE(mgr.is_live_mode());
}

TEST(Px4PlotManagerTest, TimeWindow)
{
    Px4PlotManager mgr;
    EXPECT_DOUBLE_EQ(mgr.time_window(), 30.0);

    mgr.set_time_window(60.0);
    EXPECT_DOUBLE_EQ(mgr.time_window(), 60.0);
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
