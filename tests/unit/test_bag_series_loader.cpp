// test_bag_series_loader.cpp — whole-bag loading of plotted fields.
//
//   * BagSeriesLoader decodes (topic, field) series from a real rosbag2 bag on
//     a worker thread: exact values, the requested topics only, time sources,
//     errors, cancellation without partial results.
//   * The playhead mapping and hit test are pure functions.
//
// Tests wait on the loader through wait_idle() and cancel it from the read
// hook at a fixed message; none of them depends on timing, except the one that
// waits for a published message on a live topic.

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <geometry_msgs/msg/point_stamped.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <rosbag2_cpp/writer.hpp>
#include <rosbag2_storage/serialized_bag_message.hpp>
#include <rosbag2_storage/storage_options.hpp>
#include <rosbag2_storage/topic_metadata.hpp>
#include <std_msgs/msg/float64.hpp>
#include <std_msgs/msg/float64_multi_array.hpp>

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include "bag_message_compat.hpp"
#include "bag_playhead.hpp"
#include "bag_series_loader.hpp"
#include "message_introspector.hpp"
#include "ros2_bridge.hpp"

using namespace spectra::adapters::ros2;

namespace fs = std::filesystem;

namespace
{

constexpr int64_t kStartNs       = 1000LL * 1000000000LL;
constexpr int64_t kStepNs        = 100000000LL;   // 0.1 s
constexpr size_t  kCount         = 50;
constexpr double  kStampShiftSec = 5.0;   // /p carries header stamps this far ahead

template <typename MsgT>
void write_message(rosbag2_cpp::Writer& writer,
                   const std::string&   topic,
                   int64_t              time_ns,
                   const MsgT&          message,
                   size_t               shorten = 1)   // 2 = write half of its bytes
{
    rclcpp::Serialization<MsgT> serializer;
    rclcpp::SerializedMessage   serialized;
    serializer.serialize_message(&message, &serialized);
    const auto&  raw    = serialized.get_rcl_serialized_message();
    const size_t length = raw.buffer_length / shorten;

    auto bag_msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
    bag_msg->topic_name = topic;
    bag_compat::set_bag_message_timestamp(*bag_msg, time_ns);
    bag_msg->serialized_data                  = std::make_shared<rcutils_uint8_array_t>();
    bag_msg->serialized_data->allocator       = rcutils_get_default_allocator();
    bag_msg->serialized_data->buffer_length   = length;
    bag_msg->serialized_data->buffer_capacity = length;
    bag_msg->serialized_data->buffer          = new uint8_t[length];
    std::memcpy(bag_msg->serialized_data->buffer, raw.buffer, length);
    writer.write(bag_msg);
}

// A folder for a bag under the temp directory.
std::string new_bag_dir(const std::string& name)
{
    const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    return (fs::temp_directory_path()
            / ("spectra_series_loader_" + name + "_" + std::to_string(ns)))
        .string();
}

// /a: Float64 data = 0.5 * i.  /p: PointStamped, point.x = i, point.y = 2 * i, header.stamp =
// record time + kStampShiftSec.  Both every 0.1 s, kCount messages each.
std::string write_test_bag(const std::string& name)
{
    const std::string dir = new_bag_dir(name);
    try
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = dir;
        opts.storage_id = "sqlite3";
        rosbag2_cpp::Writer writer;
        writer.open(opts);

        rosbag2_storage::TopicMetadata meta;
        meta.serialization_format = "cdr";
        meta.name                 = "/a";
        meta.type                 = "std_msgs/msg/Float64";
        writer.create_topic(meta);
        meta.name = "/p";
        meta.type = "geometry_msgs/msg/PointStamped";
        writer.create_topic(meta);

        for (size_t i = 0; i < kCount; ++i)
        {
            const int64_t t_ns = kStartNs + static_cast<int64_t>(i) * kStepNs;

            std_msgs::msg::Float64 a;
            a.data = 0.5 * static_cast<double>(i);
            write_message(writer, "/a", t_ns, a);

            const int64_t                    stamp_ns = t_ns + 5000000000LL;
            geometry_msgs::msg::PointStamped p;
            p.header.frame_id      = "map";
            p.header.stamp.sec     = static_cast<int32_t>(stamp_ns / 1000000000LL);
            p.header.stamp.nanosec = static_cast<uint32_t>(stamp_ns % 1000000000LL);
            p.point.x              = static_cast<double>(i);
            p.point.y              = 2.0 * static_cast<double>(i);
            write_message(writer, "/p", t_ns, p);
        }
    }
    catch (...)
    {
        return {};
    }
    return dir;
}

