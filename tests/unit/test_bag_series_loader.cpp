// test_bag_series_loader.cpp — whole-bag loading of plotted fields.
//
//   * BagSeriesLoader decodes (topic, field) series from a real rosbag2 bag on
//     a worker thread: exact values, the requested topics only, time sources,
//     errors, cancellation without partial results.
//   * SubplotManager bag mode: a plot is filled once, nothing prunes or scrolls
//     it, no live subscription exists, a field added while the bag is open
//     requests only itself, and leaving the mode brings live data back.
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
#include <memory>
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

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include "bag_message_compat.hpp"
#include "bag_playhead.hpp"
#include "bag_series_loader.hpp"
#include "message_introspector.hpp"
#include "ros2_bridge.hpp"
#include "subplot_manager.hpp"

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
                   const MsgT&          message)
{
    rclcpp::Serialization<MsgT> serializer;
    rclcpp::SerializedMessage   serialized;
    serializer.serialize_message(&message, &serialized);
    const auto& raw = serialized.get_rcl_serialized_message();

    auto bag_msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
    bag_msg->topic_name = topic;
    bag_compat::set_bag_message_timestamp(*bag_msg, time_ns);
    bag_msg->serialized_data                  = std::make_shared<rcutils_uint8_array_t>();
    bag_msg->serialized_data->allocator       = rcutils_get_default_allocator();
    bag_msg->serialized_data->buffer_length   = raw.buffer_length;
    bag_msg->serialized_data->buffer_capacity = raw.buffer_length;
    bag_msg->serialized_data->buffer          = new uint8_t[raw.buffer_length];
    std::memcpy(bag_msg->serialized_data->buffer, raw.buffer, raw.buffer_length);
    writer.write(bag_msg);
}

// /a: Float64 data = 0.5 * i.  /p: PointStamped, point.x = i, point.y = 2 * i, header.stamp =
// record time + kStampShiftSec.  Both every 0.1 s, kCount messages each.
std::string write_test_bag(const std::string& name)
{
    const auto        ns = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string dir =
        (fs::temp_directory_path() / ("spectra_series_loader_" + name + "_" + std::to_string(ns)))
            .string();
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
        EXPECT_NEAR(results[1].x[i], results[0].x[i] + kStampShiftSec, 1e-6);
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

// ============================================================
// SubplotManager bag mode
// ============================================================

namespace
{

class BagModeTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        int    argc = 0;
        char** argv = nullptr;
        bridge_.init("test_bag_mode", "/test", argc, argv);
        // Not spinning: add_plot() creates no subscription, as in the other logic tests.
    }
    void TearDown() override { bridge_.shutdown(); }

    // x = 0.1 * i, y = i, for `count` samples.
    static void make_series(size_t count, std::vector<double>& x, std::vector<double>& y)
    {
        x.resize(count);
        y.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            x[i] = 0.1 * static_cast<double>(i);
            y[i] = static_cast<double>(i);
        }
    }

    Ros2Bridge          bridge_;
    MessageIntrospector intr_;
};

class BagModeLiveTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        int    argc = 0;
        char** argv = nullptr;
        bridge_.init("test_bag_mode_live", "/test", argc, argv);
        bridge_.start_spin();
    }
    void TearDown() override { bridge_.shutdown(); }

    Ros2Bridge          bridge_;
    MessageIntrospector intr_;
};

}   // namespace

TEST_F(BagModeTest, PlotIsFilledOnceAndNothingPrunesOrScrollsIt)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    mgr.set_bag_mode(true);

    std::vector<std::string> log;
    mgr.set_on_bag_series(
        [&log](int slot, const std::string& topic, const std::string& field, TimeSource)
        { log.push_back(std::to_string(slot) + topic + ":" + field); });

    const SubplotHandle h = mgr.add_plot(1, "/a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    ASSERT_EQ(log.size(), 1u);
    EXPECT_EQ(log[0], "1/a:data");

    // No live subscription and no scrolling window.
    EXPECT_TRUE(mgr.slot_entry_pub(1)->subscriber == nullptr);
    EXPECT_FALSE(h.axes->has_presented_buffer());

    // 200 s of data, ten times the prune buffer.
    std::vector<double> x;
    std::vector<double> y;
    make_series(2001, x, y);
    EXPECT_EQ(mgr.apply_bag_series("/a", "data", TimeSource::Receive, x, y), 1);
    EXPECT_EQ(h.series->point_count(), 2001u);
    EXPECT_FLOAT_EQ(h.series->x_data()[100], 10.0f);
    EXPECT_FLOAT_EQ(h.series->y_data()[100], 100.0f);

    // The clock moving (playback, a seek) and polling change nothing.
    mgr.set_now(150.0);
    mgr.poll();
    mgr.set_now(10.0);
    mgr.poll();
    EXPECT_EQ(h.series->point_count(), 2001u);
    EXPECT_FALSE(h.axes->has_presented_buffer());

    // A series for another field or another time source does not match.
    EXPECT_EQ(mgr.apply_bag_series("/a", "other", TimeSource::Receive, x, y), 0);
    EXPECT_EQ(mgr.apply_bag_series("/a", "data", TimeSource::HeaderStamp, x, y), 0);
}

