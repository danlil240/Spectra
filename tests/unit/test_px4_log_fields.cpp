// Unit tests for Px4LogFields: the topics, fields and samples of a ULog, and
// which instance of a topic is read when none is named.

#include <gtest/gtest.h>

#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "adapters/px4/logs/px4_instances.hpp"
#include "adapters/px4/logs/px4_log_fields.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "ulog_builder.hpp"

using namespace spectra::px4;

namespace
{

std::string temp_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_px4_fields_" + name + ".ulg"))
        .string();
}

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

struct Samples
{
    std::vector<double> times;
    std::vector<double> values;
};

Samples samples(const Px4LogFields& log,
                const std::string&  topic,
                const std::string&  field,
                int                 array_idx = -1,
                uint8_t             multi_id  = 0)
{
    Samples s;
    EXPECT_TRUE(log.read(topic, field, array_idx, multi_id, s.times, s.values));
    return s;
}

}   // namespace

TEST(Px4LogFieldsTest, LoadULogAndExtractData)
{
    ULogBuilder builder;
    builder.add_format("test_topic:uint64_t timestamp;float value");
    builder.add_subscription(0, 1, "test_topic");

    float v1 = 42.0f, v2 = 84.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&v1), sizeof(float));
    builder.add_data(1, 2000000, reinterpret_cast<const uint8_t*>(&v2), sizeof(float));

    std::string path = builder.write_to_file(temp_path("load"));

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));

    const Px4LogFields log(reader);
    EXPECT_TRUE(log.valid());

    // Available topics.
    auto topics = log.available_topics();
    ASSERT_EQ(topics.size(), 1u);
    EXPECT_EQ(topics[0], "test_topic");

    // Available fields.
    // The per-message timestamp is the time axis, not a field.
    auto fields = log.topic_fields("test_topic");
    ASSERT_EQ(fields.size(), 1u);
    EXPECT_EQ(fields[0], "value");

    const Samples pf = samples(log, "test_topic", "value");
    ASSERT_EQ(pf.times.size(), 2u);
    ASSERT_EQ(pf.values.size(), 2u);
    EXPECT_FLOAT_EQ(pf.values[0], 42.0f);
    EXPECT_FLOAT_EQ(pf.values[1], 84.0f);

    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, MultiInstanceTopicsListAndPlot)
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

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    EXPECT_EQ(log.available_topics(), (std::vector<std::string>{"multi", "multi[1]"}));
    EXPECT_EQ(Px4LogFields::split_topic_key("multi[1]"),
              (std::pair<std::string, uint8_t>{"multi", 1}));
    EXPECT_EQ(Px4LogFields::split_topic_key("multi"),
              (std::pair<std::string, uint8_t>{"multi", 0}));
    EXPECT_EQ(log.topic_fields("multi", 0), (std::vector<std::string>{"v"}));
    EXPECT_EQ(log.topic_fields("multi", 1), (std::vector<std::string>{"v"}));

    const Samples s0 = samples(log, "multi", "v", -1, 0);
    const Samples s1 = samples(log, "multi", "v", -1, 1);
    ASSERT_EQ(s0.values.size(), 3u);
    ASSERT_EQ(s1.values.size(), 3u);
    EXPECT_FLOAT_EQ(s0.values[2], 2.0f);
    EXPECT_FLOAT_EQ(s1.values[2], 102.0f);

    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, IntegerArrayElementPlotsRealValues)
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

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    EXPECT_EQ(log.topic_fields("arr"), (std::vector<std::string>{"w[0]", "w[1]", "w[2]", "w[3]"}));
    const Samples s = samples(log, "arr", "w", 2);
    ASSERT_EQ(s.values.size(), 3u);
    EXPECT_FLOAT_EQ(s.values[0], 200.0f);
    EXPECT_FLOAT_EQ(s.values[2], 202.0f);

    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, NestedFieldReachableByFlattenedPath)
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

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    EXPECT_EQ(log.topic_fields("outer"), (std::vector<std::string>{"pos.a", "pos.b", "z"}));
    const Samples s = samples(log, "outer", "pos.b");
    ASSERT_EQ(s.values.size(), 3u);
    EXPECT_FLOAT_EQ(s.values[1], 11.0f);

    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, BootTimeStampsKeepMillisecondSpacing)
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

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    const Samples s = samples(log, "fast", "v");
    const auto&   t = s.times;
    ASSERT_EQ(t.size(), 50u);
    for (size_t i = 1; i < t.size(); ++i)
    {
        ASSERT_GT(t[i], t[i - 1]);
        EXPECT_NEAR(t[i] - t[i - 1], 1e-3, 1e-6);
    }

    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, DefaultLabelNamesTheInstance)
{
    EXPECT_EQ(px4_default_field_label("battery_status", "voltage_v", 0),
              "battery_status.voltage_v");
    EXPECT_EQ(px4_default_field_label("battery_status", "voltage_v", 1),
              "battery_status[1].voltage_v");
    EXPECT_EQ(px4_default_field_label("q_msg", "q[2]", 3), "q_msg[3].q[2]");
}