class RclcppEnvironment : public ::testing::Environment
{
   public:
    void SetUp() override
    {
        if (!rclcpp::ok())
        {
            int    argc = 0;
            char** argv = nullptr;
            rclcpp::init(argc, argv);
        }
    }
    void TearDown() override
    {
        if (rclcpp::ok())
            rclcpp::shutdown();
    }
};

class BagSeriesLoaderTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        bag_dir_ = write_test_bag("loader");
        ASSERT_FALSE(bag_dir_.empty());
    }

    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(bag_dir_, ec);
    }

    std::string         bag_dir_;
    MessageIntrospector intr_;
};

}   // namespace

// ============================================================
// BagSeriesLoader
// ============================================================

TEST_F(BagSeriesLoaderTest, UndecodableMessageIsSkippedAndCounted)
{
    // /p with a frame_id of varying length in front of the values; one message
    // is cut in half.
    constexpr int     kMessages  = 8;
    constexpr int     kTruncated = 2;
    const std::string dir        = bag_dir_ + "_truncated";
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = dir;
        opts.storage_id = "sqlite3";
        rosbag2_cpp::Writer writer;
        writer.open(opts);

        rosbag2_storage::TopicMetadata meta;
        meta.serialization_format = "cdr";
        meta.name                 = "/p";
        meta.type                 = "geometry_msgs/msg/PointStamped";
        writer.create_topic(meta);
        for (int i = 0; i < kMessages; ++i)
        {
            geometry_msgs::msg::PointStamped p;
            p.header.frame_id = std::string(static_cast<size_t>((i * 3) % 11), 'f');
            p.point.x         = 10.0 + i;
            write_message(writer, "/p", kStartNs + i * kStepNs, p, i == kTruncated ? 2 : 1);
        }
    }

    BagSeriesLoader loader(intr_);
    loader.request(dir, {{"/p", "point.x", TimeSource::Receive}});
    loader.wait_idle();
    const auto      results = loader.take_results();
    std::error_code ec;
    fs::remove_all(dir, ec);

    ASSERT_EQ(results.size(), 1u);
    ASSERT_TRUE(results[0].ok()) << results[0].error;
    EXPECT_EQ(loader.decode_failures(), 1u);
    EXPECT_EQ(results[0].warning, "1 of 8 messages of /p could not be decoded");
    std::vector<double> want;
    for (int i = 0; i < kMessages; ++i)
        if (i != kTruncated)
            want.push_back(10.0 + i);
    EXPECT_EQ(std::vector<double>(results[0].y.begin(), results[0].y.end()), want);
}

// Bytes that are no Float64, as after a change of the message type.
TEST_F(BagSeriesLoaderTest, ATopicThatCannotBeDecodedAtAllIsAnError)
{
    const std::string dir = new_bag_dir("other_type");
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = dir;
        opts.storage_id = "sqlite3";
        rosbag2_cpp::Writer writer;
        writer.open(opts);

        rosbag2_storage::TopicMetadata meta;
        meta.serialization_format = "cdr";
        meta.name                 = "/b";
        meta.type                 = "std_msgs/msg/Float64";
        writer.create_topic(meta);
        for (int i = 0; i < 4; ++i)
            write_message(writer, "/b", kStartNs + i * kStepNs, std_msgs::msg::Float64(), 2);
    }
    BagSeriesLoader loader(intr_);
    loader.request(dir, {{"/b", "data", TimeSource::Receive}});
    loader.wait_idle();
    const auto      results = loader.take_results();
    std::error_code ec;
    fs::remove_all(dir, ec);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].error,
              "its messages do not fit the installed definition of std_msgs/msg/Float64");
}

