// test_subplot_manager.cpp — Unit tests for SubplotManager (C4).
//
// SubplotManager depends on Ros2Bridge + MessageIntrospector + AxisLinkManager.
// Tests that exercise subscription / ring-buffer / live data require a running
// ROS2 environment and use the RclcppEnvironment + fixture pattern from the
// Phase A test suite.
//
// Tests that exercise pure logic (grid math, scroll, memory, cursor) do NOT
// need a ROS2 node and are constructed with a bridge that is in the
// Initialized (but not Spinning) state — add_plot() will skip subscription
// creation gracefully.

#include <atomic>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <geometry_msgs/msg/twist.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <std_msgs/msg/float64.hpp>

#include "ros2_bridge.hpp"
#include "message_introspector.hpp"
#include "subplot_manager.hpp"
#include "ui/data/axis_link.hpp"

using namespace spectra::adapters::ros2;

// ============================================================
// Shared ROS2 environment (rclcpp::init / rclcpp::shutdown)
// ============================================================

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

// ============================================================
// Fixture — bridge initialized, NOT spinning (no ROS2 node needed for
// logic-only tests).
// ============================================================

class SubplotManagerTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        int    argc = 0;
        char** argv = nullptr;
        bridge_.init("test_subplot_mgr", "/test", argc, argv);
        // Do NOT call start_spin() — keeps tests fast and headless.
    }
    void TearDown() override { bridge_.shutdown(); }

    Ros2Bridge          bridge_;
    MessageIntrospector intr_;
};

// ============================================================
// Fixture — bridge spinning (needed for subscription tests).
// ============================================================

class SubplotManagerLiveTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        int    argc = 0;
        char** argv = nullptr;
        bridge_.init("test_subplot_mgr_live", "/test", argc, argv);
        bridge_.start_spin();
    }
    void TearDown() override { bridge_.shutdown(); }

    // Spin a publisher node until predicate returns true or deadline expires.
    template <typename Pred>
    bool spin_until(rclcpp::Node::SharedPtr   node,
                    Pred                      pred,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(3000))
    {
        rclcpp::executors::SingleThreadedExecutor ex;
        ex.add_node(node);
        auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline)
        {
            ex.spin_once(std::chrono::milliseconds(10));
            if (pred())
                return true;
        }
        return false;
    }

    Ros2Bridge          bridge_;
    MessageIntrospector intr_;
};

// ============================================================
// Suite: Construction
// ============================================================

TEST_F(SubplotManagerTest, DefaultConstruction_1x1)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    EXPECT_EQ(mgr.rows(), 1);
    EXPECT_EQ(mgr.cols(), 1);
    EXPECT_EQ(mgr.capacity(), 1);
}

TEST_F(SubplotManagerTest, Construction_3x1)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    EXPECT_EQ(mgr.rows(), 3);
    EXPECT_EQ(mgr.cols(), 1);
    EXPECT_EQ(mgr.capacity(), 3);
}

TEST_F(SubplotManagerTest, Construction_2x2)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    EXPECT_EQ(mgr.rows(), 2);
    EXPECT_EQ(mgr.cols(), 2);
    EXPECT_EQ(mgr.capacity(), 4);
}

TEST_F(SubplotManagerTest, ConstructionClampsZeroRows)
{
    SubplotManager mgr(bridge_, intr_, 0, 2);
    EXPECT_EQ(mgr.rows(), 1);   // clamped to 1
    EXPECT_EQ(mgr.cols(), 2);
    EXPECT_EQ(mgr.capacity(), 2);
}

TEST_F(SubplotManagerTest, ConstructionClampsZeroCols)
{
    SubplotManager mgr(bridge_, intr_, 2, 0);
    EXPECT_EQ(mgr.rows(), 2);
    EXPECT_EQ(mgr.cols(), 1);   // clamped to 1
    EXPECT_EQ(mgr.capacity(), 2);
}

TEST_F(SubplotManagerTest, FigureCreatedWithCorrectGridSize)
{
    SubplotManager mgr(bridge_, intr_, 3, 2);
    EXPECT_EQ(mgr.figure().grid_rows(), 3);
    EXPECT_EQ(mgr.figure().grid_cols(), 2);
}

TEST_F(SubplotManagerTest, InitialActiveCountIsZero)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    EXPECT_EQ(mgr.active_count(), 0);
}

TEST_F(SubplotManagerTest, AxesPreCreatedForAllSlots)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    // All 4 axes exist in the figure.
    EXPECT_EQ(mgr.figure().axes().size(), 4u);
}

TEST_F(SubplotManagerTest, ExternalFigureDestroyedBeforeManager_NoUseAfterFree)
{
    auto external_fig = std::make_unique<spectra::Figure>();
    auto mgr          = std::make_unique<SubplotManager>(bridge_, intr_, 1, 1, external_fig.get());

    // bridge_ is initialized but not spinning; add_plot still creates slot series.
    auto h = mgr->add_plot(1, "/shutdown_test", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    ASSERT_NE(h.series, nullptr);

    // Reproduce spectra-ros shutdown ordering:
    // 1) Window manager detaches live subscriptions, then destroys figure
    // 2) SubplotManager is destroyed later
    mgr->detach_external_figure();
    external_fig.reset();

    // Regression: this used to crash under ASAN in ~SubplotManager().
    EXPECT_NO_THROW(mgr.reset());
}

// ============================================================
// Suite: index_of
// ============================================================

TEST_F(SubplotManagerTest, IndexOf_ValidCells)
{
    SubplotManager mgr(bridge_, intr_, 3, 2);
    // 3 rows × 2 cols → slot(row,col):
    // (1,1)=1, (1,2)=2, (2,1)=3, (2,2)=4, (3,1)=5, (3,2)=6
    EXPECT_EQ(mgr.index_of(1, 1), 1);
    EXPECT_EQ(mgr.index_of(1, 2), 2);
    EXPECT_EQ(mgr.index_of(2, 1), 3);
    EXPECT_EQ(mgr.index_of(2, 2), 4);
    EXPECT_EQ(mgr.index_of(3, 1), 5);
    EXPECT_EQ(mgr.index_of(3, 2), 6);
}

TEST_F(SubplotManagerTest, IndexOf_OutOfRange)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    EXPECT_EQ(mgr.index_of(0, 1), -1);
    EXPECT_EQ(mgr.index_of(1, 0), -1);
    EXPECT_EQ(mgr.index_of(3, 1), -1);
    EXPECT_EQ(mgr.index_of(1, 3), -1);
    EXPECT_EQ(mgr.index_of(-1, 1), -1);
}

TEST_F(SubplotManagerTest, IndexOf_1x1)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    EXPECT_EQ(mgr.index_of(1, 1), 1);
    EXPECT_EQ(mgr.index_of(2, 1), -1);
}

// ============================================================
// Suite: add_plot (logic only — no subscription created)
// ============================================================

