// Unit tests for headless bag CSV export (spectra-ros-analyze).

#ifdef SPECTRA_ROS2_BAG

    #include "tools/ros_bag_analyze.hpp"

    #include <cmath>
    #include <cstring>
    #include <filesystem>
    #include <fstream>
    #include <sstream>
    #include <string>

    #include <gtest/gtest.h>
    #include <rclcpp/serialization.hpp>
    #include <rclcpp/serialized_message.hpp>
    #include <rcutils/allocator.h>
    #include <rosbag2_cpp/writer.hpp>
    #include <rosbag2_storage/serialized_bag_message.hpp>
    #include <rosbag2_storage/storage_options.hpp>
    #include <rosbag2_storage/topic_metadata.hpp>
    #include <sensor_msgs/msg/imu.hpp>

    #include "bag_message_compat.hpp"

using namespace spectra::adapters::ros2;

namespace
{

std::string write_float64_bag(const std::filesystem::path& dir,
                              int                          n_msgs,
                              int64_t                      start_ns = 1'000'000'000'000LL)
{
    rosbag2_storage::StorageOptions opts;
    opts.uri        = dir.string();
    opts.storage_id = "sqlite3";

    rosbag2_cpp::Writer writer;
    writer.open(opts);

    rosbag2_storage::TopicMetadata meta;
    meta.name                 = "/qa/float";
    meta.type                 = "std_msgs/msg/Float64";
    meta.serialization_format = "cdr";
    writer.create_topic(meta);

    for (int i = 0; i < n_msgs; ++i)
    {
        const double  value = static_cast<double>(i);
        const int64_t t_ns  = start_ns + static_cast<int64_t>(i) * 100'000'000LL;

        std::vector<uint8_t> cdr(12, 0);
        cdr[0] = 0x00;
        cdr[1] = 0x01;
        std::memcpy(cdr.data() + 4, &value, sizeof(double));

        auto msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
        msg->topic_name = "/qa/float";
        bag_compat::set_bag_message_timestamp(*msg, t_ns);
        msg->serialized_data                  = std::make_shared<rcutils_uint8_array_t>();
        msg->serialized_data->allocator       = rcutils_get_default_allocator();
        msg->serialized_data->buffer_length   = cdr.size();
        msg->serialized_data->buffer_capacity = cdr.size();
        msg->serialized_data->buffer          = new uint8_t[cdr.size()];
        std::memcpy(msg->serialized_data->buffer, cdr.data(), cdr.size());
        writer.write(msg);
    }

    return dir.string();
}

// Imu bag: one message per frame_id length, with known angular velocity and
// linear acceleration.  The frame_id length shifts every later field in the
// serialized bytes, so a reader that assumes a fixed layout gets wrong numbers.
std::string write_imu_bag(const std::filesystem::path& dir, const std::vector<size_t>& id_lens)
{
    rosbag2_storage::StorageOptions opts;
    opts.uri        = dir.string();
    opts.storage_id = "sqlite3";

    rosbag2_cpp::Writer writer;
    writer.open(opts);

    rosbag2_storage::TopicMetadata meta;
    meta.name                 = "/qa/imu";
    meta.type                 = "sensor_msgs/msg/Imu";
    meta.serialization_format = "cdr";
    writer.create_topic(meta);

    rclcpp::Serialization<sensor_msgs::msg::Imu> serializer;
    for (size_t i = 0; i < id_lens.size(); ++i)
    {
        sensor_msgs::msg::Imu imu;
        imu.header.stamp.sec      = 5;
        imu.header.stamp.nanosec  = 7;
        imu.header.frame_id       = std::string(id_lens[i], 'f');
        imu.orientation.w         = 1.0;
        imu.angular_velocity.x    = 1.25 + static_cast<double>(i);
        imu.angular_velocity.y    = -2.5 - static_cast<double>(i);
        imu.angular_velocity.z    = 3.75 + static_cast<double>(i);
        imu.linear_acceleration.x = 9.5 + static_cast<double>(i);
        imu.linear_acceleration.y = -8.25 - static_cast<double>(i);
        imu.linear_acceleration.z = 0.125 + static_cast<double>(i);
        const int64_t t_ns        = 1'000'000'000'000LL + static_cast<int64_t>(i) * 100'000'000LL;

        rclcpp::SerializedMessage ser;
        serializer.serialize_message(&imu, &ser);
        const auto& rcl = ser.get_rcl_serialized_message();

        auto msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
        msg->topic_name = "/qa/imu";
        bag_compat::set_bag_message_timestamp(*msg, t_ns);
        msg->serialized_data                  = std::make_shared<rcutils_uint8_array_t>();
        msg->serialized_data->allocator       = rcutils_get_default_allocator();
        msg->serialized_data->buffer_length   = rcl.buffer_length;
        msg->serialized_data->buffer_capacity = rcl.buffer_length;
        msg->serialized_data->buffer          = new uint8_t[rcl.buffer_length];
        std::memcpy(msg->serialized_data->buffer, rcl.buffer, rcl.buffer_length);
        writer.write(msg);
    }
    return dir.string();
}

// CSV rows after the header, each as a list of numbers.
std::vector<std::vector<double>> read_csv_rows(const std::string& path)
{
    std::ifstream                    in(path);
    std::vector<std::vector<double>> rows;
    std::string                      line;
    std::getline(in, line);   // header
    while (std::getline(in, line))
    {
        std::vector<double> row;
        std::stringstream   ss(line);
        std::string         cell;
        while (std::getline(ss, cell, ','))
            row.push_back(cell.empty() ? std::nan("") : std::stod(cell));
        rows.push_back(std::move(row));
    }
    return rows;
}

size_t count_csv_lines(const std::string& path)
{
    std::ifstream in(path);
    size_t        lines = 0;
    std::string   line;
    while (std::getline(in, line))
        ++lines;
    return lines;
}

}   // namespace