// A bag that lost messages: metadata.yaml still counts them.
TEST_F(BagSeriesLoaderTest, MessagesThatAreMissingInTheFileAreReported)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    loader.wait_idle();
    auto results = loader.take_results();
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].warning, "");

    const fs::path    metadata = fs::path(bag_dir_) / "metadata.yaml";
    std::stringstream text;
    text << std::ifstream(metadata).rdbuf();
    const std::string count = "message_count: " + std::to_string(kCount) + "\n";
    ASSERT_NE(text.str().find(count), std::string::npos) << text.str();
    const std::string more =
        std::regex_replace(text.str(), std::regex(count), "message_count: 5000\n");
    std::ofstream(metadata) << more;
    loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    loader.wait_idle();
    results = loader.take_results();
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].y.size(), kCount);
    EXPECT_EQ(results[0].warning,
              "Only " + std::to_string(kCount)
                  + " of 5000 messages of /a could be read: the bag is damaged");
}

// NaN is a sensor that was invalid: one is kept for each run, and the plot breaks there.
// An element that a message does not have is no sample at all.
TEST_F(BagSeriesLoaderTest, NanIsKeptAndAMissingElementIsNot)
{
    const std::string dir = new_bag_dir("nan");
    {
        rosbag2_storage::StorageOptions opts;
        opts.uri        = dir;
        opts.storage_id = "sqlite3";
        rosbag2_cpp::Writer writer;
        writer.open(opts);
        rosbag2_storage::TopicMetadata meta;
        meta.serialization_format = "cdr";
        meta.name                 = "/array";
        meta.type                 = "std_msgs/msg/Float64MultiArray";
        writer.create_topic(meta);
        const double nan = std::numeric_limits<double>::quiet_NaN();
        int64_t      t   = kStartNs;
        for (const std::vector<double>& data : std::vector<std::vector<double>>{{0, nan},
                                                                                {0, 1},
                                                                                {0},
                                                                                {0, 2},
                                                                                {0, nan},
                                                                                {0, nan},
                                                                                {0},
                                                                                {0, 3}})
        {
            std_msgs::msg::Float64MultiArray message;
            message.data = data;
            write_message(writer, "/array", t += kStepNs, message);
        }
    }
    BagSeriesLoader loader(intr_);
    loader.request(dir, {{"/array", "data[1]", TimeSource::Receive}});
    loader.wait_idle();
    const auto      results = loader.take_results();
    std::error_code ec;
    fs::remove_all(dir, ec);

    ASSERT_EQ(results.size(), 1u);
    ASSERT_TRUE(results[0].ok()) << results[0].error;
    ASSERT_EQ(results[0].y.size(), 4u);
    EXPECT_EQ(results[0].y[0], 1.0);
    EXPECT_EQ(results[0].y[1], 2.0);
    EXPECT_TRUE(std::isnan(results[0].y[2]));
    EXPECT_NEAR(results[0].x[2], 0.4, 1e-9);
    EXPECT_EQ(results[0].y[3], 3.0);
}

TEST_F(BagSeriesLoaderTest, DecodesTheFullSeriesOfTwoTopicsWithExactValues)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_,
                   {{"/a", "data", TimeSource::Receive}, {"/p", "point.y", TimeSource::Receive}});
    loader.wait_idle();

    const auto results = loader.take_results();
    ASSERT_EQ(results.size(), 2u);

    for (const auto& res : results)
    {
        ASSERT_TRUE(res.ok()) << res.error;
        ASSERT_EQ(res.x.size(), kCount);
        ASSERT_EQ(res.y.size(), kCount);
        for (size_t i = 0; i < kCount; ++i)
            EXPECT_NEAR(res.x[i], 0.1 * static_cast<double>(i), 1e-9);
    }
    for (size_t i = 0; i < kCount; ++i)
    {
        EXPECT_DOUBLE_EQ(results[0].y[i], 0.5 * static_cast<double>(i));
        EXPECT_DOUBLE_EQ(results[1].y[i], 2.0 * static_cast<double>(i));
    }
    EXPECT_EQ(loader.messages_read(), 2 * kCount);
    EXPECT_EQ(loader.decode_failures(), 0u);
    EXPECT_FALSE(loader.busy());
    EXPECT_TRUE(loader.take_results().empty());   // each result is delivered once
}

TEST_F(BagSeriesLoaderTest, ReadsOnlyTheRequestedTopics)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_, {{"/p", "point.x", TimeSource::Receive}});
    loader.wait_idle();

    ASSERT_EQ(loader.take_results().size(), 1u);
    EXPECT_EQ(loader.messages_read(), kCount);   // /a was not read
}