TEST_F(SubplotManagerTest, AddPlot_InvalidSlotZero)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(0, "/topic", "data", "std_msgs/msg/Float64");
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, AddPlot_InvalidSlotTooLarge)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(3, "/topic", "data", "std_msgs/msg/Float64");
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, AddPlot_EmptyTopic)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(1, "", "data", "std_msgs/msg/Float64");
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, AddPlot_EmptyField)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(1, "/topic", "", "std_msgs/msg/Float64");
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, AddPlot_BridgeNotSpinning_TypeProvided)
{
    // When bridge is not spinning, add_plot skips subscription creation
    // but still needs a valid type to proceed; since the bridge is not ok()
    // (no executor), add_field will fail — returns bad handle.
    // Accept either bad or good handle — the key check is no crash.
    SubplotManager mgr(bridge_, intr_, 2, 1);
    // bridge_ is initialized but not spinning → bridge_.is_ok() == false.
    auto h = mgr.add_plot(1, "/topic", "data", "std_msgs/msg/Float64");
    // No crash is the requirement; handle validity depends on is_ok().
    (void)h;
    SUCCEED();
}

TEST_F(SubplotManagerTest, AddPlot_RowColOverload_ValidCell)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    // (row=2, col=1) = slot 3
    auto h = mgr.add_plot(2, 1, "/topic", "data", "std_msgs/msg/Float64");
    // No crash; handle may be invalid (no spinning bridge), but no segfault.
    (void)h;
    SUCCEED();
}

TEST_F(SubplotManagerTest, SlotTimeSource_DefaultsToReceiveAndIgnoresInvalidSlots)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_EQ(mgr.slot_time_source(1), TimeSource::Receive);
    EXPECT_EQ(mgr.slot_time_source(2), TimeSource::Receive);

    mgr.set_slot_time_source(2, TimeSource::Auto);
    EXPECT_EQ(mgr.slot_time_source(2), TimeSource::Auto);
    EXPECT_EQ(mgr.slot_time_source(1), TimeSource::Receive);

    mgr.set_slot_time_source(0, TimeSource::HeaderStamp);
    mgr.set_slot_time_source(3, TimeSource::HeaderStamp);
    EXPECT_EQ(mgr.slot_time_source(0), TimeSource::Receive);
    EXPECT_EQ(mgr.slot_time_source(3), TimeSource::Receive);

    // No subscription and not HeaderStamp: no skew to report.
    EXPECT_DOUBLE_EQ(mgr.slot_stamp_skew_s(2), 0.0);
}

TEST_F(SubplotManagerTest, AddPlot_RowColOverload_InvalidCell)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    auto           h = mgr.add_plot(3, 1, "/topic", "data", "std_msgs/msg/Float64");
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, PrimarySlotDefaultsToTimeSeriesAxisMode)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/axis_default", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    const auto* se = mgr.slot_entry_pub(1);
    ASSERT_NE(se, nullptr);
    EXPECT_EQ(se->axis_mode, AxisMode::TimeSeries);
    EXPECT_EQ(se->x_field_path, AXIS_SOURCE_TIME);
    EXPECT_EQ(se->y_field_path, "data");
}

TEST_F(SubplotManagerTest, ConfigureSlotAxesCustomTimeUpdatesLabelsAndDisablesFollow)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/axis_time", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    std::string error;
    ASSERT_TRUE(mgr.configure_slot_axes(1, AxisMode::CustomAxes, AXIS_SOURCE_TIME, "data", &error))
        << error;

    const auto* se = mgr.slot_entry_pub(1);
    ASSERT_NE(se, nullptr);
    EXPECT_EQ(se->axis_mode, AxisMode::CustomAxes);
    EXPECT_EQ(h.axes->xlabel(), "time (s)");
    EXPECT_EQ(h.axes->ylabel(), "data");
    EXPECT_EQ(h.series->label(), "/axis_time: data vs time (s)");
    EXPECT_FALSE(h.axes->has_presented_buffer());
    EXPECT_FALSE(h.axes->is_presented_buffer_following());
}

TEST_F(SubplotManagerTest, ConfigureSlotAxesCustomFieldUpdatesLabels)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/cmd_vel", "linear.x", "geometry_msgs/msg/Twist");
    ASSERT_TRUE(h.valid());

    std::string error;
    ASSERT_TRUE(mgr.configure_slot_axes(1, AxisMode::CustomAxes, "linear.x", "angular.z", &error))
        << error;

    const auto* se = mgr.slot_entry_pub(1);
    ASSERT_NE(se, nullptr);
    EXPECT_EQ(se->axis_mode, AxisMode::CustomAxes);
    EXPECT_EQ(se->field_path, "angular.z");
    EXPECT_EQ(h.axes->xlabel(), "linear.x");
    EXPECT_EQ(h.axes->ylabel(), "angular.z");
    EXPECT_EQ(h.series->label(), "/cmd_vel: angular.z vs linear.x");
}

TEST_F(SubplotManagerTest, ConfigureSlotAxesRejectsOverlaySlots)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h1 = mgr.add_plot(1, "/overlay_slot", "linear.x", "geometry_msgs/msg/Twist");
    auto           h2 = mgr.add_plot(1, "/overlay_slot", "angular.z", "geometry_msgs/msg/Twist");
    ASSERT_TRUE(h1.valid());
    ASSERT_TRUE(h2.valid());
    ASSERT_EQ(mgr.slot_series_count(1), 2);

    std::string error;
    EXPECT_FALSE(mgr.configure_slot_axes(1, AxisMode::CustomAxes, "linear.x", "angular.z", &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(mgr.slot_entry_pub(1)->axis_mode, AxisMode::TimeSeries);
}

// ============================================================
// Suite: per-series look (WO-26)
// ============================================================

namespace
{
std::vector<float> y_values(spectra::LineSeries& series)
{
    series.commit_pending();
    const auto y = series.y_data();
    return std::vector<float>(y.begin(), y.end());
}

std::vector<float> x_values(spectra::LineSeries& series)
{
    series.commit_pending();
    const auto x = series.x_data();
    return std::vector<float>(x.begin(), x.end());
}
}   // namespace

TEST_F(SubplotManagerTest, ScaleOffsetRewritesBufferedSamplesAndFollowsNewOnes)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/wo26/a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    h.series->append(0.0f, 1.0f);
    h.series->append(1.0f, 2.0f);
    h.series->append(2.0f, 3.0f);

    ASSERT_TRUE(mgr.set_series_scale_offset(1, 0, 2.0, 1.0));
    EXPECT_EQ(y_values(*h.series), (std::vector<float>{3.0f, 5.0f, 7.0f}));
    EXPECT_EQ(h.series->label(), "/wo26/a/data x 2 + 1");

    ASSERT_TRUE(mgr.set_series_scale_offset(1, 0, 1.0, 0.0));
    EXPECT_EQ(y_values(*h.series), (std::vector<float>{1.0f, 2.0f, 3.0f}));
    EXPECT_EQ(h.series->label(), "/wo26/a/data");

    // A new sample is presented through the current setting.
    ASSERT_TRUE(mgr.set_series_scale_offset(1, 0, 10.0, -1.0));
    h.transform->append(*h.series, 3.0f, 4.0);
    EXPECT_EQ(y_values(*h.series), (std::vector<float>{9.0f, 19.0f, 29.0f, 39.0f}));
    EXPECT_EQ(h.series->label(), "/wo26/a/data x 10 - 1");
    EXPECT_DOUBLE_EQ(mgr.slot_series(1, 0)->transform->scale(), 10.0);
    EXPECT_DOUBLE_EQ(mgr.slot_series(1, 0)->transform->offset(), -1.0);
}