TEST(Px4LogFieldsTest, ChooseInstancePrefersTheMostMessagesAndTheLowestIdOnATie)
{
    const std::vector<Px4TopicInstance> inst = {{0, 1, -1.0}, {2, 17953, -1.0}, {3, 17953, -1.0}};
    EXPECT_EQ(px4_choose_instance("actuator_outputs", inst), 2);

    const std::vector<Px4TopicInstance> tie = {{0, 5, -1.0}, {1, 5, -1.0}};
    EXPECT_EQ(px4_choose_instance("sensor_gps", tie), 0);

    const std::vector<Px4TopicInstance> one = {{4, 3, -1.0}};
    EXPECT_EQ(px4_choose_instance("x", one), 4);
    EXPECT_EQ(px4_choose_instance("x", {}), 0);
}

TEST(Px4LogFieldsTest, ChooseInstancePrefersAConnectedBattery)
{
    // Instance 0 has more samples but is unconnected (~0 V); instance 1 is real.
    const std::vector<Px4TopicInstance> inst = {{0, 124, 0.0}, {1, 60, 1.0}};
    EXPECT_EQ(px4_choose_instance("battery_status", inst), 1);
    // The connected rule is for battery_status only.
    EXPECT_EQ(px4_choose_instance("other_topic", inst), 0);

    // Both connected: the one with more messages; none connected or no field: most messages.
    const std::vector<Px4TopicInstance> both = {{0, 10, 1.0}, {1, 20, 0.9}};
    EXPECT_EQ(px4_choose_instance("battery_status", both), 1);
    const std::vector<Px4TopicInstance> none = {{0, 10, 0.0}, {1, 20, 0.1}};
    EXPECT_EQ(px4_choose_instance("battery_status", none), 1);
    const std::vector<Px4TopicInstance> nofield = {{0, 10, -1.0}, {1, 20, -1.0}};
    EXPECT_EQ(px4_choose_instance("battery_status", nofield), 1);
}

// EKF 1 flew for most of this log, though EKF 0 has as many samples.
TEST(Px4LogFieldsTest, BestInstanceOfAnEstimatorIsTheOnePx4Used)
{
    ULogBuilder builder;
    builder.add_format("estimator_attitude:uint64_t timestamp;float x");
    builder.add_format("estimator_selector_status:uint64_t timestamp;uint8_t primary_instance");
    builder.add_format("sensor_x:uint64_t timestamp;float x");
    builder.add_subscription(0, 1, "estimator_attitude");
    builder.add_subscription(1, 2, "estimator_attitude");
    builder.add_subscription(0, 3, "estimator_selector_status");
    builder.add_subscription(0, 4, "sensor_x");
    builder.add_subscription(1, 5, "sensor_x");
    const float v = 1.0f;
    for (uint64_t t = 1; t <= 5; ++t)
    {
        for (const uint16_t id : {1, 2, 4, 5})
            builder.add_data(id, t * 1000000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
        const uint8_t used = t < 2 ? 0 : 1;
        builder.add_data(3, t * 1000000, &used, 1);
    }
    const std::string            path = builder.write_to_file(temp_path("estimators"));
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);
    EXPECT_EQ(log.best_instance("estimator_attitude"), 1);
    EXPECT_EQ(log.best_instance("sensor_x"), 0);
    std::remove(path.c_str());
}