TEST(RosBagAnalyze, ExportsFloat64Bag)
{
    const auto dir = std::filesystem::temp_directory_path() / "spectra_bag_analyze_test";
    std::filesystem::remove_all(dir);   // left by an earlier run
    constexpr int     kMsgs    = 8;
    const std::string bag_path = write_float64_bag(dir, kMsgs);
    ASSERT_FALSE(bag_path.empty());

    const auto csv_path =
        (std::filesystem::temp_directory_path() / "spectra_analyze_out.csv").string();

    BagAnalyzeConfig cfg;
    cfg.bag_path = bag_path;
    cfg.fields   = {"/qa/float:data"};   // std_msgs/Float64 field
    cfg.csv_path = csv_path;

    const auto result = analyze_bag_to_csv(cfg);
    ASSERT_TRUE(result) << result.error;
    EXPECT_EQ(result.row_count, static_cast<size_t>(kMsgs));
    EXPECT_EQ(count_csv_lines(csv_path), kMsgs + 1);   // header + rows
}

// The rows can be joined with other exports: their times are the recorded ones to the
// nanosecond, which a double cannot hold for today's dates.
TEST(RosBagAnalyze, RowsHaveTheRecordedTimes)
{
    const auto dir = std::filesystem::temp_directory_path() / "spectra_bag_analyze_times";
    std::filesystem::remove_all(dir);
    const auto csv_path =
        (std::filesystem::temp_directory_path() / "spectra_analyze_times.csv").string();

    BagAnalyzeConfig cfg;
    cfg.bag_path      = write_float64_bag(dir, 5, 1'766'600'000'123'456'789LL);
    cfg.fields        = {"/qa/float:data", "/qa/float:data"};
    cfg.csv_path      = csv_path;
    const auto result = analyze_bag_to_csv(cfg);
    ASSERT_TRUE(result) << result.error;

    std::ifstream in(csv_path);
    std::string   line;
    std::getline(in, line);
    for (const char* row : {"1766600000,123456789,0.000000000,0.000000000,0.000000000",
                            "1766600000,223456789,0.100000000,1.000000000,1.000000000",
                            "1766600000,323456789,0.200000000,2.000000000,2.000000000",
                            "1766600000,423456789,0.300000000,3.000000000,3.000000000",
                            "1766600000,523456789,0.400000000,4.000000000,4.000000000"})
    {
        ASSERT_TRUE(std::getline(in, line));
        EXPECT_EQ(line, row);
    }
}