TEST_F(SubplotManagerTest, ScaleOffsetRejectsZeroScaleAndUnknownSeries)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/wo26/a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    h.series->append(0.0f, 5.0f);

    EXPECT_FALSE(mgr.set_series_scale_offset(1, 0, 0.0, 1.0));
    EXPECT_FALSE(mgr.set_series_scale_offset(1, 0, std::nan(""), 1.0));
    EXPECT_FALSE(mgr.set_series_scale_offset(1, 3, 2.0, 1.0));
    EXPECT_FALSE(mgr.set_series_scale_offset(2, 0, 2.0, 1.0));
    EXPECT_EQ(y_values(*h.series), (std::vector<float>{5.0f}));
    EXPECT_TRUE(mgr.slot_series(1, 0)->transform->identity());
}

TEST_F(SubplotManagerTest, ScaleOffsetOfAnOverlaySeriesLeavesThePrimaryAlone)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           first  = mgr.add_plot(1, "/wo26/o", "linear.x", "geometry_msgs/msg/Twist");
    auto           second = mgr.add_plot(1, "/wo26/o", "angular.z", "geometry_msgs/msg/Twist");
    ASSERT_TRUE(first.valid());
    ASSERT_TRUE(second.valid());
    first.series->append(0.0f, 1.0f);
    second.series->append(0.0f, 1.0f);

    ASSERT_TRUE(mgr.set_series_scale_offset(1, 1, 4.0, 0.0));
    EXPECT_EQ(y_values(*first.series), (std::vector<float>{1.0f}));
    EXPECT_EQ(y_values(*second.series), (std::vector<float>{4.0f}));
    EXPECT_EQ(second.series->label(), "/wo26/o/angular.z x 4");
}

TEST_F(SubplotManagerTest, RenameSeriesSetsTheLabelAndKeepsTheScaleSuffix)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/wo26/r", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    ASSERT_TRUE(mgr.rename_series(1, 0, "imu.z"));
    EXPECT_EQ(h.series->label(), "imu.z");

    ASSERT_TRUE(mgr.set_series_scale_offset(1, 0, 0.1, 2.0));
    EXPECT_EQ(h.series->label(), "imu.z x 0.1 + 2");

    ASSERT_TRUE(mgr.rename_series(1, 0, "gyro"));
    EXPECT_EQ(h.series->label(), "gyro x 0.1 + 2");

    // An empty label restores the default one.
    ASSERT_TRUE(mgr.rename_series(1, 0, ""));
    EXPECT_EQ(h.series->label(), "/wo26/r/data x 0.1 + 2");

    EXPECT_FALSE(mgr.rename_series(1, 4, "nope"));
    EXPECT_FALSE(mgr.rename_series(0, 0, "nope"));
}

TEST_F(SubplotManagerTest, SetSeriesStyleChangesColourWidthAndLineStyle)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/wo26/s", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    ASSERT_TRUE(h.series->has_auto_color());

    // No colour given: an auto colour stays an auto colour.
    ASSERT_TRUE(mgr.set_series_style(1, 0, std::nullopt, 6.0f, spectra::LineStyle::Dotted));
    EXPECT_TRUE(h.series->has_auto_color());
    EXPECT_FLOAT_EQ(h.series->width(), 6.0f);
    EXPECT_EQ(h.series->line_style(), spectra::LineStyle::Dotted);

    // Width 0 keeps the width.
    ASSERT_TRUE(mgr.set_series_style(1,
                                     0,
                                     spectra::Color(0.25f, 0.5f, 0.75f, 1.0f),
                                     0.0f,
                                     spectra::LineStyle::Dashed));
    EXPECT_FALSE(h.series->has_auto_color());
    EXPECT_FLOAT_EQ(h.series->color().g, 0.5f);
    EXPECT_FLOAT_EQ(h.series->width(), 6.0f);
    EXPECT_EQ(h.series->line_style(), spectra::LineStyle::Dashed);

    EXPECT_FALSE(mgr.set_series_style(1, 2, std::nullopt, 1.0f, spectra::LineStyle::Solid));
}

TEST_F(SubplotManagerTest, MoveSeriesKeepsHistoryAndLookAndLeavesAnEmptyPlot)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(1, "/wo26/m", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    h.series->append(0.0f, 1.0f);
    h.series->append(1.0f, 2.0f);
    ASSERT_TRUE(mgr.set_series_style(1,
                                     0,
                                     spectra::Color(0.25f, 0.5f, 0.75f, 1.0f),
                                     5.0f,
                                     spectra::LineStyle::Dashed));
    ASSERT_TRUE(mgr.set_series_scale_offset(1, 0, 3.0, 0.0));
    ASSERT_TRUE(mgr.rename_series(1, 0, "mine"));

    ASSERT_TRUE(mgr.move_series(1, 0, 2));

    // The source plot is empty, not broken.
    EXPECT_FALSE(mgr.has_plot(1));
    EXPECT_EQ(mgr.slot_series_count(1), 0);
    EXPECT_EQ(mgr.active_count(), 1);

    ASSERT_TRUE(mgr.has_plot(2));
    ASSERT_EQ(mgr.slot_series_count(2), 1);
    const SeriesEntry* moved = mgr.slot_series(2, 0);
    ASSERT_NE(moved, nullptr);
    ASSERT_NE(moved->series, nullptr);
    EXPECT_EQ(x_values(*moved->series), (std::vector<float>{0.0f, 1.0f}));
    EXPECT_EQ(y_values(*moved->series), (std::vector<float>{3.0f, 6.0f}));
    EXPECT_FALSE(moved->series->has_auto_color());
    EXPECT_FLOAT_EQ(moved->series->color().r, 0.25f);
    EXPECT_FLOAT_EQ(moved->series->color().b, 0.75f);
    EXPECT_FLOAT_EQ(moved->series->width(), 5.0f);
    EXPECT_EQ(moved->series->line_style(), spectra::LineStyle::Dashed);
    EXPECT_EQ(moved->series->label(), "mine x 3");
    EXPECT_DOUBLE_EQ(moved->transform->scale(), 3.0);

    // The emptied plot takes a series again.
    EXPECT_TRUE(mgr.add_plot(1, "/wo26/other", "data", "std_msgs/msg/Float64").valid());
}

TEST_F(SubplotManagerTest, MoveSeriesOntoAPlotThatHasOneAddsItAsAnOverlay)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           a = mgr.add_plot(1, "/wo26/a", "data", "std_msgs/msg/Float64");
    auto           b = mgr.add_plot(2, "/wo26/b", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(a.valid());
    ASSERT_TRUE(b.valid());
    a.series->append(0.0f, 7.0f);
    b.series->append(0.0f, 8.0f);

    ASSERT_TRUE(mgr.move_series(2, 0, 1));
    EXPECT_FALSE(mgr.has_plot(2));
    ASSERT_EQ(mgr.slot_series_count(1), 2);
    const SeriesEntry* first = mgr.slot_series(1, 0);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->topic, "/wo26/a");
    EXPECT_EQ(y_values(*first->series), (std::vector<float>{7.0f}));
    const SeriesEntry* second = mgr.slot_series(1, 1);
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->topic, "/wo26/b");
    EXPECT_EQ(y_values(*second->series), (std::vector<float>{8.0f}));

    // Moving the first of two keeps the other one's data.
    ASSERT_TRUE(mgr.move_series(1, 0, 2));
    ASSERT_EQ(mgr.slot_series_count(1), 1);
    ASSERT_EQ(mgr.slot_series_count(2), 1);
    const SeriesEntry* left = mgr.slot_series(1, 0);
    ASSERT_NE(left, nullptr);
    EXPECT_EQ(left->topic, "/wo26/b");
    EXPECT_EQ(y_values(*left->series), (std::vector<float>{8.0f}));
}

