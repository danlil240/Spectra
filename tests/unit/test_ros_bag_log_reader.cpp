// ROS 2 bags in the main app's Log Browser: the "ROS 2 bag (SQLite)" reader
// the ROS plugin registers.

#include <gtest/gtest.h>

#include <cmath>
#include <rclcpp/rclcpp.hpp>
#include <string>
#include <vector>

#include "float64_test_bag.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "plugin/ros_bag_log_reader.hpp"

using namespace spectra;
using namespace spectra::adapters::ros2;

namespace
{

const std::vector<double> kValues = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};

void expect_reads_float64_topic(logs::LogReader& reader)
{
    const auto& fields = reader.fields();
    ASSERT_EQ(fields.size(), 1u);
    EXPECT_EQ(fields[0].topic, "/b/x");
    EXPECT_EQ(fields[0].path, "data");
    EXPECT_EQ(fields[0].sample_count, 10u);

    logs::LogSeries series;
    ASSERT_TRUE(reader.read(0, series)) << reader.last_error();
    ASSERT_EQ(series.values.size(), 10u);
    ASSERT_EQ(series.time.size(), 10u);
    for (size_t i = 0; i < 10; ++i)
    {
        EXPECT_FLOAT_EQ(series.values[i], static_cast<float>(i));
        EXPECT_NEAR(series.time[i], 0.1 * static_cast<double>(i), 1e-6);
    }
}

}   // namespace

TEST(RosBagLogReader, ListsAndReadsAFloat64Topic)
{
    const auto bag = float64_test_bag::write("log_reader", "/b/x", kValues);
    ASSERT_FALSE(bag.storage.empty());

    RosBagLogReader file_reader;
    EXPECT_EQ(file_reader.format_name(), "ROS 2 bag");
    ASSERT_TRUE(file_reader.open(bag.storage)) << file_reader.last_error();
    expect_reads_float64_topic(file_reader);

    RosBagLogReader folder_reader;
    ASSERT_TRUE(folder_reader.open(bag.folder)) << folder_reader.last_error();
    expect_reads_float64_topic(folder_reader);
}

TEST(RosBagLogReader, MissingFileFails)
{
    RosBagLogReader reader;
    EXPECT_FALSE(reader.open("/nonexistent/spectra/bag.db3"));
    EXPECT_FALSE(reader.last_error().empty());
    EXPECT_TRUE(reader.fields().empty());
}

TEST(RosBagLogReader, RegistryPicksItForDb3)
{
    const auto bag = float64_test_bag::write("log_registry", "/b/x", kValues);
    ASSERT_FALSE(bag.storage.empty());

    logs::LogReaderRegistry registry;
    EXPECT_EQ(registry.detect(bag.storage), "");
    register_ros_bag_log_reader(registry);
    EXPECT_EQ(registry.detect(bag.storage), kRosBagLogFormat);
    std::string error;
    auto        reader = registry.open(bag.storage, &error);
    ASSERT_NE(reader, nullptr) << error;
    EXPECT_EQ(reader->fields().size(), 1u);

    EXPECT_TRUE(unregister_ros_bag_log_reader(registry));
    EXPECT_EQ(registry.detect(bag.storage), "");
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    rclcpp::init(argc, argv);
    const int rc = RUN_ALL_TESTS();
    rclcpp::shutdown();
    return rc;
}