// PX4 logs a number for "not known" or "no output"; drawn as a value it hides the real ones.
TEST(Px4LogFieldsTest, ValuesThatMeanNoneAreNotNumbers)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format("actuator_outputs:uint64_t timestamp;float[2] output");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "actuator_outputs");
    const float battery[2][2] = {{-1.0f, -1.0f}, {16.0f, 12.5f}};
    const float outputs[2][2] = {{65535.0f, 65535.0f}, {1500.0f, 65535.0f}};
    for (uint64_t i = 0; i < 2; ++i)
    {
        const uint64_t t = (i + 1) * 1000000;
        builder.add_data(1, t, reinterpret_cast<const uint8_t*>(battery[i]), sizeof(battery[i]));
        builder.add_data(2, t, reinterpret_cast<const uint8_t*>(outputs[i]), sizeof(outputs[i]));
    }
    const std::string            path = builder.write_to_file(temp_path("no_value"));
    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    const Samples current = samples(log, "battery_status", "current_a");
    ASSERT_EQ(current.values.size(), 2u);
    EXPECT_TRUE(std::isnan(current.values[0]));
    EXPECT_DOUBLE_EQ(current.values[1], 12.5);
    EXPECT_DOUBLE_EQ(samples(log, "battery_status", "voltage_v").values[0], -1.0);
    const Samples output = samples(log, "actuator_outputs", "output", 0);
    ASSERT_EQ(output.values.size(), 2u);
    EXPECT_TRUE(std::isnan(output.values[0]));
    EXPECT_DOUBLE_EQ(output.values[1], 1500.0);
    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, BestInstanceCountsMessagesOfTheLoadedLog)
{
    ULogBuilder builder;
    builder.add_format("actuator_outputs:uint64_t timestamp;float output");
    builder.add_subscription(0, 1, "actuator_outputs");
    builder.add_subscription(2, 2, "actuator_outputs");
    const float v = 1.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    for (uint64_t t = 1; t <= 5; ++t)
        builder.add_data(2, t * 1000000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    const std::string path = builder.write_to_file(temp_path("instances"));

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    const auto inst = log.topic_instances("actuator_outputs");
    ASSERT_EQ(inst.size(), 2u);
    EXPECT_EQ(inst[0].multi_id, 0);
    EXPECT_EQ(inst[0].messages, 1u);
    EXPECT_EQ(inst[1].multi_id, 2);
    EXPECT_EQ(inst[1].messages, 5u);
    EXPECT_EQ(log.best_instance("actuator_outputs"), 2);
    EXPECT_EQ(log.best_instance("no_such_topic"), 0);
    std::remove(path.c_str());
}

TEST(Px4LogFieldsTest, BestInstanceOfBatteryFollowsTheConnectedField)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float connected");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(1, 2, "battery_status");
    for (uint64_t t = 1; t <= 6; ++t)   // instance 0: unconnected, ~0 V, more samples
    {
        const float f[2] = {-0.003f, 0.0f};
        builder.add_data(1, t * 1000000, reinterpret_cast<const uint8_t*>(f), sizeof(f));
    }
    for (uint64_t t = 1; t <= 3; ++t)   // instance 1: the real pack
    {
        const float f[2] = {46.0f, 1.0f};
        builder.add_data(2, t * 1000000, reinterpret_cast<const uint8_t*>(f), sizeof(f));
    }
    const std::string path = builder.write_to_file(temp_path("battery_instances"));

    spectra::logs::ULogLogReader reader;
    ASSERT_TRUE(reader.open(path));
    const Px4LogFields log(reader);

    const auto inst = log.topic_instances("battery_status");
    ASSERT_EQ(inst.size(), 2u);
    EXPECT_NEAR(inst[0].connected_fraction, 0.0, 1e-9);
    EXPECT_NEAR(inst[1].connected_fraction, 1.0, 1e-9);
    EXPECT_EQ(log.best_instance("battery_status"), 1);
    std::remove(path.c_str());
}