TEST_F(SubplotManagerTest, MoveSeriesRejectsBadTargetsWithoutChangingAnything)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(1, "/wo26/m", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    h.series->append(0.0f, 1.0f);

    EXPECT_FALSE(mgr.move_series(1, 0, 1));   // same plot
    EXPECT_FALSE(mgr.move_series(1, 0, 3));   // no such plot
    EXPECT_FALSE(mgr.move_series(1, 0, 0));
    EXPECT_FALSE(mgr.move_series(1, 1, 2));   // no such series
    EXPECT_FALSE(mgr.move_series(2, 0, 1));   // empty source plot

    // The same field is already on the target plot.
    ASSERT_TRUE(mgr.add_plot(2, "/wo26/m", "data", "std_msgs/msg/Float64").valid());
    EXPECT_FALSE(mgr.move_series(1, 0, 2));

    EXPECT_TRUE(mgr.has_plot(1));
    EXPECT_TRUE(mgr.has_plot(2));
    EXPECT_EQ(y_values(*mgr.slot_series(1, 0)->series), (std::vector<float>{1.0f}));
}

// ============================================================
// Suite: has_plot / active_count / remove_plot
// ============================================================

TEST_F(SubplotManagerTest, HasPlot_EmptySlot)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    EXPECT_FALSE(mgr.has_plot(1));
    EXPECT_FALSE(mgr.has_plot(2));
    EXPECT_FALSE(mgr.has_plot(3));
}

TEST_F(SubplotManagerTest, RemovePlot_EmptySlotReturnsFalse)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_FALSE(mgr.remove_plot(1));
}

TEST_F(SubplotManagerTest, RemovePlot_InvalidSlotReturnsFalse)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_FALSE(mgr.remove_plot(0));
    EXPECT_FALSE(mgr.remove_plot(3));
    EXPECT_FALSE(mgr.remove_plot(-1));
}

TEST_F(SubplotManagerTest, Clear_EmptyManagerNoOp)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    EXPECT_NO_THROW(mgr.clear());
    EXPECT_EQ(mgr.active_count(), 0);
}

// ============================================================
// Suite: handle / handles
// ============================================================

TEST_F(SubplotManagerTest, Handle_InvalidSlotReturnsInvalid)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.handle(0);
    EXPECT_FALSE(h.valid());
    h = mgr.handle(3);
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, Handle_EmptySlotReturnsInvalid)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.handle(1);
    EXPECT_FALSE(h.valid());
}

TEST_F(SubplotManagerTest, Handles_EmptyManagerReturnsEmpty)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    auto           hv = mgr.handles();
    EXPECT_TRUE(hv.empty());
}

// ============================================================
// Suite: Figure access
// ============================================================

TEST_F(SubplotManagerTest, FigureAccessReturnsValidRef)
{
    SubplotManager   mgr(bridge_, intr_, 2, 1);
    spectra::Figure& fig = mgr.figure();
    EXPECT_EQ(fig.grid_rows(), 2);
    EXPECT_EQ(fig.grid_cols(), 1);
}

TEST_F(SubplotManagerTest, ConstFigureAccessReturnsValidRef)
{
    const SubplotManager   mgr(bridge_, intr_, 1, 1);
    const spectra::Figure& fig = mgr.figure();
    EXPECT_EQ(fig.grid_rows(), 1);
    EXPECT_EQ(fig.grid_cols(), 1);
}

// ============================================================
// Suite: AxisLinkManager access
// ============================================================

TEST_F(SubplotManagerTest, LinkManagerAccessReturnsValidRef)
{
    SubplotManager            mgr(bridge_, intr_, 2, 1);
    spectra::AxisLinkManager& lm = mgr.link_manager();
    EXPECT_EQ(lm.group_count(), 0u);   // no plots yet
}

TEST_F(SubplotManagerTest, ConstLinkManagerAccessReturnsValidRef)
{
    const SubplotManager            mgr(bridge_, intr_, 1, 1);
    const spectra::AxisLinkManager& lm = mgr.link_manager();
    EXPECT_EQ(lm.group_count(), 0u);
}

// ============================================================
// Suite: Scroll configuration
// ============================================================

TEST_F(SubplotManagerTest, DefaultScrollWindow)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_DOUBLE_EQ(mgr.time_window(), 30.0);
}

TEST_F(SubplotManagerTest, SetTimeWindowApplied)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    mgr.set_time_window(60.0);
    EXPECT_DOUBLE_EQ(mgr.time_window(), 60.0);
}

TEST_F(SubplotManagerTest, DefaultPruneSettings)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_TRUE(mgr.pruning_enabled());
    EXPECT_DOUBLE_EQ(mgr.prune_buffer(), 20.0);
}

TEST_F(SubplotManagerTest, SetPruneSettings)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    mgr.set_pruning_enabled(false);
    mgr.set_prune_buffer(8.0);

    EXPECT_FALSE(mgr.pruning_enabled());
    EXPECT_DOUBLE_EQ(mgr.prune_buffer(), 8.0);
}

TEST_F(SubplotManagerTest, PauseScrollInvalidSlotNoOp)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_NO_THROW(mgr.pause_scroll(0));
    EXPECT_NO_THROW(mgr.pause_scroll(3));
}

TEST_F(SubplotManagerTest, ResumeScrollInvalidSlotNoOp)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_NO_THROW(mgr.resume_scroll(0));
    EXPECT_NO_THROW(mgr.resume_scroll(3));
}

TEST_F(SubplotManagerTest, IsScrollPaused_InvalidSlotReturnsFalse)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_FALSE(mgr.is_scroll_paused(0));
    EXPECT_FALSE(mgr.is_scroll_paused(3));
}

TEST_F(SubplotManagerTest, PauseResumeValidSlot)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_FALSE(mgr.is_scroll_paused(1));
    mgr.pause_scroll(1);
    EXPECT_TRUE(mgr.is_scroll_paused(1));
    mgr.resume_scroll(1);
    EXPECT_FALSE(mgr.is_scroll_paused(1));
}

TEST_F(SubplotManagerTest, PauseScrollAloneLeavesTheOtherSlotsFollowing)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    mgr.pause_scroll_alone(2);
    EXPECT_FALSE(mgr.is_scroll_paused(1));
    EXPECT_TRUE(mgr.is_scroll_paused(2));
    EXPECT_FALSE(mgr.is_scroll_paused(3));

    mgr.resume_scroll(2);
    EXPECT_FALSE(mgr.is_scroll_paused(2));
}

TEST_F(SubplotManagerTest, ResumingOnePlotKeepsAnotherPausedPlotOutOfTheLinkGroup)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    auto           a = mgr.add_plot(1, "/a", "data", "std_msgs/msg/Float64");
    auto           b = mgr.add_plot(2, "/b", "data", "std_msgs/msg/Float64");
    auto           c = mgr.add_plot(3, "/c", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(a.valid());
    ASSERT_TRUE(b.valid());
    ASSERT_TRUE(c.valid());

    mgr.pause_scroll_alone(1);
    mgr.pause_scroll_alone(2);
    mgr.resume_scroll(1);

    // Plot 2 is still paused on its own; a zoom on it must not reach 1 or 3.
    EXPECT_TRUE(mgr.is_scroll_paused(2));
    EXPECT_FALSE(mgr.link_manager().is_linked(b.axes));
    EXPECT_TRUE(mgr.link_manager().is_linked(a.axes));
    EXPECT_TRUE(mgr.link_manager().is_linked(c.axes));

    // Once it resumes it joins the group again.
    mgr.resume_scroll(2);
    EXPECT_TRUE(mgr.link_manager().is_linked(b.axes));
}