TEST_F(BagModeTest, CustomAxesPlotIsFilledFromItsTwoFields)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/cmd_vel", "linear.x", "geometry_msgs/msg/Twist");
    ASSERT_TRUE(h.valid());
    std::string error;
    ASSERT_TRUE(mgr.configure_slot_axes(1, AxisMode::CustomAxes, "linear.x", "angular.z", &error))
        << error;

    mgr.set_bag_mode(true);
    const auto* se = mgr.slot_entry_pub(1);
    ASSERT_NE(se, nullptr);
    ASSERT_NE(se->series, nullptr);

    const std::vector<double> t      = {0.0, 0.1, 0.2};
    const std::vector<double> x_vals = {1.0, 2.0, 3.0};
    const std::vector<double> y_vals = {10.0, 20.0, 30.0};

    // One field alone is not a plot yet.
    EXPECT_EQ(mgr.apply_bag_series("/cmd_vel", "angular.z", TimeSource::Receive, t, y_vals), 0);
    EXPECT_EQ(se->series->point_count(), 0u);

    EXPECT_EQ(mgr.apply_bag_series("/cmd_vel", "linear.x", TimeSource::Receive, t, x_vals), 1);
    ASSERT_EQ(se->series->point_count(), 3u);
    EXPECT_FLOAT_EQ(se->series->x_data()[2], 3.0f);
    EXPECT_FLOAT_EQ(se->series->y_data()[2], 30.0f);

    // A field of another topic does not touch it.
    EXPECT_EQ(mgr.apply_bag_series("/other", "linear.x", TimeSource::Receive, t, x_vals), 0);
}

TEST_F(BagModeTest, ScaleAndOffsetStillApplyToTheLoadedSeries)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    mgr.set_bag_mode(true);
    const SubplotHandle h = mgr.add_plot(1, "/a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    std::vector<double> x;
    std::vector<double> y;
    make_series(20, x, y);
    ASSERT_EQ(mgr.apply_bag_series("/a", "data", TimeSource::Receive, x, y), 1);

    ASSERT_TRUE(mgr.set_series_scale_offset(1, 0, 2.0, 1.0));
    EXPECT_FLOAT_EQ(h.series->y_data()[7], 15.0f);   // 7 * 2 + 1

    // Loading again presents the raw values through the same setting.
    ASSERT_EQ(mgr.apply_bag_series("/a", "data", TimeSource::Receive, x, y), 1);
    EXPECT_FLOAT_EQ(h.series->y_data()[7], 15.0f);
    EXPECT_FLOAT_EQ(h.series->x_data()[7], 0.7f);
}

TEST_F(BagModeTest, AddingAFieldRequestsOnlyThatFieldAndATimeSourceChangeReloads)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    mgr.set_bag_mode(true);

    std::vector<std::string> log;
    mgr.set_on_bag_series(
        [&log](int, const std::string& topic, const std::string& field, TimeSource source)
        { log.push_back(topic + ":" + field + "@" + time_source_name(source)); });

    ASSERT_TRUE(mgr.add_plot(1, "/t", "linear.x", "geometry_msgs/msg/Twist").valid());
    ASSERT_EQ(log.size(), 1u);
    ASSERT_TRUE(mgr.add_plot(1, "/t", "linear.y", "geometry_msgs/msg/Twist").valid());
    ASSERT_EQ(log.size(), 2u);   // the first field was not requested again
    EXPECT_EQ(log[1], "/t:linear.y@receive");

    mgr.set_slot_time_source(1, TimeSource::HeaderStamp);
    ASSERT_EQ(log.size(), 4u);   // both series reload under the new source
    EXPECT_EQ(log[2], "/t:linear.x@header-stamp");
    EXPECT_EQ(log[3], "/t:linear.y@header-stamp");

    // Setting the same source again changes nothing.
    mgr.set_slot_time_source(1, TimeSource::HeaderStamp);
    EXPECT_EQ(log.size(), 4u);
}

TEST_F(BagModeTest, LeavingBagModeEmptiesThePlotAndBringsTheScrollingWindowBack)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    mgr.set_bag_mode(true);
    const SubplotHandle h = mgr.add_plot(1, "/a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    std::vector<double> x;
    std::vector<double> y;
    make_series(30, x, y);
    ASSERT_EQ(mgr.apply_bag_series("/a", "data", TimeSource::Receive, x, y), 1);
    ASSERT_EQ(h.series->point_count(), 30u);

    mgr.set_bag_mode(false);
    EXPECT_FALSE(mgr.bag_mode());
    EXPECT_EQ(h.series->point_count(), 0u);
    EXPECT_TRUE(h.axes->has_presented_buffer());
    EXPECT_EQ(mgr.apply_bag_series("/a", "data", TimeSource::Receive, x, y), 0);
}

TEST_F(BagModeLiveTest, ClosingTheBagReturnsThePlotToLiveData)
{
    SubplotManager      mgr(bridge_, intr_, 1, 1);
    const SubplotHandle h = mgr.add_plot(1, "/bagmode/live", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    ASSERT_TRUE(mgr.slot_entry_pub(1)->subscriber != nullptr);

    mgr.set_bag_mode(true);
    EXPECT_TRUE(mgr.slot_entry_pub(1)->subscriber == nullptr);   // live input is off

    mgr.set_bag_mode(false);
    ASSERT_TRUE(mgr.slot_entry_pub(1)->subscriber != nullptr);
    EXPECT_TRUE(mgr.slot_entry_pub(1)->subscriber->is_running());

    auto node = std::make_shared<rclcpp::Node>("bagmode_live_pub");
    auto pub  = node->create_publisher<std_msgs::msg::Float64>("/bagmode/live", 10);

    std_msgs::msg::Float64 msg;
    const auto             deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (h.series->point_count() == 0 && std::chrono::steady_clock::now() < deadline)
    {
        msg.data = 4.2;
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        mgr.poll();
    }
    EXPECT_GT(h.series->point_count(), 0u);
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