TEST(RosBagAnalyze, AFullDiskIsAnError)
{
    if (!std::filesystem::exists("/dev/full"))
        GTEST_SKIP() << "no /dev/full";
    const auto dir = std::filesystem::temp_directory_path() / "spectra_bag_analyze_full";
    std::filesystem::remove_all(dir);

    BagAnalyzeConfig cfg;
    cfg.bag_path      = write_float64_bag(dir, 5);
    cfg.fields        = {"/qa/float:data"};
    cfg.csv_path      = "/dev/full";
    const auto result = analyze_bag_to_csv(cfg);
    EXPECT_FALSE(result);
    EXPECT_NE(result.error.find("/dev/full"), std::string::npos) << result.error;
}

TEST(RosBagAnalyze, StampedMessageFieldsMatchForEveryFrameIdLength)
{
    const auto dir = std::filesystem::temp_directory_path() / "spectra_bag_analyze_imu_test";
    std::filesystem::remove_all(dir);
    const std::vector<size_t> lens = {0, 1, 7, 40};
    const std::string         bag  = write_imu_bag(dir, lens);

    const auto csv_path =
        (std::filesystem::temp_directory_path() / "spectra_analyze_imu_out.csv").string();

    BagAnalyzeConfig cfg;
    cfg.bag_path = bag;
    cfg.fields   = {"/qa/imu:angular_velocity.x",
                    "/qa/imu:angular_velocity.y",
                    "/qa/imu:angular_velocity.z",
                    "/qa/imu:linear_acceleration.x",
                    "/qa/imu:linear_acceleration.y",
                    "/qa/imu:linear_acceleration.z"};
    cfg.csv_path = csv_path;

    const auto result = analyze_bag_to_csv(cfg);
    ASSERT_TRUE(result) << result.error;
    ASSERT_EQ(result.row_count, lens.size());

    // Columns: timestamp_sec, timestamp_nsec, bag_time_sec, then the six fields.
    const auto rows = read_csv_rows(csv_path);
    ASSERT_EQ(rows.size(), lens.size());
    for (size_t i = 0; i < lens.size(); ++i)
    {
        const double k = static_cast<double>(i);
        ASSERT_EQ(rows[i].size(), 9u) << "frame_id length " << lens[i];
        EXPECT_DOUBLE_EQ(rows[i][3], 1.25 + k) << "frame_id length " << lens[i];
        EXPECT_DOUBLE_EQ(rows[i][4], -2.5 - k) << "frame_id length " << lens[i];
        EXPECT_DOUBLE_EQ(rows[i][5], 3.75 + k) << "frame_id length " << lens[i];
        EXPECT_DOUBLE_EQ(rows[i][6], 9.5 + k) << "frame_id length " << lens[i];
        EXPECT_DOUBLE_EQ(rows[i][7], -8.25 - k) << "frame_id length " << lens[i];
        EXPECT_DOUBLE_EQ(rows[i][8], 0.125 + k) << "frame_id length " << lens[i];
    }
}

TEST(RosBagAnalyze, BooleanSequenceFieldIsRefused)
{
    const auto dir = std::filesystem::temp_directory_path() / "spectra_bag_analyze_bool_seq";
    std::filesystem::remove_all(dir);
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = dir.string();
        opts.storage_id = "sqlite3";

        rosbag2_cpp::Writer writer;
        writer.open(opts);

        rosbag2_storage::TopicMetadata meta;
        meta.name                 = "/qa/param";
        meta.type                 = "rcl_interfaces/msg/ParameterValue";
        meta.serialization_format = "cdr";
        writer.create_topic(meta);
    }

    BagAnalyzeConfig cfg;
    cfg.bag_path = dir.string();
    cfg.fields   = {"/qa/param:bool_array_value"};
    cfg.csv_path =
        (std::filesystem::temp_directory_path() / "spectra_analyze_bool_seq.csv").string();

    const auto result = analyze_bag_to_csv(cfg);
    EXPECT_FALSE(result);
    EXPECT_NE(result.error.find("boolean sequence"), std::string::npos) << result.error;
}

TEST(RosBagAnalyze, MissingBagFails)
{
    BagAnalyzeConfig cfg;
    cfg.bag_path = "/nonexistent/bag.db3";
    cfg.fields   = {"/t:x"};
    cfg.csv_path = "/tmp/should_not_matter.csv";

    const auto result = analyze_bag_to_csv(cfg);
    EXPECT_FALSE(result);
    EXPECT_FALSE(result.error.empty());
}

#endif   // SPECTRA_ROS2_BAG