TEST_F(SubplotManagerTest, PauseScrollAloneInvalidSlotNoOp)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_NO_THROW(mgr.pause_scroll_alone(0));
    EXPECT_NO_THROW(mgr.pause_scroll_alone(3));
    EXPECT_FALSE(mgr.is_scroll_paused(1));
    EXPECT_FALSE(mgr.is_scroll_paused(2));
}

TEST_F(SubplotManagerTest, NowRelativeTracksSetNow)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    EXPECT_DOUBLE_EQ(mgr.now_relative(), 0.0);   // no clock yet

    mgr.set_now(1000.0);   // the first clock value becomes the shared origin
    EXPECT_DOUBLE_EQ(mgr.now_relative(), 0.0);
    mgr.set_now(1012.5);
    EXPECT_DOUBLE_EQ(mgr.now_relative(), 12.5);
}

TEST_F(SubplotManagerTest, PauseAllScrollAllSlotsPaused)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    mgr.pause_all_scroll();
    EXPECT_TRUE(mgr.is_scroll_paused(1));
    EXPECT_TRUE(mgr.is_scroll_paused(2));
    EXPECT_TRUE(mgr.is_scroll_paused(3));
}

TEST_F(SubplotManagerTest, ResumeAllScrollAllSlotsResumed)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    mgr.pause_all_scroll();
    mgr.resume_all_scroll();
    EXPECT_FALSE(mgr.is_scroll_paused(1));
    EXPECT_FALSE(mgr.is_scroll_paused(2));
    EXPECT_FALSE(mgr.is_scroll_paused(3));
}

// ============================================================
// Suite: Memory indicator
// ============================================================

TEST_F(SubplotManagerTest, TotalMemoryBytesZeroWhenEmpty)
{
    SubplotManager mgr(bridge_, intr_, 2, 2);
    EXPECT_EQ(mgr.total_memory_bytes(), 0u);
}

// ============================================================
// Suite: Configuration
// ============================================================

TEST_F(SubplotManagerTest, SetFigureSizeApplied)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    mgr.set_figure_size(1920, 1080);
    EXPECT_EQ(mgr.figure().width(), 1920u);
    EXPECT_EQ(mgr.figure().height(), 1080u);
}

TEST_F(SubplotManagerTest, SetAutoFitSamples)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    mgr.set_auto_fit_samples(200);
    EXPECT_EQ(mgr.auto_fit_samples(), 200u);
}

TEST_F(SubplotManagerTest, DefaultAutoFitSamples)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    EXPECT_EQ(mgr.auto_fit_samples(), SubplotManager::AUTO_FIT_SAMPLES);
}

TEST_F(SubplotManagerTest, AutoFitSlotYPreservesCurrentXView)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/autofit_y_logic", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{-3.0f, 4.0f, 12.0f};
    h.series->set_x(x);
    h.series->set_y(y);
    h.axes->xlim(10.0, 20.0);
    h.axes->ylim(-1.0, 1.0);

    mgr.auto_fit_slot_y(1);

    const auto xl = h.axes->x_limits();
    const auto yl = h.axes->y_limits();
    EXPECT_DOUBLE_EQ(xl.min, 10.0);
    EXPECT_DOUBLE_EQ(xl.max, 20.0);
    EXPECT_LT(yl.min, -3.0);
    EXPECT_GT(yl.max, 12.0);
}

TEST_F(SubplotManagerTest, ClearSlotYLimPreservesXAndClearsManualOverride)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/clear_ylim_logic", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    const std::vector<float> x{0.0f, 1.0f, 2.0f};
    const std::vector<float> y{1.0f, 3.0f, 5.0f};
    h.series->set_x(x);
    h.series->set_y(y);

    mgr.set_slot_ylim(1, -10.0, 10.0);
    h.axes->xlim(30.0, 40.0);
    ASSERT_TRUE(mgr.slot_entry_pub(1)->manual_ylim.has_value());

    mgr.clear_slot_ylim(1);

    const auto xl = h.axes->x_limits();
    EXPECT_DOUBLE_EQ(xl.min, 30.0);
    EXPECT_DOUBLE_EQ(xl.max, 40.0);
    EXPECT_FALSE(mgr.slot_entry_pub(1)->manual_ylim.has_value());
}

// ============================================================
// Suite: Shared cursor — notify / clear (logic only, no ROS2 spin)
// ============================================================

TEST_F(SubplotManagerTest, NotifyCursorWithNullSourceClearsIt)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    // Just check no crash.
    EXPECT_NO_THROW(mgr.notify_cursor(nullptr, 0.0f, 0.0f));
}

TEST_F(SubplotManagerTest, ClearCursorNoOp)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    EXPECT_NO_THROW(mgr.clear_cursor());
}

TEST_F(SubplotManagerTest, NotifyCursorWithValidAxes)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    // Axes for slot 1 exists in the figure.
    spectra::Axes* ax = mgr.figure().axes()[0].get();
    EXPECT_NO_THROW(mgr.notify_cursor(ax, 10.5f, -3.2f, 100.0, 200.0));
    // SharedCursor should be broadcast to the link manager.
    spectra::SharedCursor cur = mgr.link_manager().shared_cursor_for(ax);
    // The source axes itself always sees its own cursor.
    EXPECT_TRUE(cur.valid);
    EXPECT_FLOAT_EQ(cur.data_x, 10.5f);
    EXPECT_FLOAT_EQ(cur.data_y, -3.2f);
}

TEST_F(SubplotManagerTest, NotifyCursorThenClear)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    spectra::Axes* ax = mgr.figure().axes()[0].get();
    mgr.notify_cursor(ax, 5.0f, 1.0f);
    mgr.clear_cursor();
    spectra::SharedCursor cur = mgr.link_manager().shared_cursor_for(ax);
    EXPECT_FALSE(cur.valid);
}

// ============================================================
// Suite: poll() — logic (no subscription, no new data)
// ============================================================

TEST_F(SubplotManagerTest, PollWithNoActiveSlotsNoOp)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    EXPECT_NO_THROW(mgr.poll());
}

TEST_F(SubplotManagerTest, SetNowAdvancesAutoScroll)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    // set_now on all slots — just verify no crash.
    EXPECT_NO_THROW(mgr.set_now(1000.0));
}

// ============================================================
// Suite: X-axis linking (requires two active subplots)
// ============================================================