TEST_F(BagSeriesLoaderTest, HeaderStampTimeSourcePlacesSamplesByTheirStamp)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_,
                   {{"/p", "point.x", TimeSource::Receive},
                    {"/p", "point.x", TimeSource::HeaderStamp},
                    {"/a", "data", TimeSource::HeaderStamp}});
    loader.wait_idle();

    const auto results = loader.take_results();
    ASSERT_EQ(results.size(), 3u);
    ASSERT_TRUE(results[0].ok() && results[1].ok() && results[2].ok());
    ASSERT_EQ(results[1].x.size(), kCount);
    for (size_t i = 0; i < kCount; ++i)
    {
        EXPECT_NEAR(results[1].x[i], results[0].x[i] + kStampShiftSec, 1e-9);
        // Float64 has no header: the receive time stands in.
        EXPECT_NEAR(results[2].x[i], 0.1 * static_cast<double>(i), 1e-9);
    }
}

TEST_F(BagSeriesLoaderTest, UnknownTopicsAndFieldsReportAnErrorAndTheRestStillLoads)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_,
                   {{"/missing", "data", TimeSource::Receive},
                    {"/a", "no_such_field", TimeSource::Receive},
                    {"/a", "data", TimeSource::Receive}});
    loader.wait_idle();

    const auto results = loader.take_results();
    ASSERT_EQ(results.size(), 3u);
    EXPECT_FALSE(results[0].ok());
    EXPECT_TRUE(results[0].x.empty());
    EXPECT_FALSE(results[1].ok());
    EXPECT_TRUE(results[2].ok());
    EXPECT_EQ(results[2].x.size(), kCount);
}

TEST_F(BagSeriesLoaderTest, CancelMidwayDeliversNothingAndTheLoaderIsReusable)
{
    BagSeriesLoader loader(intr_);
    loader.set_read_hook(
        [&loader](uint64_t read)
        {
            if (read == 10)
                loader.request_cancel();
        });
    loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    loader.wait_idle();

    // The loop stopped at the message that cancelled it, and nothing was published.
    EXPECT_EQ(loader.messages_read(), 10u);
    EXPECT_TRUE(loader.take_results().empty());

    // A new request starts a clean job and returns the whole series.
    loader.set_read_hook({});
    loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    loader.wait_idle();
    const auto results = loader.take_results();
    ASSERT_EQ(results.size(), 1u);
    EXPECT_TRUE(results[0].ok());
    EXPECT_EQ(results[0].x.size(), kCount);
}

TEST_F(BagSeriesLoaderTest, CancelDropsQueuedJobsAndUntakenResults)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    loader.wait_idle();   // the result is ready but not taken

    loader.cancel();
    EXPECT_FALSE(loader.busy());
    EXPECT_TRUE(loader.take_results().empty());
}

TEST_F(BagSeriesLoaderTest, DuplicatesAreDroppedAndJobsRunInOrder)
{
    BagSeriesLoader loader(intr_);
    loader.request(bag_dir_,
                   {{"/a", "data", TimeSource::Receive},
                    {"/a", "data", TimeSource::Receive},
                    {"", "data", TimeSource::Receive}});
    loader.request(bag_dir_, {{"/p", "point.x", TimeSource::Receive}});
    loader.wait_idle();

    const auto results = loader.take_results();
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].request.topic, "/a");
    EXPECT_EQ(results[1].request.topic, "/p");

    const auto log = loader.request_log();
    ASSERT_EQ(log.size(), 2u);
    EXPECT_EQ(log[0].field_path, "data");
    EXPECT_EQ(log[1].field_path, "point.x");
}

// Eight plots of one bag are one more pass over it, not eight.
TEST_F(BagSeriesLoaderTest, WhatWaitsForTheSameBagIsReadInOnePass)
{
    BagSeriesLoader    loader(intr_);
    std::promise<void> queued;
    auto               ready = queued.get_future().share();
    loader.set_read_hook([ready](uint64_t) { ready.wait(); });
    loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    while (loader.messages_read() == 0)
        std::this_thread::yield();
    for (int i = 0; i < 4; ++i)
        loader.request(bag_dir_, {{"/a", "data", TimeSource::Receive}});
    loader.request(bag_dir_, {{"/a", "data", TimeSource::HeaderStamp}});
    queued.set_value();
    loader.wait_idle();

    EXPECT_EQ(loader.messages_read(), 2 * kCount);
    EXPECT_EQ(loader.take_results().size(), 3u);
}