TEST_F(SubplotManagerLiveTest, XAxisLinkingCreatedForTwoActivePlots)
{
    // Publish two Float64 topics so add_plot can subscribe.
    auto pub_node = std::make_shared<rclcpp::Node>("test_link_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/link_test/a", 10);
    auto pub2     = pub_node->create_publisher<std_msgs::msg::Float64>("/link_test/b", 10);

    // Give discovery time.
    spin_until(pub_node, [] { return false; }, std::chrono::milliseconds(300));

    SubplotManager mgr(bridge_, intr_, 2, 1);

    auto h1 = mgr.add_plot(1, "/link_test/a", "data", "std_msgs/msg/Float64");
    auto h2 = mgr.add_plot(2, "/link_test/b", "data", "std_msgs/msg/Float64");

    ASSERT_TRUE(h1.valid());
    ASSERT_TRUE(h2.valid());

    // Both axes should now be in a shared X link group.
    const auto& lm = mgr.link_manager();
    EXPECT_GT(lm.group_count(), 0u);

    // Slot 1 and slot 2 axes should be linked to each other.
    auto peers1 = lm.linked_peers(h1.axes);
    EXPECT_FALSE(peers1.empty());
    bool found = false;
    for (auto* p : peers1)
        if (p == h2.axes)
            found = true;
    EXPECT_TRUE(found);
}

TEST_F(SubplotManagerLiveTest, XAxisLinkingNotCreatedForSinglePlot)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_single_link_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/single_link_test", 10);
    spin_until(pub_node, [] { return false; }, std::chrono::milliseconds(300));

    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h1 = mgr.add_plot(1, "/single_link_test", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h1.valid());

    // Only one active subplot → no link group needed.
    EXPECT_EQ(mgr.link_manager().group_count(), 0u);
}

TEST_F(SubplotManagerLiveTest, RemovePlotUnlinksAxes)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_unlink_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/unlink_test/a", 10);
    auto pub2     = pub_node->create_publisher<std_msgs::msg::Float64>("/unlink_test/b", 10);
    spin_until(pub_node, [] { return false; }, std::chrono::milliseconds(300));

    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h1 = mgr.add_plot(1, "/unlink_test/a", "data", "std_msgs/msg/Float64");
    auto           h2 = mgr.add_plot(2, "/unlink_test/b", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h1.valid());
    ASSERT_TRUE(h2.valid());
    ASSERT_GT(mgr.link_manager().group_count(), 0u);

    // Remove one → only one active subplot → no link group.
    EXPECT_TRUE(mgr.remove_plot(2));
    // With only one active, rebuild_x_links() should unlink.
    EXPECT_EQ(mgr.link_manager().group_count(), 0u);
}

// QA S7-33: with Link on, an added row showed 0..1 while the plot above showed its range.
TEST_F(SubplotManagerLiveTest, AddedRowStartsOnTheLinkedTimeRange)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_add_row_link_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/add_row_link/a", 10);
    spin_until(pub_node, [] { return false; }, std::chrono::milliseconds(300));

    SubplotManager mgr(bridge_, intr_, 1, 1);
    mgr.set_x_links_enabled(true);
    auto h1 = mgr.add_plot(1, "/add_row_link/a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h1.valid());
    // A bag plot or a paused plot does not follow the clock.
    h1.axes->xlim(2.0, 7.0);
    ASSERT_FALSE(h1.axes->is_presented_buffer_following());

    const int first_new = mgr.add_row();
    auto*     se        = mgr.slot_entry_pub(first_new);
    ASSERT_NE(se, nullptr);
    ASSERT_NE(se->axes, nullptr);
    EXPECT_DOUBLE_EQ(se->axes->x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(se->axes->x_limits().max, 7.0);

    // Without Link the new row keeps its own range.
    mgr.set_x_links_enabled(false);
    auto* se3 = mgr.slot_entry_pub(mgr.add_row());
    ASSERT_NE(se3, nullptr);
    EXPECT_NE(se3->axes->x_limits().min, 2.0);
}

TEST_F(SubplotManagerLiveTest, ThreeSubplotsAllLinked)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_three_link_pub");
    auto p1       = pub_node->create_publisher<std_msgs::msg::Float64>("/three_link/a", 10);
    auto p2       = pub_node->create_publisher<std_msgs::msg::Float64>("/three_link/b", 10);
    auto p3       = pub_node->create_publisher<std_msgs::msg::Float64>("/three_link/c", 10);
    spin_until(pub_node, [] { return false; }, std::chrono::milliseconds(300));

    SubplotManager mgr(bridge_, intr_, 3, 1);
    auto           h1 = mgr.add_plot(1, "/three_link/a", "data", "std_msgs/msg/Float64");
    auto           h2 = mgr.add_plot(2, "/three_link/b", "data", "std_msgs/msg/Float64");
    auto           h3 = mgr.add_plot(3, "/three_link/c", "data", "std_msgs/msg/Float64");

    ASSERT_TRUE(h1.valid());
    ASSERT_TRUE(h2.valid());
    ASSERT_TRUE(h3.valid());

    // All three axes should be reachable from h1.
    auto peers1 = mgr.link_manager().linked_peers(h1.axes);
    EXPECT_GE(peers1.size(), 2u);
}

TEST_F(SubplotManagerLiveTest, CustomAxisSlotsDoNotParticipateInLinkedX)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_custom_axis_link_pub");
    auto p1       = pub_node->create_publisher<std_msgs::msg::Float64>("/custom_link/a", 10);
    auto p2       = pub_node->create_publisher<std_msgs::msg::Float64>("/custom_link/b", 10);
    spin_until(pub_node, [] { return false; }, std::chrono::milliseconds(300));

    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h1 = mgr.add_plot(1, "/custom_link/a", "data", "std_msgs/msg/Float64");
    auto           h2 = mgr.add_plot(2, "/custom_link/b", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h1.valid());
    ASSERT_TRUE(h2.valid());

    ASSERT_GT(mgr.link_manager().group_count(), 0u);

    std::string error;
    ASSERT_TRUE(mgr.configure_slot_axes(2, AxisMode::CustomAxes, AXIS_SOURCE_TIME, "data", &error))
        << error;

    auto peers1 = mgr.link_manager().linked_peers(h1.axes);
    bool found  = false;
    for (auto* p : peers1)
        if (p == h2.axes)
            found = true;
    EXPECT_FALSE(found);
}

// ============================================================
// Suite: Live data — poll() receives published values
// ============================================================

TEST_F(SubplotManagerLiveTest, PollAppendsFloat64Data)
{
    auto              pub_node = std::make_shared<rclcpp::Node>("test_poll_pub");
    const std::string topic    = "/subplot_poll_test";
    auto              pub      = pub_node->create_publisher<std_msgs::msg::Float64>(topic, 10);

    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h = mgr.add_plot(1, topic, "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());
    const auto* se = mgr.slot_entry_pub(1);
    ASSERT_NE(se, nullptr);
    ASSERT_NE(se->subscriber, nullptr);
    ASSERT_TRUE(se->subscriber->is_running());
    ASSERT_NE(se->direct_ctx, nullptr);

    spin_until(pub_node, [&] { return pub->get_subscription_count() >= 1; });

    // Publish 5 messages.
    std_msgs::msg::Float64 msg;
    for (int i = 0; i < 5; ++i)
    {
        msg.data = static_cast<double>(i) * 1.5;
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Spin the publisher node to deliver messages.
    bool got_data = spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return h.series->point_count() >= 5;
        },
        std::chrono::milliseconds(3000));

    EXPECT_TRUE(got_data);
    EXPECT_GE(h.series->point_count(), 5u);
}

TEST_F(SubplotManagerLiveTest, StampSkewIsReportedOnlyForTheHeaderStampSource)
{
    auto              pub_node = std::make_shared<rclcpp::Node>("test_skew_pub");
    const std::string topic    = "/subplot_skew_test";
    auto              pub      = pub_node->create_publisher<sensor_msgs::msg::Imu>(topic, 10);

    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, topic, "angular_velocity.x", "sensor_msgs/msg/Imu");
    ASSERT_TRUE(h.valid());
    EXPECT_EQ(mgr.slot_time_source(1), TimeSource::Receive);
    mgr.set_slot_time_source(1, TimeSource::HeaderStamp);
    EXPECT_EQ(mgr.slot_time_source(1), TimeSource::HeaderStamp);

    spin_until(pub_node, [&] { return pub->get_subscription_count() >= 1; });

    // A stamp 1000 s behind the node clock.
    const int64_t         stamp_ns = bridge_.now_ns() - 1000LL * 1000000000LL;
    sensor_msgs::msg::Imu msg;
    msg.header.stamp.sec     = static_cast<int32_t>(stamp_ns / 1000000000LL);
    msg.header.stamp.nanosec = static_cast<uint32_t>(stamp_ns % 1000000000LL);
    pub->publish(msg);

    ASSERT_TRUE(spin_until(pub_node,
                           [&]
                           {
                               mgr.poll();
                               return mgr.slot_stamp_skew_s(1) != 0.0;
                           }));
    EXPECT_NEAR(mgr.slot_stamp_skew_s(1), 1000.0, 5.0);

    // The skew is a HeaderStamp-only warning.
    mgr.set_slot_time_source(1, TimeSource::Receive);
    EXPECT_DOUBLE_EQ(mgr.slot_stamp_skew_s(1), 0.0);
}

TEST_F(SubplotManagerLiveTest, PollCallbackFired)
{
    auto              pub_node = std::make_shared<rclcpp::Node>("test_cb_pub");
    const std::string topic    = "/subplot_cb_test";
    auto              pub      = pub_node->create_publisher<std_msgs::msg::Float64>(topic, 10);

    SubplotManager mgr(bridge_, intr_, 1, 1);

    int cb_count = 0;
    mgr.set_on_data(
        [&](int slot, double, double)
        {
            EXPECT_EQ(slot, 1);
            ++cb_count;
        });

    auto h = mgr.add_plot(1, topic, "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    spin_until(pub_node, [&] { return pub->get_subscription_count() >= 1; });

    std_msgs::msg::Float64 msg;
    msg.data = 42.0;
    pub->publish(msg);

    spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return cb_count >= 1;
        },
        std::chrono::milliseconds(3000));

    EXPECT_GE(cb_count, 1);
}

TEST_F(SubplotManagerLiveTest, TwoSubplotsReceiveIndependentData)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_two_data_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/two_sub/a", 10);
    auto pub2     = pub_node->create_publisher<std_msgs::msg::Float64>("/two_sub/b", 10);

    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           h1 = mgr.add_plot(1, "/two_sub/a", "data", "std_msgs/msg/Float64");
    auto           h2 = mgr.add_plot(2, "/two_sub/b", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h1.valid());
    ASSERT_TRUE(h2.valid());

    spin_until(
        pub_node,
        [&] { return pub1->get_subscription_count() >= 1 && pub2->get_subscription_count() >= 1; });

    std_msgs::msg::Float64 m1, m2;
    m1.data = 10.0;
    m2.data = 20.0;
    for (int i = 0; i < 3; ++i)
    {
        pub1->publish(m1);
        pub2->publish(m2);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return h1.series->point_count() >= 3 && h2.series->point_count() >= 3;
        },
        std::chrono::milliseconds(3000));

    EXPECT_GE(h1.series->point_count(), 3u);
    EXPECT_GE(h2.series->point_count(), 3u);
}

TEST_F(SubplotManagerLiveTest, MemoryBytesIncreasesAfterData)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_mem_pub");
    auto pub      = pub_node->create_publisher<std_msgs::msg::Float64>("/mem_test", 10);

    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, "/mem_test", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    spin_until(pub_node, [&] { return pub->get_subscription_count() >= 1; });

    const size_t before = mgr.total_memory_bytes();

    std_msgs::msg::Float64 msg;
    msg.data = 1.0;
    for (int i = 0; i < 10; ++i)
    {
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return h.series->point_count() >= 10;
        },
        std::chrono::milliseconds(3000));

    EXPECT_GT(mgr.total_memory_bytes(), before);
}

TEST_F(SubplotManagerLiveTest, PointCountBoundedAfterSustainedPublish)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_prune_pub");
    auto pub      = pub_node->create_publisher<std_msgs::msg::Float64>("/prune_test", 10);

    SubplotManager mgr(bridge_, intr_, 1, 1);
    mgr.set_time_window(10.0);
    mgr.set_prune_buffer(5.0);
    auto h = mgr.add_plot(1, "/prune_test", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    spin_until(pub_node, [&] { return pub->get_subscription_count() >= 1; });

    std_msgs::msg::Float64 msg;
    for (int batch = 0; batch < 30; ++batch)
    {
        for (int i = 0; i < 50; ++i)
        {
            msg.data = static_cast<double>(i);
            pub->publish(msg);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        for (int p = 0; p < 5; ++p)
            mgr.poll();
    }

    EXPECT_GT(h.series->point_count(), 0u);
    EXPECT_LT(h.series->point_count(), 50'000u);
}

TEST_F(SubplotManagerLiveTest, LiveYAutoFitStopsAfterManualOverride)
{
    auto              pub_node = std::make_shared<rclcpp::Node>("test_live_autofit_pub");
    const std::string topic    = "/live_autofit_test";
    auto              pub      = pub_node->create_publisher<std_msgs::msg::Float64>(topic, 10);

    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h = mgr.add_plot(1, topic, "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h.valid());

    spin_until(pub_node, [&] { return pub->get_subscription_count() >= 1; });

    std_msgs::msg::Float64 msg;
    msg.data = 1.0;
    pub->publish(msg);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    msg.data = 2.0;
    pub->publish(msg);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    msg.data = 3.0;
    pub->publish(msg);

    ASSERT_TRUE(spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return h.series->point_count() >= 3;
        },
        std::chrono::milliseconds(3000)));

    const auto live_y_before = h.axes->y_limits();

    msg.data = 100.0;
    pub->publish(msg);
    ASSERT_TRUE(spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return h.series->point_count() >= 4;
        },
        std::chrono::milliseconds(3000)));

    const auto live_y_after = h.axes->y_limits();
    EXPECT_GT(live_y_after.max, live_y_before.max);

    mgr.set_slot_ylim(1, -1.0, 1.0);
    EXPECT_FALSE(mgr.is_scroll_paused(1));
    const auto live_x_before = h.axes->x_limits();

    msg.data = 200.0;
    pub->publish(msg);
    ASSERT_TRUE(spin_until(
        pub_node,
        [&]
        {
            mgr.poll();
            return h.series->point_count() >= 5;
        },
        std::chrono::milliseconds(3000)));

    const auto manual_y     = h.axes->y_limits();
    const auto live_x_after = h.axes->x_limits();
    EXPECT_DOUBLE_EQ(manual_y.min, -1.0);
    EXPECT_DOUBLE_EQ(manual_y.max, 1.0);
    EXPECT_GT(live_x_after.max, live_x_before.max);
    EXPECT_FALSE(mgr.is_scroll_paused(1));
}

// ============================================================
// Suite: Clear and replace
// ============================================================