// ============================================================
// Playhead mapping and hit test
// ============================================================

TEST(BagPlayhead, MapsBagTimeToPixelsAndBack)
{
    const PlotXAxis axis{100.0, 400.0, 0.0, 10.0};   // 100 px .. 500 px shows 0 s .. 10 s

    EXPECT_DOUBLE_EQ(playhead_pixel_x(axis, 5.0), 300.0);
    EXPECT_DOUBLE_EQ(pixel_to_bag_time(axis, 300.0, 10.0), 5.0);

    // Zoomed in on 6 s .. 8 s.
    const PlotXAxis zoomed{100.0, 400.0, 6.0, 8.0};
    EXPECT_DOUBLE_EQ(playhead_pixel_x(zoomed, 7.0), 300.0);
    EXPECT_DOUBLE_EQ(pixel_to_bag_time(zoomed, 500.0, 10.0), 8.0);

    // A click outside the bag clamps to its ends.
    EXPECT_DOUBLE_EQ(pixel_to_bag_time(axis, 0.0, 10.0), 0.0);
    EXPECT_DOUBLE_EQ(pixel_to_bag_time(axis, 900.0, 10.0), 10.0);

    const PlotXAxis invalid{};
    EXPECT_TRUE(std::isnan(playhead_pixel_x(invalid, 1.0)));
    EXPECT_TRUE(std::isnan(pixel_to_bag_time(invalid, 10.0, 10.0)));
}

TEST(BagPlayhead, ClickAtPlotXSeeksToThatTimeOnEveryPlot)
{
    // Two plots with different visible ranges: the pixel of time t maps back to t.
    const PlotXAxis plots[] = {{60.0, 800.0, 0.0, 20.0}, {60.0, 800.0, 3.0, 5.0}};
    for (const PlotXAxis& axis : plots)
    {
        for (const double t : {3.0, 3.5, 4.25, 5.0})
            EXPECT_NEAR(pixel_to_bag_time(axis, playhead_pixel_x(axis, t), 20.0), t, 1e-9);
    }
}

TEST(BagPlayhead, HitTestGrabsOnlyWithinAFewPixelsOfAVisibleLine)
{
    const PlotXAxis axis{100.0, 400.0, 0.0, 10.0};

    EXPECT_TRUE(playhead_hit(axis, 5.0, 300.0));
    EXPECT_TRUE(playhead_hit(axis, 5.0, 300.0 + PLAYHEAD_GRAB_PX));
    EXPECT_FALSE(playhead_hit(axis, 5.0, 300.0 + PLAYHEAD_GRAB_PX + 1.0));
    EXPECT_FALSE(playhead_hit(axis, 5.0, 100.0));

    // A line scrolled out of view cannot be grabbed, wherever the mouse is.
    const PlotXAxis zoomed{100.0, 400.0, 6.0, 8.0};
    EXPECT_FALSE(playhead_hit(zoomed, 5.0, playhead_pixel_x(zoomed, 5.0)));
    EXPECT_FALSE(playhead_hit(PlotXAxis{}, 5.0, 0.0));
}

TEST(BagPlayhead, KeyboardStepIsOnePercentOfTheVisibleSpan)
{
    EXPECT_DOUBLE_EQ(playhead_key_step(PlotXAxis{0.0, 100.0, 0.0, 10.0}, 99.0), 0.1);
    EXPECT_DOUBLE_EQ(playhead_key_step(PlotXAxis{0.0, 100.0, 6.0, 8.0}, 99.0), 0.02);
    // Without a usable plot the whole bag duration is the span.
    EXPECT_DOUBLE_EQ(playhead_key_step(PlotXAxis{}, 50.0), 0.5);
    // Never smaller than the minimum.
    EXPECT_DOUBLE_EQ(playhead_key_step(PlotXAxis{0.0, 100.0, 0.0, 0.01}, 1.0, 0.001), 0.001);
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment());
    return RUN_ALL_TESTS();
}