TEST_F(SubplotManagerLiveTest, ClearRemovesAllSubscriptions)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_clear_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/clear_test/a", 10);
    auto pub2     = pub_node->create_publisher<std_msgs::msg::Float64>("/clear_test/b", 10);

    SubplotManager mgr(bridge_, intr_, 2, 1);
    ASSERT_TRUE(mgr.add_plot(1, "/clear_test/a", "data", "std_msgs/msg/Float64").valid());
    ASSERT_TRUE(mgr.add_plot(2, "/clear_test/b", "data", "std_msgs/msg/Float64").valid());
    EXPECT_EQ(mgr.active_count(), 2);

    mgr.clear();
    EXPECT_EQ(mgr.active_count(), 0);
    EXPECT_FALSE(mgr.has_plot(1));
    EXPECT_FALSE(mgr.has_plot(2));
}

TEST_F(SubplotManagerLiveTest, ReplacePlotInSlot)
{
    auto pub_node = std::make_shared<rclcpp::Node>("test_replace_pub");
    auto pub1     = pub_node->create_publisher<std_msgs::msg::Float64>("/replace_a", 10);
    auto pub2     = pub_node->create_publisher<std_msgs::msg::Float64>("/replace_b", 10);

    SubplotManager mgr(bridge_, intr_, 1, 1);
    auto           h1 = mgr.add_plot(1, "/replace_a", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h1.valid());
    EXPECT_EQ(h1.topic, "/replace_a");

    // Replace with a different topic.
    auto h2 = mgr.add_plot(1, "/replace_b", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(h2.valid());
    EXPECT_EQ(h2.topic, "/replace_b");
    EXPECT_EQ(h2.slot, 1);

    // Only one active plot.
    EXPECT_EQ(mgr.active_count(), 1);
}

// ============================================================
// Suite: Edge cases
// ============================================================

TEST_F(SubplotManagerTest, PollEmptyManagerRepeatedly)
{
    SubplotManager mgr(bridge_, intr_, 4, 4);
    for (int i = 0; i < 10; ++i)
        EXPECT_NO_THROW(mgr.poll());
}

TEST_F(SubplotManagerTest, SetTimeWindowAppliedToAllExistingSlots)
{
    SubplotManager mgr(bridge_, intr_, 3, 1);
    mgr.set_time_window(120.0);
    // All slots should have 120s window.
    for (int s = 1; s <= 3; ++s)
        EXPECT_FALSE(mgr.is_scroll_paused(s));
    EXPECT_DOUBLE_EQ(mgr.time_window(), 120.0);
}

TEST_F(SubplotManagerTest, MaxDrainConstantSane)
{
    EXPECT_GT(SubplotManager::MAX_DRAIN_PER_POLL, 0u);
}

TEST_F(SubplotManagerTest, AutoFitSamplesConstantSane)
{
    EXPECT_GT(SubplotManager::AUTO_FIT_SAMPLES, 0u);
}

TEST_F(SubplotManagerTest, LargeGrid_4x4_NoOp)
{
    SubplotManager mgr(bridge_, intr_, 4, 4);
    EXPECT_EQ(mgr.capacity(), 16);
    EXPECT_EQ(mgr.active_count(), 0);
    EXPECT_EQ(mgr.figure().axes().size(), 16u);
}

// ============================================================
// Suite: Teardown while data is arriving
// ============================================================

TEST_F(SubplotManagerLiveTest, RemovePlotWhilePublishing)
{
    const std::string topic = "/subplot_remove_live";
    auto              node  = rclcpp::Node::make_shared("subplot_remove_pub");
    auto              pub   = node->create_publisher<geometry_msgs::msg::Twist>(topic, 100);

    std::atomic<int> first_samples{0};
    SubplotManager   mgr(bridge_, intr_, 1, 1);
    mgr.set_on_data([&first_samples](int, double, double) { first_samples.fetch_add(1); });
    ASSERT_TRUE(mgr.add_plot(1, topic, "linear.x", "geometry_msgs/msg/Twist").valid());
    // Shares the primary subscription.
    ASSERT_TRUE(mgr.add_plot(1, topic, "linear.y", "geometry_msgs/msg/Twist").valid());

    std::atomic<bool> done{false};
    std::thread       publisher(
        [&]
        {
            geometry_msgs::msg::Twist msg;
            while (!done.load())
            {
                msg.linear.x += 1.0;
                msg.linear.y += 1.0;
                pub->publish(msg);
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
        });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (first_samples.load() == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const int received = first_samples.load();

    const bool removed = mgr.remove_plot(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    done.store(true);
    publisher.join();

    EXPECT_GT(received, 0);
    EXPECT_TRUE(removed);
    EXPECT_FALSE(mgr.has_plot(1));
}

// ============================================================
// main
// ============================================================

// ============================================================
// Suite: show_time
// ============================================================

TEST_F(SubplotManagerTest, ShowTimeCentresThePlotsAndPausesThem)
{
    SubplotManager mgr(bridge_, intr_, 2, 1);
    auto           a = mgr.add_plot(1, "/t", "data", "std_msgs/msg/Float64");
    auto           b = mgr.add_plot(2, "/u", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(a.valid());
    ASSERT_TRUE(b.valid());
    mgr.set_shared_time_origin(5000.0);
    for (int i = 0; i <= 100; ++i)
        a.series->append(static_cast<double>(i), 1.0);
    a.series->commit_pending();
    a.axes->xlim(80.0, 100.0);
    b.axes->xlim(80.0, 100.0);

    ASSERT_TRUE(mgr.show_time(5030.0, true));
    for (const auto* ax : {a.axes, b.axes})
    {
        EXPECT_DOUBLE_EQ(ax->x_limits().min, 20.0);
        EXPECT_DOUBLE_EQ(ax->x_limits().max, 40.0);
        EXPECT_FALSE(ax->is_presented_buffer_following());
    }

    // Already in view: nothing moves unless it is to be centred.
    ASSERT_TRUE(mgr.show_time(5039.0, false));
    EXPECT_DOUBLE_EQ(a.axes->x_limits().min, 20.0);

    // No data there: the view stays.
    EXPECT_FALSE(mgr.show_time(5200.0, true));
    EXPECT_FALSE(mgr.show_time(4000.0, true));
    EXPECT_DOUBLE_EQ(a.axes->x_limits().min, 20.0);
}

TEST_F(SubplotManagerTest, ShowTimeWithoutPlotsIsRefused)
{
    SubplotManager mgr(bridge_, intr_, 1, 1);
    EXPECT_FALSE(mgr.show_time(1.0, true));
}

TEST_F(SubplotManagerTest, TransformKeepsTheOffsetOfAPreciseSeries)
{
    spectra::LineSeries series;
    SeriesTransform     t;
    for (int i = 0; i < 200; ++i)
    {
        t.append(series, i * 1.0, 31.26 + i * 1e-7);
        t.recenter(series);
    }
    series.commit_pending();
    const auto y_at = [&](size_t i)
    { return series.y_offset() + static_cast<double>(series.y_data()[i]); };
    EXPECT_NEAR(y_at(199), 31.26 + 199e-7, 2e-9);

    t.rescale(series, 10.0, 1.0);
    series.commit_pending();
    EXPECT_NEAR(y_at(199), 10.0 * (31.26 + 199e-7) + 1.0, 1e-5);
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment);
    return RUN_ALL_TESTS();
}
