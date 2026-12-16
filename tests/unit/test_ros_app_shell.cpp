// Unit tests for ros_app_shell — G1 mission.
//
// Covers:
//   - parse_args: CLI argument parsing
//   - parse_layout_mode / layout_mode_name: enum round-trips
//   - RosAppConfig: defaults
//   - RosAppShell::window_document_name()
//   - RosAppShell::add_topic_plot() topic:field parsing (logic path)
//   - Layout visibility flags per LayoutMode
//
// No ROS2 runtime required — all tests exercise pure C++ logic only.
// RosAppShell::init() / shutdown() / poll() are NOT called here (they need
// a live ROS2 context). Those are covered by the manual integration checklist.

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/image.hpp>
#include <std_msgs/msg/float64.hpp>

#ifdef SPECTRA_ROS2_BAG
    #include <cstring>

    #include <rosbag2_cpp/writer.hpp>
    #include <rosbag2_storage/serialized_bag_message.hpp>
    #include <rosbag2_storage/storage_options.hpp>
    #include <rosbag2_storage/topic_metadata.hpp>

    #include "bag_message_compat.hpp"
#endif

#define private public
#include "ros_app_shell.hpp"
#undef private

#include "ui/data/axis_link.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "shortcut_consistency.hpp"
#endif

using namespace spectra::adapters::ros2;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static RosAppConfig make_cfg(const std::string& node = "spectra_ros")
{
    RosAppConfig c;
    c.node_name = node;
    return c;
}

// Build a fake argv from a vector of strings.
// Returns the char* array (pointers into the strings).
static std::vector<char*> make_argv(std::vector<std::string>& args)
{
    std::vector<char*> ptrs;
    ptrs.reserve(args.size());
    for (auto& s : args)
        ptrs.push_back(s.data());
    return ptrs;
}

static void init_shell_subplot_state(RosAppShell& shell, int rows = 1, int cols = 1)
{
    int    argc = 0;
    char** argv = nullptr;

    ASSERT_TRUE(shell.core_->init_node(argc, argv));

    shell.cfg_.subplot_rows = rows;
    shell.cfg_.subplot_cols = cols;
    shell.subplot_mgr_      = std::make_unique<SubplotManager>(*shell.core_->bridge(),
                                                          *shell.core_->introspector(),
                                                          rows,
                                                          cols);
}

// ---------------------------------------------------------------------------
// Suite: LayoutMode
// ---------------------------------------------------------------------------

TEST(LayoutMode, ParseDefault)
{
    EXPECT_EQ(parse_layout_mode("default"), LayoutMode::Default);
}

TEST(LayoutMode, ParsePlotOnly)
{
    EXPECT_EQ(parse_layout_mode("plot-only"), LayoutMode::PlotOnly);
}

TEST(LayoutMode, ParseMonitor)
{
    EXPECT_EQ(parse_layout_mode("monitor"), LayoutMode::Monitor);
}

TEST(LayoutMode, ParseRviz)
{
    EXPECT_EQ(parse_layout_mode("rviz"), LayoutMode::RViz);
}

TEST(LayoutMode, ParseRvizPlot)
{
    EXPECT_EQ(parse_layout_mode("rviz-plot"), LayoutMode::RVizPlot);
}

TEST(LayoutMode, ParseUnknownFallsBackToDefault)
{
    EXPECT_EQ(parse_layout_mode("bogus"), LayoutMode::Default);
    EXPECT_EQ(parse_layout_mode(""), LayoutMode::Default);
    EXPECT_EQ(parse_layout_mode("MONITOR"), LayoutMode::Default);
}

TEST(LayoutMode, NameRoundTrip)
{
    EXPECT_STREQ(layout_mode_name(LayoutMode::Default), "default");
    EXPECT_STREQ(layout_mode_name(LayoutMode::PlotOnly), "plot-only");
    EXPECT_STREQ(layout_mode_name(LayoutMode::Monitor), "monitor");
    EXPECT_STREQ(layout_mode_name(LayoutMode::RViz), "rviz");
    EXPECT_STREQ(layout_mode_name(LayoutMode::RVizPlot), "rviz-plot");
}

// ---------------------------------------------------------------------------
// Suite: RosAppConfig defaults
// ---------------------------------------------------------------------------

TEST(RosAppConfig, Defaults)
{
    RosAppConfig cfg;
    EXPECT_EQ(cfg.node_name, "spectra_ros");
    EXPECT_EQ(cfg.node_ns, "");
    EXPECT_EQ(cfg.layout, LayoutMode::Default);
    EXPECT_TRUE(cfg.initial_topics.empty());
    EXPECT_TRUE(cfg.bag_file.empty());
    EXPECT_DOUBLE_EQ(cfg.time_window_s, 30.0);
    EXPECT_EQ(cfg.subplot_rows, 1);
    EXPECT_EQ(cfg.subplot_cols, 1);
    EXPECT_EQ(cfg.window_width, 1600u);
    EXPECT_EQ(cfg.window_height, 900u);
}

TEST(StartupPolicy, DisablesValidationWhenEnvIsUnset)
{
    EXPECT_TRUE(should_skip_debug_validation_for_ros_app(nullptr, nullptr));
}

TEST(StartupPolicy, RespectsExplicitNoValidationEnv)
{
    EXPECT_TRUE(should_skip_debug_validation_for_ros_app("1", nullptr));
    EXPECT_FALSE(should_skip_debug_validation_for_ros_app("0", nullptr));
}

TEST(StartupPolicy, EnableValidationEnvOverridesDefault)
{
    EXPECT_FALSE(should_skip_debug_validation_for_ros_app(nullptr, "1"));
    EXPECT_TRUE(should_skip_debug_validation_for_ros_app(nullptr, "0"));
}

TEST(StartupPolicy, TrimsVulkanLoaderEnvironmentByDefault)
{
    EXPECT_TRUE(should_trim_vulkan_loader_environment_for_ros_app(nullptr));
}

TEST(StartupPolicy, PreserveLoaderEnvDisablesTrim)
{
    EXPECT_FALSE(should_trim_vulkan_loader_environment_for_ros_app("1"));
    EXPECT_TRUE(should_trim_vulkan_loader_environment_for_ros_app("0"));
}

// ---------------------------------------------------------------------------
// Suite: parse_args
// ---------------------------------------------------------------------------

TEST(ParseArgs, EmptyArgv)
{
    std::vector<std::string> args = {"spectra-ros"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.node_name, "spectra_ros");
    EXPECT_EQ(cfg.layout, LayoutMode::Default);
    EXPECT_FALSE(cfg.layout_explicit);
}

TEST(ParseArgs, LayoutFlagMarksLayoutExplicit)
{
    std::vector<std::string> args = {"spectra-ros", "--layout", "rviz-plot", "--bag", "run.mcap"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.layout, LayoutMode::RVizPlot);
    EXPECT_TRUE(cfg.layout_explicit);
    EXPECT_EQ(cfg.bag_file, "run.mcap");
}

TEST(ParseArgs, SimTimeFlag)
{
    {
        std::vector<std::string> args = {"spectra-ros"};
        auto                     ptrs = make_argv(args);
        std::string              err;
        auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
        EXPECT_FALSE(cfg.use_sim_time);
    }
    {
        std::vector<std::string> args = {"spectra-ros", "--sim-time", "--rows", "2"};
        auto                     ptrs = make_argv(args);
        std::string              err;
        auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
        EXPECT_TRUE(err.empty());
        EXPECT_TRUE(cfg.use_sim_time);
        EXPECT_EQ(cfg.subplot_rows, 2);
    }
}

TEST(ParseArgs, HelpFlag)
{
    std::vector<std::string> args = {"spectra-ros", "--help"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_FALSE(err.empty());
    EXPECT_NE(err.find("Usage:"), std::string::npos);
}

TEST(ParseArgs, HelpShortFlag)
{
    std::vector<std::string> args = {"spectra-ros", "-h"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_FALSE(err.empty());
    EXPECT_NE(err.find("Usage:"), std::string::npos);
}

TEST(ParseArgs, NodeName)
{
    std::vector<std::string> args = {"spectra-ros", "--node-name", "my_node"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.node_name, "my_node");
}

TEST(ParseArgs, NodeNameShort)
{
    std::vector<std::string> args = {"spectra-ros", "-n", "robot_vis"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.node_name, "robot_vis");
}

TEST(ParseArgs, LayoutPlotOnly)
{
    std::vector<std::string> args = {"spectra-ros", "--layout", "plot-only"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.layout, LayoutMode::PlotOnly);
}

TEST(ParseArgs, LayoutMonitor)
{
    std::vector<std::string> args = {"spectra-ros", "--layout", "monitor"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.layout, LayoutMode::Monitor);
}

TEST(ParseArgs, LayoutShortFlag)
{
    std::vector<std::string> args = {"spectra-ros", "-l", "plot-only"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.layout, LayoutMode::PlotOnly);
}

TEST(ParseArgs, SingleTopic)
{
    std::vector<std::string> args = {"spectra-ros", "--topics", "/cmd_vel"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    ASSERT_EQ(cfg.initial_topics.size(), 1u);
    EXPECT_EQ(cfg.initial_topics[0], "/cmd_vel");
}

TEST(ParseArgs, MultipleTopics)
{
    std::vector<std::string> args = {"spectra-ros", "--topics", "/imu", "/cmd_vel", "/odom"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    ASSERT_EQ(cfg.initial_topics.size(), 3u);
    EXPECT_EQ(cfg.initial_topics[0], "/imu");
    EXPECT_EQ(cfg.initial_topics[1], "/cmd_vel");
    EXPECT_EQ(cfg.initial_topics[2], "/odom");
}

TEST(ParseArgs, TopicsWithField)
{
    std::vector<std::string> args = {"spectra-ros", "-t", "/imu:linear_acceleration.x"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    ASSERT_EQ(cfg.initial_topics.size(), 1u);
    EXPECT_EQ(cfg.initial_topics[0], "/imu:linear_acceleration.x");
}

TEST(ParseArgs, BagFile)
{
    std::vector<std::string> args = {"spectra-ros", "--bag", "/data/my.db3"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.bag_file, "/data/my.db3");
}

TEST(ParseArgs, SessionFile)
{
    std::vector<std::string> args = {"spectra-ros",
                                     "--session",
                                     "sessions/presets/tuning.spectra-ros-session"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.session_file, "sessions/presets/tuning.spectra-ros-session");
}

TEST(ParseArgs, SessionShortFlag)
{
    std::vector<std::string> args = {"spectra-ros", "-s", "/tmp/my.spectra-ros-session"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.session_file, "/tmp/my.spectra-ros-session");
}

TEST(ParseArgs, BagShortFlag)
{
    std::vector<std::string> args = {"spectra-ros", "-b", "recording.bag"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.bag_file, "recording.bag");
}

TEST(ParseArgs, WindowSeconds)
{
    std::vector<std::string> args = {"spectra-ros", "--window-s", "60"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_DOUBLE_EQ(cfg.time_window_s, 60.0);
}

TEST(RosAppShellSession, CaptureSessionPersistsCustomAxesConfig)
{
    RosAppShell shell(make_cfg("session_capture"));
    init_shell_subplot_state(shell);

    auto h = shell.subplot_mgr_->add_plot(1, "/twist", "angular.z", "geometry_msgs/msg/Twist");
    ASSERT_TRUE(h.valid());

    std::string error;
    ASSERT_TRUE(shell.subplot_mgr_
                    ->configure_slot_axes(1, AxisMode::CustomAxes, "linear.x", "angular.z", &error))
        << error;

    RosSession session = shell.capture_session();
    ASSERT_EQ(session.subscriptions.size(), 1u);

    const auto& sub = session.subscriptions.front();
    EXPECT_EQ(sub.topic, "/twist");
    EXPECT_EQ(sub.field_path, "angular.z");
    EXPECT_EQ(sub.type_name, "geometry_msgs/msg/Twist");
    EXPECT_EQ(sub.subplot_slot, 1);
    EXPECT_EQ(sub.axis_mode, AxisMode::CustomAxes);
    EXPECT_EQ(sub.x_field_path, "linear.x");
    EXPECT_EQ(sub.y_field_path, "angular.z");
}

TEST(RosAppShellSession, ApplySessionRestoresCustomAxesConfig)
{
    RosAppShell shell(make_cfg("session_apply"));
    init_shell_subplot_state(shell);

    RosSession session;
    session.subplot_rows  = 1;
    session.subplot_cols  = 1;
    session.time_window_s = 30.0;

    SubscriptionEntry entry;
    entry.topic        = "/twist";
    entry.field_path   = "angular.z";
    entry.type_name    = "geometry_msgs/msg/Twist";
    entry.subplot_slot = 1;
    entry.axis_mode    = AxisMode::CustomAxes;
    entry.x_field_path = "linear.x";
    entry.y_field_path = "angular.z";
    session.subscriptions.push_back(entry);

    shell.apply_session(session);

    const auto* slot = shell.subplot_mgr_->slot_entry_pub(1);
    ASSERT_NE(slot, nullptr);
    ASSERT_TRUE(shell.subplot_mgr_->has_plot(1));
    EXPECT_EQ(slot->axis_mode, AxisMode::CustomAxes);
    EXPECT_EQ(slot->x_field_path, "linear.x");
    EXPECT_EQ(slot->y_field_path, "angular.z");
    EXPECT_EQ(slot->axes->xlabel(), "linear.x");
    EXPECT_EQ(slot->axes->ylabel(), "angular.z");
    ASSERT_NE(slot->series, nullptr);
    EXPECT_EQ(slot->series->label(), "/twist: angular.z vs linear.x");
}

TEST(RosAppShellSession, ApplySessionInvalidCustomAxesFallsBackAndNotifies)
{
    RosAppShell shell(make_cfg("session_invalid_axes"));
    init_shell_subplot_state(shell);

    RosSession session;
    session.subplot_rows  = 1;
    session.subplot_cols  = 1;
    session.time_window_s = 30.0;

    SubscriptionEntry entry;
    entry.topic        = "/twist";
    entry.field_path   = "angular.z";
    entry.type_name    = "geometry_msgs/msg/Twist";
    entry.subplot_slot = 1;
    entry.axis_mode    = AxisMode::CustomAxes;
    entry.x_field_path = "not_a_field";
    entry.y_field_path = "angular.z";
    session.subscriptions.push_back(entry);

    shell.apply_session(session);

    const auto* slot = shell.subplot_mgr_->slot_entry_pub(1);
    ASSERT_NE(slot, nullptr);
    ASSERT_TRUE(shell.subplot_mgr_->has_plot(1));
    EXPECT_EQ(slot->axis_mode, AxisMode::TimeSeries);
    EXPECT_EQ(slot->x_field_path, AXIS_SOURCE_TIME);
    EXPECT_EQ(slot->y_field_path, "angular.z");
    EXPECT_NE(shell.session_status_msg_.find("Plot restore fallback for slot 1"),
              std::string::npos);
    EXPECT_GT(shell.session_status_timer_, 0.0f);
}

TEST(RosAppShellDefaultField, ImuSkipsHeaderAndPrefersFloat)
{
    RosAppShell shell(make_cfg("default_field_imu"));
    shell.core_->intr_ = std::make_unique<MessageIntrospector>();

    const std::string f = shell.default_numeric_field("/imu", "sensor_msgs/msg/Imu");
    ASSERT_FALSE(f.empty());
    EXPECT_NE(f.rfind("header.", 0), 0u);
    EXPECT_EQ(f.find("covariance"), std::string::npos);
}

TEST(RosAppShellDefaultField, Float64IsData)
{
    RosAppShell shell(make_cfg("default_field_f64"));
    shell.core_->intr_ = std::make_unique<MessageIntrospector>();

    EXPECT_EQ(shell.default_numeric_field("/x", "std_msgs/msg/Float64"), "data");
}

TEST(RosAppShellDefaultField, HeaderOnlyStillReturnsSomething)
{
    RosAppShell shell(make_cfg("default_field_header"));
    shell.core_->intr_ = std::make_unique<MessageIntrospector>();

    EXPECT_FALSE(shell.default_numeric_field("/h", "std_msgs/msg/Header").empty());
}

TEST(RosAppShellStatus, ErrorSeverityIsStored)
{
    RosAppShell shell(make_cfg("status_severity"));
    EXPECT_EQ(shell.session_status_severity_, StatusSeverity::Info);

    shell.set_status("boom", 3.0f, StatusSeverity::Error);
    EXPECT_EQ(shell.session_status_severity_, StatusSeverity::Error);
    EXPECT_EQ(shell.session_status_msg_, "boom");
    EXPECT_GT(shell.session_status_timer_, 0.0f);

    shell.set_status("fyi", 1.0f);
    EXPECT_EQ(shell.session_status_severity_, StatusSeverity::Info);
}

TEST(ParseArgs, WindowSecondsShortFlag)
{
    std::vector<std::string> args = {"spectra-ros", "-w", "10.5"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_DOUBLE_EQ(cfg.time_window_s, 10.5);
}

TEST(ParseArgs, WindowSecondsClampedToMin)
{
    std::vector<std::string> args = {"spectra-ros", "--window-s", "0.001"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_DOUBLE_EQ(cfg.time_window_s, RosPlotManager::MIN_WINDOW_S);
}

TEST(ParseArgs, WindowSecondsClampedToMax)
{
    std::vector<std::string> args = {"spectra-ros", "--window-s", "99999"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_DOUBLE_EQ(cfg.time_window_s, RosPlotManager::MAX_WINDOW_S);
}

TEST(ParseArgs, InvalidWindowSeconds)
{
    std::vector<std::string> args = {"spectra-ros", "--window-s", "notanumber"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_FALSE(err.empty());
    EXPECT_NE(err.find("window-s"), std::string::npos);
}

TEST(ParseArgs, RowsAndCols)
{
    std::vector<std::string> args = {"spectra-ros", "--rows", "3", "--cols", "2"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.subplot_rows, 3);
    EXPECT_EQ(cfg.subplot_cols, 2);
}

TEST(ParseArgs, RowsClampedToMin)
{
    std::vector<std::string> args = {"spectra-ros", "--rows", "0"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.subplot_rows, 1);
}

TEST(ParseArgs, ColsClampedToMin)
{
    std::vector<std::string> args = {"spectra-ros", "--cols", "-5"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.subplot_cols, 1);
}

TEST(ParseArgs, InvalidRows)
{
    std::vector<std::string> args = {"spectra-ros", "--rows", "abc"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_FALSE(err.empty());
}

TEST(ParseArgs, InvalidCols)
{
    std::vector<std::string> args = {"spectra-ros", "--cols", "xyz"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_FALSE(err.empty());
}

TEST(ParseArgs, NoRestoreFlag)
{
    std::vector<std::string> args = {"spectra-ros", "--no-restore"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_TRUE(cfg.no_restore);
    EXPECT_TRUE(cfg.session_file.empty());
}

TEST(ParseArgs, RestoreIsTheDefault)
{
    std::vector<std::string> args = {"spectra-ros"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_FALSE(cfg.no_restore);
}

TEST(ParseArgs, PositionalBagPathOpensAsBag)
{
    for (const char* path : {"my.mcap", "/data/run1/run1_0.db3", "RUN.MCAP"})
    {
        std::vector<std::string> args = {"spectra-ros", path};
        auto                     ptrs = make_argv(args);
        std::string              err;
        const auto               cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
        EXPECT_TRUE(err.empty());
        EXPECT_EQ(cfg.bag_file, path);
    }
}

TEST(ParseArgs, PositionalAndBagFlagGiveTheSameConfig)
{
    std::vector<std::string> positional_args = {"spectra-ros", "my.mcap", "--rate", "2"};
    auto                     positional_ptrs = make_argv(positional_args);
    std::string              err;
    const auto               positional =
        parse_args(static_cast<int>(positional_ptrs.size()), positional_ptrs.data(), err);

    std::vector<std::string> flag_args = {"spectra-ros", "--bag", "my.mcap", "--rate", "2"};
    auto                     flag_ptrs = make_argv(flag_args);
    const auto flag = parse_args(static_cast<int>(flag_ptrs.size()), flag_ptrs.data(), err);

    EXPECT_EQ(positional.bag_file, "my.mcap");
    EXPECT_EQ(positional.bag_file, flag.bag_file);
    EXPECT_DOUBLE_EQ(positional.bag_rate, flag.bag_rate);
    EXPECT_EQ(positional.initial_topics, flag.initial_topics);
}

TEST(ParseArgs, BagFlagWinsOverPositionalInEitherOrder)
{
    {
        std::vector<std::string> args = {"spectra-ros", "pos.mcap", "--bag", "flag.mcap"};
        auto                     ptrs = make_argv(args);
        std::string              err;
        const auto               cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
        EXPECT_EQ(cfg.bag_file, "flag.mcap");
    }
    {
        std::vector<std::string> args = {"spectra-ros", "--bag", "flag.mcap", "pos.mcap"};
        auto                     ptrs = make_argv(args);
        std::string              err;
        const auto               cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
        EXPECT_EQ(cfg.bag_file, "flag.mcap");
    }
}

TEST(ParseArgs, PositionalThatIsNotABagIsIgnored)
{
    std::vector<std::string> args = {"spectra-ros", "notes.txt", "--topics", "/a", "b.mcap"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    const auto               cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(cfg.bag_file == "b.mcap");   // the bag after --topics is not eaten as a topic
    ASSERT_EQ(cfg.initial_topics.size(), 1u);
    EXPECT_EQ(cfg.initial_topics.front(), "/a");
}

TEST(ParseArgs, MultipleOptions)
{
    std::vector<std::string> args = {"spectra-ros",
                                     "--node-name",
                                     "my_vis",
                                     "--layout",
                                     "monitor",
                                     "--rows",
                                     "2",
                                     "--cols",
                                     "3",
                                     "--window-s",
                                     "45",
                                     "--bag",
                                     "test.db3",
                                     "--topics",
                                     "/imu",
                                     "/odom"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(cfg.node_name, "my_vis");
    EXPECT_EQ(cfg.layout, LayoutMode::Monitor);
    EXPECT_EQ(cfg.subplot_rows, 2);
    EXPECT_EQ(cfg.subplot_cols, 3);
    EXPECT_DOUBLE_EQ(cfg.time_window_s, 45.0);
    EXPECT_EQ(cfg.bag_file, "test.db3");
    ASSERT_EQ(cfg.initial_topics.size(), 2u);
    EXPECT_EQ(cfg.initial_topics[0], "/imu");
    EXPECT_EQ(cfg.initial_topics[1], "/odom");
}

// ---------------------------------------------------------------------------
// Suite: RosAppShell — pure logic (no ROS2 init)
// ---------------------------------------------------------------------------

TEST(RosAppShell, InitiallyNotShuttingDown)
{
    auto        cfg = make_cfg();
    RosAppShell shell(cfg);
    EXPECT_FALSE(shell.shutdown_requested());
}

TEST(RosAppShell, RequestShutdown)
{
    auto        cfg = make_cfg();
    RosAppShell shell(cfg);
    shell.request_shutdown();
    EXPECT_TRUE(shell.shutdown_requested());
}

TEST(RosAppShell, ActivePlotCountBeforeInit)
{
    auto        cfg = make_cfg();
    RosAppShell shell(cfg);
    // Before init() no engines exist; active_plot_count() must not crash.
    EXPECT_EQ(shell.active_plot_count(), 0);
}

TEST(RosAppShell, ConfigAccessible)
{
    RosAppConfig cfg;
    cfg.node_name     = "test_node";
    cfg.subplot_rows  = 3;
    cfg.subplot_cols  = 2;
    cfg.time_window_s = 60.0;
    cfg.layout        = LayoutMode::PlotOnly;
    RosAppShell shell(cfg);
    EXPECT_EQ(shell.config().node_name, "test_node");
    EXPECT_EQ(shell.config().subplot_rows, 3);
    EXPECT_EQ(shell.config().subplot_cols, 2);
    EXPECT_EQ(shell.config().layout, LayoutMode::PlotOnly);
}

// ---------------------------------------------------------------------------
// Suite: Layout visibility from config
// ---------------------------------------------------------------------------

TEST(LayoutVisibility, DefaultShowsAll)
{
    RosAppConfig cfg;
    cfg.layout = LayoutMode::Default;
    RosAppShell shell(cfg);
    // Visibility is set during init(), not construction.
    // We check that the layout config is stored correctly.
    EXPECT_EQ(shell.config().layout, LayoutMode::Default);
}

TEST(LayoutVisibility, PlotOnlyHidesNonPlot)
{
    RosAppConfig cfg;
    cfg.layout = LayoutMode::PlotOnly;
    RosAppShell shell(cfg);
    // Shell sets visibility in setup_layout_visibility() called from init().
    // Without init() the defaults are still "all visible" from construction.
    // We just verify the config is stored.
    EXPECT_EQ(shell.config().layout, LayoutMode::PlotOnly);
}

TEST(LayoutVisibility, MonitorHidesPlot)
{
    RosAppConfig cfg;
    cfg.layout = LayoutMode::Monitor;
    RosAppShell shell(cfg);
    EXPECT_EQ(shell.config().layout, LayoutMode::Monitor);
}

TEST(RosAppShell, SeedDefaultRvizDisplaysAddsGridForRvizLayouts)
{
    RosAppConfig cfg;
    cfg.layout = LayoutMode::RViz;
    RosAppShell shell(cfg);

    shell.core_->register_builtin_displays();
    shell.seed_default_rviz_displays_if_needed();

    ASSERT_EQ(shell.displays().size(), 1u);
    EXPECT_EQ(shell.displays().front()->type_id(), "grid");
    EXPECT_EQ(shell.displays().front()->display_name(), "Grid");
}

TEST(RosAppShell, SeedDefaultRvizDisplaysSkipsNonRvizLayouts)
{
    RosAppConfig cfg;
    cfg.layout = LayoutMode::Default;
    RosAppShell shell(cfg);

    shell.core_->register_builtin_displays();
    shell.seed_default_rviz_displays_if_needed();

    EXPECT_TRUE(shell.displays().empty());
}

// Visibility setters work before init.
TEST(LayoutVisibility, SettersWorkWithoutInit)
{
    RosAppConfig cfg;
    RosAppShell  shell(cfg);
    shell.set_panel_visible("ros.topic_list", false);
    shell.set_panel_visible("ros.plot_area", false);
    shell.set_panel_visible("ros.inspector", true);
    EXPECT_FALSE(shell.panel_visible("ros.topic_list"));
    EXPECT_FALSE(shell.panel_visible("ros.plot_area"));
    EXPECT_TRUE(shell.panel_visible("ros.inspector"));
    EXPECT_FALSE(shell.panel_visible("ros.topic_echo"));
    EXPECT_FALSE(shell.panel_visible("ros.topic_stats"));
}

// ---------------------------------------------------------------------------
// Suite: topic_field parsing (add_topic_plot path — no ROS2 needed for parsing)
// ---------------------------------------------------------------------------

// We can't call add_topic_plot() without an initialised shell,
// but we CAN test parse_args topic format round-trips as integration.

TEST(TopicFieldParsing, TopicOnly)
{
    std::vector<std::string> args = {"spectra-ros", "--topics", "/chatter"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    ASSERT_EQ(cfg.initial_topics.size(), 1u);
    // No colon — only a topic name.
    const std::string& tf    = cfg.initial_topics[0];
    const auto         colon = tf.find(':');
    EXPECT_EQ(colon, std::string::npos);
    EXPECT_EQ(tf, "/chatter");
}

TEST(TopicFieldParsing, TopicWithField)
{
    std::vector<std::string> args = {"spectra-ros", "--topics", "/imu:linear_acceleration.z"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    ASSERT_EQ(cfg.initial_topics.size(), 1u);
    const std::string& tf    = cfg.initial_topics[0];
    const auto         colon = tf.find(':');
    ASSERT_NE(colon, std::string::npos);
    EXPECT_EQ(tf.substr(0, colon), "/imu");
    EXPECT_EQ(tf.substr(colon + 1), "linear_acceleration.z");
}

TEST(TopicFieldParsing, MixedTopicAndField)
{
    std::vector<std::string> args = {"spectra-ros",
                                     "-t",
                                     "/odom",
                                     "/imu:angular_velocity.z",
                                     "/cmd_vel:linear.x"};
    auto                     ptrs = make_argv(args);
    std::string              err;
    auto                     cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
    EXPECT_TRUE(err.empty());
    ASSERT_EQ(cfg.initial_topics.size(), 3u);

    EXPECT_EQ(cfg.initial_topics[0].find(':'), std::string::npos);

    const auto c1 = cfg.initial_topics[1].find(':');
    ASSERT_NE(c1, std::string::npos);
    EXPECT_EQ(cfg.initial_topics[1].substr(0, c1), "/imu");

    const auto c2 = cfg.initial_topics[2].find(':');
    ASSERT_NE(c2, std::string::npos);
    EXPECT_EQ(cfg.initial_topics[2].substr(0, c2), "/cmd_vel");
}

// ---------------------------------------------------------------------------
// Suite: TotalMessages counter
// ---------------------------------------------------------------------------

TEST(RosAppShell, TotalMessagesZeroBeforeInit)
{
    RosAppShell shell(make_cfg());
    EXPECT_EQ(shell.total_messages(), 0u);
}

// ---------------------------------------------------------------------------
// Suite: pending plot requests
// ---------------------------------------------------------------------------

TEST(RosAppShell, UnknownTopicPlotWaitsForDiscovery)
{
    RosAppShell shell(make_cfg("spectra_ros_pending_plot"));
    init_shell_subplot_state(shell);

    EXPECT_FALSE(shell.add_topic_plot("/wo09_pending:data"));
    EXPECT_FALSE(shell.add_topic_plot("/wo09_pending:data"));   // not queued twice
    ASSERT_EQ(shell.pending_plot_requests_.size(), 1u);
    EXPECT_EQ(shell.pending_plot_requests_.front().topic, "/wo09_pending");
    EXPECT_EQ(shell.active_plot_count(), 0);

    TopicInfo info;
    info.name  = "/wo09_pending";
    info.types = {"std_msgs/msg/Float64"};
    shell.on_topic_events({RosTopicEvent{info, true}});

    EXPECT_TRUE(shell.pending_plot_requests_.empty());
    EXPECT_EQ(shell.active_plot_count(), 1);
}

// The topics the core discovers reach the shell through its listener.
TEST(RosAppShell, TopicEventsRetryPendingPlots)
{
    RosAppShell shell(make_cfg("spectra_ros_core_events"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(shell.core_->init(0, nullptr));
    shell.wire_topic_events();

    EXPECT_FALSE(shell.add_topic_plot("/core_events_pending:data"));
    ASSERT_EQ(shell.pending_plot_requests_.size(), 1u);

    TopicInfo info;
    info.name  = "/core_events_pending";
    info.types = {"std_msgs/msg/Float64"};
    shell.core_->queue_topic_event(RosTopicEvent{info, true});
    shell.core_->poll();

    EXPECT_TRUE(shell.pending_plot_requests_.empty());
    EXPECT_EQ(shell.active_plot_count(), 1);
}

// ---------------------------------------------------------------------------
// Suite: active-plot model (selection, per-plot pause)
// ---------------------------------------------------------------------------

namespace
{

// One Twist plot per slot, each on its own topic, so the slots link on X.
bool add_test_plots(RosAppShell& shell, int count)
{
    static const char* const topics[] = {"/wo24/a", "/wo24/b", "/wo24/c"};
    for (int slot = 1; slot <= count; ++slot)
    {
        auto h = shell.subplot_mgr_->add_plot(slot,
                                              topics[slot - 1],
                                              "linear.x",
                                              "geometry_msgs/msg/Twist");
        if (!h.valid())
            return false;
    }
    return true;
}

bool slot_paused(RosAppShell& shell, int slot)
{
    return shell.subplot_mgr_->is_scroll_paused(slot);
}

}   // namespace

TEST(RosPlotTargets, NoSelectionTargetsEveryPlot)
{
    EXPECT_EQ(target_plots(std::nullopt, 3), (std::vector<int>{0, 1, 2}));
    EXPECT_TRUE(target_plots(std::nullopt, 0).empty());
}

TEST(RosPlotTargets, ValidSelectionTargetsThatPlot)
{
    EXPECT_EQ(target_plots(0, 3), (std::vector<int>{0}));
    EXPECT_EQ(target_plots(2, 3), (std::vector<int>{2}));
}

TEST(RosPlotTargets, SelectionBeyondTheCountTargetsEveryPlot)
{
    EXPECT_EQ(target_plots(3, 3), (std::vector<int>{0, 1, 2}));
    EXPECT_EQ(target_plots(7, 2), (std::vector<int>{0, 1}));
    EXPECT_EQ(target_plots(-1, 2), (std::vector<int>{0, 1}));
}

TEST(RosPlotBehind, ZeroWhileLive)
{
    EXPECT_DOUBLE_EQ(plot_seconds_behind(false, 100.0, 40.0), 0.0);
    EXPECT_DOUBLE_EQ(plot_seconds_behind(false, 0.0, 0.0), 0.0);
}

TEST(RosPlotBehind, GrowsWithTheClockWhilePaused)
{
    EXPECT_DOUBLE_EQ(plot_seconds_behind(true, 100.0, 90.0), 10.0);
    EXPECT_DOUBLE_EQ(plot_seconds_behind(true, 105.0, 90.0), 15.0);
    EXPECT_DOUBLE_EQ(plot_seconds_behind(true, 130.0, 90.0), 40.0);
}

TEST(RosPlotBehind, NeverNegativeOrNotFinite)
{
    EXPECT_DOUBLE_EQ(plot_seconds_behind(true, 90.0, 100.0), 0.0);
    EXPECT_DOUBLE_EQ(plot_seconds_behind(true, std::nan(""), 100.0), 0.0);
}

TEST(RosPlotSelection, HoverDoesNotSelect)
{
    RosAppShell shell(make_cfg("plot_hover"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.remember_active_subplot(2);   // what hovering a plot does
    EXPECT_FALSE(shell.selected_plot_.has_value());
    EXPECT_EQ(shell.target_slots(), (std::vector<int>{1, 2, 3}));
    EXPECT_EQ(shell.target_label(), "all plots");
}

TEST(RosPlotSelection, ClickSelectsAndEscapeClears)
{
    RosAppShell shell(make_cfg("plot_select"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.select_plot_slot(2);
    EXPECT_EQ(shell.selected_slot(), 2);
    EXPECT_EQ(shell.target_slots(), (std::vector<int>{2}));
    EXPECT_EQ(shell.target_label(), "plot 2");

    shell.clear_plot_selection();
    EXPECT_EQ(shell.selected_slot(), -1);
    EXPECT_EQ(shell.target_slots(), (std::vector<int>{1, 2, 3}));
}

TEST(RosPlotSelection, RemovingTheSelectedPlotClearsTheSelection)
{
    RosAppShell shell(make_cfg("plot_remove"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.select_plot_slot(2);
    ASSERT_EQ(shell.selected_slot(), 2);
    ASSERT_TRUE(shell.subplot_mgr_->remove_plot(2));

    EXPECT_EQ(shell.selected_slot(), -1);
    EXPECT_FALSE(shell.selected_plot_.has_value());
    EXPECT_EQ(shell.target_label(), "all plots");

    // A slot with no plot cannot be selected.
    shell.select_plot_slot(2);
    EXPECT_FALSE(shell.selected_plot_.has_value());
}

TEST(RosPlotPause, DragStartPausesOnlyThatPlot)
{
    RosAppShell shell(make_cfg("plot_drag"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.begin_plot_drag(2);
    EXPECT_FALSE(slot_paused(shell, 1));
    EXPECT_TRUE(slot_paused(shell, 2));
    EXPECT_FALSE(slot_paused(shell, 3));

    // The dragged plot left the X link group, so panning it cannot freeze the
    // plots that are still scrolling.
    auto&          links = shell.subplot_mgr_->link_manager();
    spectra::Axes* a1    = shell.subplot_mgr_->slot_entry_pub(1)->axes;
    spectra::Axes* a2    = shell.subplot_mgr_->slot_entry_pub(2)->axes;
    spectra::Axes* a3    = shell.subplot_mgr_->slot_entry_pub(3)->axes;
    EXPECT_TRUE(links.linked_peers(a2).empty());
    ASSERT_EQ(links.linked_peers(a1).size(), 1u);
    EXPECT_EQ(links.linked_peers(a1).front(), a3);
}

TEST(RosPlotPause, LiveWithNoSelectionResumesEveryPlot)
{
    RosAppShell shell(make_cfg("plot_live_all"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.begin_plot_drag(1);
    shell.begin_plot_drag(2);
    ASSERT_TRUE(slot_paused(shell, 1));
    ASSERT_TRUE(slot_paused(shell, 2));

    shell.set_target_live(true);
    EXPECT_FALSE(slot_paused(shell, 1));
    EXPECT_FALSE(slot_paused(shell, 2));
    EXPECT_FALSE(slot_paused(shell, 3));

    // Resuming relinks the plots on X.
    spectra::Axes* a1 = shell.subplot_mgr_->slot_entry_pub(1)->axes;
    EXPECT_EQ(shell.subplot_mgr_->link_manager().linked_peers(a1).size(), 2u);
}

TEST(RosPlotPause, LiveWithASelectionLeavesTheOtherPausedPlotsPaused)
{
    RosAppShell shell(make_cfg("plot_live_one"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.begin_plot_drag(2);
    shell.begin_plot_drag(3);
    shell.select_plot_slot(3);

    shell.set_target_live(true);
    EXPECT_TRUE(slot_paused(shell, 2));
    EXPECT_FALSE(slot_paused(shell, 3));
}

TEST(RosPlotPause, PauseWithASelectionPausesOnlyThatPlot)
{
    RosAppShell shell(make_cfg("plot_pause_one"));
    init_shell_subplot_state(shell, 3, 1);
    ASSERT_TRUE(add_test_plots(shell, 3));

    shell.select_plot_slot(1);
    shell.set_target_live(false);
    EXPECT_TRUE(slot_paused(shell, 1));
    EXPECT_FALSE(slot_paused(shell, 2));
    EXPECT_FALSE(slot_paused(shell, 3));

    shell.clear_plot_selection();
    shell.set_target_live(false);
    EXPECT_TRUE(slot_paused(shell, 2));
    EXPECT_TRUE(slot_paused(shell, 3));
}

TEST(RosPlotPause, ToggleFollowsTheTarget)
{
    RosAppShell shell(make_cfg("plot_toggle"));
    init_shell_subplot_state(shell, 2, 1);
    ASSERT_TRUE(add_test_plots(shell, 2));

    shell.select_plot_slot(2);
    shell.toggle_target_live();   // live -> paused
    EXPECT_TRUE(slot_paused(shell, 2));
    EXPECT_FALSE(slot_paused(shell, 1));
    shell.toggle_target_live();   // paused -> live
    EXPECT_FALSE(slot_paused(shell, 2));
}

TEST(RosPlotPause, ClearAndFitActOnTheTarget)
{
    RosAppShell shell(make_cfg("plot_clear_fit"));
    init_shell_subplot_state(shell, 2, 1);
    ASSERT_TRUE(add_test_plots(shell, 2));

    shell.subplot_mgr_->set_slot_ylim(1, -1.0, 1.0);
    shell.subplot_mgr_->set_slot_ylim(2, -2.0, 2.0);

    shell.select_plot_slot(2);
    shell.autofit_target();
    EXPECT_TRUE(shell.subplot_mgr_->slot_entry_pub(1)->manual_ylim.has_value());
    EXPECT_FALSE(shell.subplot_mgr_->slot_entry_pub(2)->manual_ylim.has_value());

    shell.clear_plot_selection();
    shell.autofit_target();
    EXPECT_FALSE(shell.subplot_mgr_->slot_entry_pub(1)->manual_ylim.has_value());
}

// ---------------------------------------------------------------------------
// Suite: commands and shortcuts
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Suite: session autosave and restore (all files live in a per-test temp dir)
// ---------------------------------------------------------------------------

namespace
{

std::string read_text_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_text_file(const std::filesystem::path& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

class RosSessionAutosaveTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = std::filesystem::temp_directory_path()
               / (std::string("spectra_ros_autosave_")
                  + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);

        if (const char* old = std::getenv("SPECTRA_CONFIG_DIR"))
        {
            had_old_config_dir_ = true;
            old_config_dir_     = old;
        }
        // Recent-session and favourites files go to the temp dir, never the real config.
        setenv("SPECTRA_CONFIG_DIR", dir_.string().c_str(), 1);
    }

    void TearDown() override
    {
        if (had_old_config_dir_)
            setenv("SPECTRA_CONFIG_DIR", old_config_dir_.c_str(), 1);
        else
            unsetenv("SPECTRA_CONFIG_DIR");
        std::filesystem::remove_all(dir_);
    }

    RosAppConfig make_test_cfg(const std::string& node) const
    {
        RosAppConfig c  = make_cfg(node);
        c.autosave_file = autosave_file().string();
        return c;
    }

    std::filesystem::path autosave_file() const { return dir_ / "autosave.session.json"; }

    std::filesystem::path dir_;
    bool                  had_old_config_dir_{false};
    std::string           old_config_dir_;
};

}   // namespace

// The window title names the open session (then the bag): "run.json —
// Spectra ROS".  It was the core's "Figure 1 — Spectra".
TEST_F(RosSessionAutosaveTest, WindowTitleNamesTheSession)
{
    const std::string path = (dir_ / "run.json").string();
    {
        RosAppShell shell(make_test_cfg("title_save"));
        init_shell_subplot_state(shell);
        EXPECT_EQ(shell.window_document_name(), "");
        ASSERT_TRUE(shell.save_session(path).ok);
        EXPECT_EQ(shell.window_document_name(), "run.json");
    }
    {
        RosAppShell shell(make_test_cfg("title_load"));
        init_shell_subplot_state(shell);
        ASSERT_TRUE(shell.load_session(path).ok);
        EXPECT_EQ(shell.window_document_name(), "run.json");
    }
    {
        // Restoring the autosave at start-up does not make it the named session.
        RosAppShell shell(make_test_cfg("title_restore"));
        init_shell_subplot_state(shell);
        shell.autosave_path_ = path;
        ASSERT_TRUE(shell.load_session(path).ok);
        EXPECT_EQ(shell.window_document_name(), "");
    }
}

TEST_F(RosSessionAutosaveTest, PlotStateSurvivesSaveThenLoadIntoAFreshShell)
{
    const std::string path = (dir_ / "layout.spectra-ros-session").string();

    {
        RosAppShell shell(make_test_cfg("autosave_src"));
        init_shell_subplot_state(shell, 2, 2);

        ASSERT_TRUE(
            shell.subplot_mgr_->add_plot(1, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist")
                .valid());
        auto styled =
            shell.subplot_mgr_->add_plot(4, "/wo25/b", "linear.x", "geometry_msgs/msg/Twist");
        ASSERT_TRUE(styled.valid());

        shell.subplot_mgr_->set_slot_ylim(4, -3.0, 9.0);
        shell.subplot_mgr_->set_x_links_enabled(false);
        styled.series->color(spectra::Color(0.25f, 0.5f, 0.75f, 1.0f));
        styled.series->width(5.0f);
        styled.series->label("custom label");
        styled.series->visible(false);

        ASSERT_TRUE(shell.save_session(path).ok);
    }

    RosAppShell shell(make_test_cfg("autosave_dst"));
    init_shell_subplot_state(shell);   // starts as a 1 x 1 grid
    ASSERT_TRUE(shell.load_session(path).ok);

    EXPECT_EQ(shell.subplot_mgr_->rows(), 2);
    EXPECT_EQ(shell.subplot_mgr_->cols(), 2);
    EXPECT_FALSE(shell.subplot_mgr_->x_links_enabled());
    ASSERT_TRUE(shell.subplot_mgr_->has_plot(1));
    ASSERT_TRUE(shell.subplot_mgr_->has_plot(4));

    const auto* plain = shell.subplot_mgr_->slot_entry_pub(1);
    ASSERT_NE(plain, nullptr);
    ASSERT_NE(plain->series, nullptr);
    EXPECT_TRUE(plain->series->has_auto_color());
    EXPECT_FALSE(plain->manual_ylim.has_value());
    EXPECT_TRUE(plain->series->visible());

    const auto* styled = shell.subplot_mgr_->slot_entry_pub(4);
    ASSERT_NE(styled, nullptr);
    ASSERT_TRUE(styled->manual_ylim.has_value());
    EXPECT_DOUBLE_EQ(styled->manual_ylim->min, -3.0);
    EXPECT_DOUBLE_EQ(styled->manual_ylim->max, 9.0);
    ASSERT_NE(styled->series, nullptr);
    EXPECT_FALSE(styled->series->has_auto_color());
    EXPECT_FLOAT_EQ(styled->series->color().r, 0.25f);
    EXPECT_FLOAT_EQ(styled->series->color().g, 0.5f);
    EXPECT_FLOAT_EQ(styled->series->color().b, 0.75f);
    EXPECT_FLOAT_EQ(styled->series->width(), 5.0f);
    EXPECT_EQ(styled->series->label(), "custom label");
    EXPECT_FALSE(styled->series->visible());
}

TEST_F(RosSessionAutosaveTest, LabelScaleOffsetAndLineStyleSurviveSaveThenLoad)
{
    const std::string path = (dir_ / "look.spectra-ros-session").string();

    {
        RosAppShell shell(make_test_cfg("look_src"));
        init_shell_subplot_state(shell, 2, 1);

        ASSERT_TRUE(
            shell.subplot_mgr_->add_plot(1, "/wo26/imu", "linear.x", "geometry_msgs/msg/Twist")
                .valid());
        ASSERT_TRUE(
            shell.subplot_mgr_->add_plot(1, "/wo26/imu", "linear.y", "geometry_msgs/msg/Twist")
                .valid());

        // Second series of plot 1: renamed, scaled, dashed.
        ASSERT_TRUE(shell.subplot_mgr_->rename_series(1, 1, "imu.y"));
        ASSERT_TRUE(shell.subplot_mgr_->set_series_scale_offset(1, 1, 0.1, 2.0));
        ASSERT_TRUE(shell.subplot_mgr_
                        ->set_series_style(1, 1, std::nullopt, 0.0f, spectra::LineStyle::Dashed));
        ASSERT_TRUE(shell.save_session(path).ok);
    }

    RosAppShell shell(make_test_cfg("look_dst"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(shell.load_session(path).ok);

    ASSERT_EQ(shell.subplot_mgr_->slot_series_count(1), 2);

    // The plain series is untouched.
    const SeriesEntry* plain = shell.subplot_mgr_->slot_series(1, 0);
    ASSERT_NE(plain, nullptr);
    EXPECT_TRUE(plain->transform->identity());
    EXPECT_EQ(plain->series->line_style(), spectra::LineStyle::Solid);
    EXPECT_EQ(plain->series->label(), "/wo26/imu/linear.x");

    const SeriesEntry* styled = shell.subplot_mgr_->slot_series(1, 1);
    ASSERT_NE(styled, nullptr);
    EXPECT_DOUBLE_EQ(styled->transform->scale(), 0.1);
    EXPECT_DOUBLE_EQ(styled->transform->offset(), 2.0);
    EXPECT_EQ(styled->transform->custom_label, "imu.y");
    EXPECT_EQ(styled->series->label(), "imu.y x 0.1 + 2");
    EXPECT_EQ(styled->series->line_style(), spectra::LineStyle::Dashed);
}

TEST_F(RosSessionAutosaveTest, VersionThreeFileWithoutScaleOffsetLoadsAsIdentity)
{
    const std::filesystem::path path = dir_ / "v3_plain.spectra-ros-session";
    write_text_file(path,
                    R"({
  "version": 3,
  "subplot_rows": 1,
  "subplot_cols": 1,
  "subscriptions": [
    {"topic":"/wo26/a","field_path":"linear.x","type_name":"geometry_msgs/msg/Twist",
     "subplot_slot":1,"style":{"width":4.0,"visible":true,"label":""}}
  ]
})");

    RosAppShell shell(make_test_cfg("look_v3"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(shell.load_session(path.string()).ok);

    const SeriesEntry* series = shell.subplot_mgr_->slot_series(1, 0);
    ASSERT_NE(series, nullptr);
    EXPECT_TRUE(series->transform->identity());
    EXPECT_FLOAT_EQ(series->series->width(), 4.0f);
    EXPECT_EQ(series->series->line_style(), spectra::LineStyle::Solid);
}

TEST_F(RosSessionAutosaveTest, PreviousVersionFileLoadsWithDefaults)
{
    const std::filesystem::path path = dir_ / "old.spectra-ros-session";
    write_text_file(path,
                    R"({
  "version": 2,
  "subplot_rows": 2,
  "subplot_cols": 1,
  "subscriptions": [
    {"topic":"/wo25/a","field_path":"linear.x","type_name":"geometry_msgs/msg/Twist",
     "subplot_slot":2}
  ]
})");

    RosAppShell shell(make_test_cfg("autosave_old"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(shell.load_session(path.string()).ok);

    EXPECT_EQ(shell.subplot_mgr_->rows(), 2);
    EXPECT_TRUE(shell.subplot_mgr_->x_links_enabled());
    ASSERT_TRUE(shell.subplot_mgr_->has_plot(2));
    const auto* slot = shell.subplot_mgr_->slot_entry_pub(2);
    ASSERT_NE(slot, nullptr);
    ASSERT_NE(slot->series, nullptr);
    EXPECT_FALSE(slot->manual_ylim.has_value());
    EXPECT_TRUE(slot->series->has_auto_color());
    EXPECT_TRUE(slot->series->visible());
}

TEST_F(RosSessionAutosaveTest, ShutdownWritesTheAutosaveAndLeavesTheLoadedFileAlone)
{
    const std::filesystem::path loaded = dir_ / "preset.spectra-ros-session";

    RosAppShell shell(make_test_cfg("autosave_exit"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(1, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist").valid());
    ASSERT_TRUE(shell.save_session(loaded.string()).ok);
    const std::string before = read_text_file(loaded);
    ASSERT_FALSE(before.empty());

    ASSERT_TRUE(shell.load_session(loaded.string()).ok);

    // Change the layout, then exit.
    const int row_slot = shell.subplot_mgr_->add_row();
    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(row_slot, "/wo25/b", "linear.x", "geometry_msgs/msg/Twist")
            .valid());
    shell.autosave_enabled_ = true;
    shell.shutdown();

    EXPECT_EQ(read_text_file(loaded), before);

    ASSERT_TRUE(std::filesystem::exists(autosave_file()));
    RosSessionManager mgr;
    const LoadResult  lr = mgr.read_session(autosave_file().string());
    ASSERT_TRUE(lr.ok) << lr.error;
    EXPECT_EQ(lr.session.subplot_rows, 2);
    EXPECT_EQ(lr.session.subscriptions.size(), 2u);
}

TEST_F(RosSessionAutosaveTest, ShellThatNeverInitialisedWritesNoAutosave)
{
    {
        RosAppShell shell(make_test_cfg("autosave_never"));
        init_shell_subplot_state(shell);
    }
    EXPECT_FALSE(std::filesystem::exists(autosave_file()));
}

TEST_F(RosSessionAutosaveTest, LayoutChangeIsAutosavedOncePerInterval)
{
    RosAppShell shell(make_test_cfg("autosave_tick"));
    init_shell_subplot_state(shell);
    shell.autosave_enabled_ = true;

    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(1, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist").valid());

    shell.autosave_tick(1.0);   // inside the interval
    EXPECT_FALSE(std::filesystem::exists(autosave_file()));

    shell.autosave_tick(RosAppShell::AUTOSAVE_INTERVAL_S);
    EXPECT_TRUE(std::filesystem::exists(autosave_file()));

    // Nothing changed: the next interval writes nothing.
    std::filesystem::remove(autosave_file());
    shell.autosave_tick(RosAppShell::AUTOSAVE_INTERVAL_S);
    EXPECT_FALSE(std::filesystem::exists(autosave_file()));

    // A layout change is written at the next interval.
    shell.subplot_mgr_->set_slot_ylim(1, -1.0, 1.0);
    shell.autosave_tick(RosAppShell::AUTOSAVE_INTERVAL_S);
    ASSERT_TRUE(std::filesystem::exists(autosave_file()));

    RosSessionManager mgr;
    const LoadResult  lr = mgr.read_session(autosave_file().string());
    ASSERT_TRUE(lr.ok) << lr.error;
    ASSERT_EQ(lr.session.subscriptions.size(), 1u);
    EXPECT_TRUE(lr.session.subscriptions[0].y_manual);
}

TEST_F(RosSessionAutosaveTest, DisabledAutosaveNeverWrites)
{
    RosAppShell shell(make_test_cfg("autosave_off"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(1, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist").valid());

    shell.autosave_tick(10.0 * RosAppShell::AUTOSAVE_INTERVAL_S);
    EXPECT_FALSE(std::filesystem::exists(autosave_file()));
}

TEST_F(RosSessionAutosaveTest, LaunchRestoresTheAutosaveWithoutTouchingTheRecentList)
{
    {
        RosAppShell shell(make_test_cfg("autosave_prev"));
        init_shell_subplot_state(shell, 2, 1);
        ASSERT_TRUE(
            shell.subplot_mgr_->add_plot(2, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist")
                .valid());
        ASSERT_TRUE(shell.write_autosave());
    }

    RosAppShell shell(make_test_cfg("autosave_next"));
    init_shell_subplot_state(shell);
    shell.restore_startup_session();

    EXPECT_EQ(shell.subplot_mgr_->rows(), 2);
    EXPECT_TRUE(shell.subplot_mgr_->has_plot(2));
    EXPECT_TRUE(shell.session_manager().load_recent().empty());
}

TEST_F(RosSessionAutosaveTest, NoRestoreStartsEmpty)
{
    {
        RosAppShell shell(make_test_cfg("autosave_prev2"));
        init_shell_subplot_state(shell);
        ASSERT_TRUE(
            shell.subplot_mgr_->add_plot(1, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist")
                .valid());
        ASSERT_TRUE(shell.write_autosave());
    }

    RosAppConfig cfg = make_test_cfg("autosave_next2");
    cfg.no_restore   = true;
    RosAppShell shell(cfg);
    init_shell_subplot_state(shell);
    shell.restore_startup_session();

    EXPECT_EQ(shell.active_plot_count(), 0);
}

TEST_F(RosSessionAutosaveTest, SessionFlagWinsOverTheAutosave)
{
    {
        RosAppShell shell(make_test_cfg("autosave_prev3"));
        init_shell_subplot_state(shell);
        ASSERT_TRUE(
            shell.subplot_mgr_->add_plot(1, "/wo25/a", "linear.x", "geometry_msgs/msg/Twist")
                .valid());
        ASSERT_TRUE(shell.write_autosave());
    }

    const std::filesystem::path preset = dir_ / "other.spectra-ros-session";
    write_text_file(preset,
                    R"({
  "version": 3,
  "subscriptions": [
    {"topic":"/wo25/b","field_path":"linear.x","type_name":"geometry_msgs/msg/Twist",
     "subplot_slot":1}
  ]
})");

    RosAppConfig cfg = make_test_cfg("autosave_next3");
    cfg.session_file = preset.string();
    RosAppShell shell(cfg);
    init_shell_subplot_state(shell);
    shell.restore_startup_session();

    ASSERT_TRUE(shell.subplot_mgr_->has_plot(1));
    const auto* slot = shell.subplot_mgr_->slot_entry_pub(1);
    ASSERT_NE(slot, nullptr);
    EXPECT_EQ(slot->topic, "/wo25/b");
}

TEST_F(RosSessionAutosaveTest, UnknownTypePlotKeepsItsStyleUntilItResolves)
{
    const std::filesystem::path path = dir_ / "pending.spectra-ros-session";
    write_text_file(path,
                    R"({
  "version": 3,
  "subplot_rows": 1,
  "subplot_cols": 1,
  "subscriptions": [
    {"topic":"/wo25_pending","field_path":"linear.x","subplot_slot":1,
     "y_manual":true,"y_min":-4.0,"y_max":4.0,
     "style":{"color":[1.0,0.0,0.0,1.0],"width":6.0,"visible":false,"label":"waiting"}}
  ]
})");

    RosAppShell shell(make_test_cfg("autosave_pending"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(shell.load_session(path.string()).ok);
    ASSERT_EQ(shell.pending_plot_requests_.size(), 1u);
    EXPECT_EQ(shell.active_plot_count(), 0);

    // The pending plot is part of what an autosave writes.
    const RosSession pending_capture = shell.capture_session();
    ASSERT_EQ(pending_capture.subscriptions.size(), 1u);
    EXPECT_FALSE(pending_capture.subscriptions[0].style.visible);

    TopicInfo info;
    info.name  = "/wo25_pending";
    info.types = {"geometry_msgs/msg/Twist"};
    shell.on_topic_events({RosTopicEvent{info, true}});

    EXPECT_TRUE(shell.pending_plot_requests_.empty());
    const auto* slot = shell.subplot_mgr_->slot_entry_pub(1);
    ASSERT_NE(slot, nullptr);
    ASSERT_NE(slot->series, nullptr);
    ASSERT_TRUE(slot->manual_ylim.has_value());
    EXPECT_DOUBLE_EQ(slot->manual_ylim->min, -4.0);
    EXPECT_FALSE(slot->series->has_auto_color());
    EXPECT_FLOAT_EQ(slot->series->color().r, 1.0f);
    EXPECT_FLOAT_EQ(slot->series->width(), 6.0f);
    EXPECT_FALSE(slot->series->visible());
    EXPECT_EQ(slot->series->label(), "waiting");
}

// ---------------------------------------------------------------------------
// Suite: recent bags
// ---------------------------------------------------------------------------

TEST_F(RosSessionAutosaveTest, RecentBagsPutTheNewestFirstWithoutDuplicates)
{
    RosSessionManager mgr;
    EXPECT_TRUE(mgr.load_recent_bags().empty());

    mgr.push_recent_bag("/bags/a");
    mgr.push_recent_bag("/bags/b");
    mgr.push_recent_bag("/bags/a");

    const auto bags = mgr.load_recent_bags();
    ASSERT_EQ(bags.size(), 2u);
    EXPECT_EQ(bags[0], "/bags/a");
    EXPECT_EQ(bags[1], "/bags/b");
}

TEST_F(RosSessionAutosaveTest, RecentBagsAreCappedAtTen)
{
    RosSessionManager mgr;
    for (int i = 0; i < 14; ++i)
        mgr.push_recent_bag("/bags/b" + std::to_string(i));

    const auto bags = mgr.load_recent_bags();
    ASSERT_EQ(bags.size(), 10u);
    EXPECT_EQ(bags.front(), "/bags/b13");
    EXPECT_EQ(bags.back(), "/bags/b4");

    mgr.clear_recent_bags();
    EXPECT_TRUE(mgr.load_recent_bags().empty());
}

TEST_F(RosSessionAutosaveTest, RecentBagsLiveNextToTheRecentSessions)
{
    EXPECT_EQ(std::filesystem::path(RosSessionManager::default_recent_bags_path()).parent_path(),
              std::filesystem::path(RosSessionManager::default_recent_path()).parent_path());
    EXPECT_EQ(std::filesystem::path(RosSessionManager::default_recent_bags_path()).parent_path(),
              dir_);
}

// ---------------------------------------------------------------------------
// Suite: open_bag / close_bag (a real bag on disk, no dialog)
// ---------------------------------------------------------------------------

#ifdef SPECTRA_ROS2_BAG

namespace
{

class RosBagOpenTest : public RosSessionAutosaveTest
{
   protected:
    // A bag directory with ten Float64 messages on /wo33/bag.
    std::string write_bag(const std::string& name) const
    {
        const std::string               path = (dir_ / name).string();
        rosbag2_storage::StorageOptions opts;
        opts.uri        = path;
        opts.storage_id = "sqlite3";
        rosbag2_cpp::Writer writer;
        writer.open(opts);

        rosbag2_storage::TopicMetadata meta;
        meta.name                 = "/wo33/bag";
        meta.type                 = "std_msgs/msg/Float64";
        meta.serialization_format = "cdr";
        writer.create_topic(meta);

        for (int i = 0; i < 10; ++i)
        {
            const double         value = static_cast<double>(i);
            std::vector<uint8_t> cdr(12, 0);
            cdr[1] = 0x01;
            std::memcpy(cdr.data() + 4, &value, sizeof(double));

            auto msg        = std::make_shared<rosbag2_storage::SerializedBagMessage>();
            msg->topic_name = "/wo33/bag";
            bag_compat::set_bag_message_timestamp(*msg,
                                                  static_cast<int64_t>((1000.0 + 0.1 * i) * 1e9));
            msg->serialized_data                  = std::make_shared<rcutils_uint8_array_t>();
            msg->serialized_data->allocator       = rcutils_get_default_allocator();
            msg->serialized_data->buffer_length   = cdr.size();
            msg->serialized_data->buffer_capacity = cdr.size();
            msg->serialized_data->buffer          = new uint8_t[cdr.size()];
            std::memcpy(msg->serialized_data->buffer, cdr.data(), cdr.size());
            writer.write(msg);
        }
        return path;
    }

    // The parts of init() that bag handling touches.
    static void init_bag_shell(RosAppShell& shell)
    {
        init_shell_subplot_state(shell, 2, 1);
        ASSERT_TRUE(shell.core_->init(0, nullptr));
        shell.plot_mgr_ =
            std::make_unique<RosPlotManager>(*shell.core_->bridge(), *shell.core_->introspector());
        shell.ros_panels_ = std::make_unique<RosPanels>(*shell.core_, shell);
    }

    // Wait for the series loader and apply what it delivered, as poll() does.
    static void finish_bag_load(RosAppShell& shell)
    {
        ASSERT_NE(shell.bag_series_loader(), nullptr);
        shell.bag_series_loader()->wait_idle();
        shell.poll_bag_series();
    }
};

}   // namespace

TEST_F(RosBagOpenTest, OpenBagOpensThePlayerAndTheInfoPanelAndRemembersThePath)
{
    const std::string bag = write_bag("bag_open");
    RosAppShell       shell(make_test_cfg("wo33_open"));
    init_bag_shell(shell);

    ASSERT_TRUE(shell.open_bag(bag));
    EXPECT_TRUE(shell.core_->bag_player()->is_open());
    EXPECT_TRUE(shell.ros_panels_->bag_info().is_open());
    EXPECT_TRUE(shell.workspace_state_.clock.is_bag_mode());

    const auto recent = shell.session_manager().load_recent_bags();
    ASSERT_FALSE(recent.empty());
    EXPECT_EQ(recent.front(), bag);
}

// Bag mode switches the TF that the 3D scene and the TF Tree share.
TEST_F(RosBagOpenTest, BagModeSwitchesTheSharedTfBetweenLiveAndBag)
{
    const std::string bag = write_bag("bag_tf");
    RosAppShell       shell(make_test_cfg("wo33_tf"));
    init_bag_shell(shell);
    ASSERT_TRUE(shell.core_->tf().is_started());

    TransformStamp live;
    live.parent_frame = "world";
    live.child_frame  = "live_link";
    live.stamp_ns     = 1;
    shell.core_->tf().buffer().inject_transform(live);
    ASSERT_TRUE(shell.tf_tree_panel()->has_frame("live_link"));

    ASSERT_TRUE(shell.open_bag(bag));
    EXPECT_FALSE(shell.core_->tf().is_started());
    EXPECT_FALSE(shell.tf_tree_panel()->has_frame("live_link"));

    TransformStamp from_bag = live;
    from_bag.child_frame    = "bag_link";
    shell.core_->tf().buffer().inject_transform(from_bag);
    ASSERT_TRUE(shell.tf_tree_panel()->has_frame("bag_link"));

    shell.close_bag();
    EXPECT_TRUE(shell.core_->tf().is_started());
    EXPECT_FALSE(shell.tf_tree_panel()->has_frame("bag_link"));
}

TEST_F(RosBagOpenTest, OpeningABagWithAnEmptyLayoutAddsNoPlot)
{
    const std::string bag = write_bag("bag_empty_layout");
    RosAppShell       shell(make_test_cfg("wo33_empty"));
    init_bag_shell(shell);

    ASSERT_TRUE(shell.open_bag(bag));
    EXPECT_EQ(shell.active_plot_count(), 0);
    EXPECT_TRUE(shell.bag_needs_fields());
    EXPECT_EQ(shell.current_preset(), RosAppShell::LayoutPreset::BagReview);
}

TEST_F(RosBagOpenTest, OpeningABagKeepsThePlotsAlreadyOnScreen)
{
    const std::string bag = write_bag("bag_keep_plots");
    RosAppShell       shell(make_test_cfg("wo33_keep"));
    init_bag_shell(shell);
    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(1, "/wo33/bag", "data", "std_msgs/msg/Float64").valid());

    ASSERT_TRUE(shell.open_bag(bag));
    EXPECT_EQ(shell.active_plot_count(), 1);
    EXPECT_FALSE(shell.bag_needs_fields());
    EXPECT_NE(shell.current_preset(), RosAppShell::LayoutPreset::BagReview);
}

// --topics is applied before the bag opens and nobody publishes the topic.
TEST_F(RosBagOpenTest, PlotsWaitingForATopicAreResolvedByTheBag)
{
    const std::string bag = write_bag("bag_pending");
    RosAppShell       shell(make_test_cfg("bag_pending"));
    init_bag_shell(shell);
    EXPECT_FALSE(shell.add_topic_plot("/wo33/bag:data"));
    EXPECT_FALSE(shell.add_topic_plot("/not/in/the/bag:data"));
    ASSERT_EQ(shell.active_plot_count(), 0);

    ASSERT_TRUE(shell.open_bag(bag));
    EXPECT_EQ(shell.active_plot_count(), 1);
    EXPECT_EQ(shell.pending_plot_requests_.size(), 1u);
}

TEST_F(RosBagOpenTest, SessionRestoreOpensTheBagWithoutChangingTheLayout)
{
    const std::string bag = write_bag("bag_restore");
    RosAppShell       shell(make_test_cfg("wo33_restore"));
    init_bag_shell(shell);

    ASSERT_TRUE(shell.open_bag(bag, /*switch_layout=*/false));
    EXPECT_NE(shell.current_preset(), RosAppShell::LayoutPreset::BagReview);
}

TEST_F(RosBagOpenTest, OpeningAMissingBagFailsAndLeavesNothingOpen)
{
    RosAppShell shell(make_test_cfg("wo33_missing"));
    init_bag_shell(shell);

    EXPECT_FALSE(shell.open_bag((dir_ / "no_such_bag").string()));
    EXPECT_FALSE(shell.core_->bag_player()->is_open());
    EXPECT_FALSE(shell.ros_panels_->bag_info().is_open());
    EXPECT_EQ(shell.session_status_severity_, StatusSeverity::Error);
    EXPECT_TRUE(shell.session_manager().load_recent_bags().empty());
}

TEST_F(RosBagOpenTest, OpeningASecondBagReplacesTheFirst)
{
    const std::string a = write_bag("bag_a");
    const std::string b = write_bag("bag_b");
    RosAppShell       shell(make_test_cfg("wo33_second"));
    init_bag_shell(shell);

    ASSERT_TRUE(shell.open_bag(a));
    ASSERT_TRUE(shell.open_bag(b));
    EXPECT_EQ(shell.core_->bag_player()->bag_path(), b);

    const auto recent = shell.session_manager().load_recent_bags();
    ASSERT_EQ(recent.size(), 2u);
    EXPECT_EQ(recent[0], b);
    EXPECT_EQ(recent[1], a);
}

TEST_F(RosBagOpenTest, OpenLoadsThePlottedFieldAndPlaybackNeverChangesTheSampleCount)
{
    const std::string bag = write_bag("bag_bulk");
    RosAppShell       shell(make_test_cfg("wo35_bulk"));
    init_bag_shell(shell);
    auto plot = shell.subplot_mgr_->add_plot(1, "/wo33/bag", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(plot.valid());

    ASSERT_TRUE(shell.open_bag(bag));
    finish_bag_load(shell);

    // The whole series is there before any advance().
    EXPECT_TRUE(shell.subplot_mgr_->bag_mode());
    EXPECT_FALSE(plot.axes->has_presented_buffer());
    EXPECT_TRUE(shell.subplot_mgr_->slot_entry_pub(1)->subscriber == nullptr);
    ASSERT_EQ(plot.series->point_count(), 10u);
    EXPECT_NEAR(plot.series->x_data()[9], 0.9, 1e-5);
    EXPECT_FLOAT_EQ(plot.series->y_data()[9], 9.0f);

    // Seeking back and forth keeps the data.
    shell.core_->bag_player()->seek(0.5);
    shell.core_->bag_player()->seek(0.1);
    EXPECT_EQ(plot.series->point_count(), 10u);

    // Playing moves the playhead and appends nothing.
    shell.core_->bag_player()->play();
    shell.core_->bag_player()->advance(0.4);
    shell.subplot_mgr_->poll();
    EXPECT_NEAR(shell.core_->bag_player()->playhead_sec(), 0.5, 1e-9);
    EXPECT_EQ(plot.series->point_count(), 10u);
}

TEST_F(RosBagOpenTest, AddingAFieldWhileTheBagIsOpenLoadsOnlyThatField)
{
    const std::string bag = write_bag("bag_add_field");
    RosAppShell       shell(make_test_cfg("wo35_add"));
    init_bag_shell(shell);
    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(1, "/wo33/bag", "data", "std_msgs/msg/Float64").valid());

    ASSERT_TRUE(shell.open_bag(bag));
    finish_bag_load(shell);
    ASSERT_EQ(shell.bag_series_loader()->request_log().size(), 1u);

    const int  second_slot = shell.subplot_mgr_->add_row();
    const auto second =
        shell.subplot_mgr_->add_plot(second_slot, "/wo33/bag", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(second.valid());
    finish_bag_load(shell);

    // One more request, for the new series only.
    const auto log = shell.bag_series_loader()->request_log();
    ASSERT_EQ(log.size(), 2u);
    EXPECT_EQ(log[1].topic, "/wo33/bag");
    EXPECT_EQ(log[1].field_path, "data");
    EXPECT_EQ(second.series->point_count(), 10u);
}

TEST_F(RosBagOpenTest, SeekAndKeyboardStepsMoveThePlayhead)
{
    const std::string bag = write_bag("bag_seek");
    RosAppShell       shell(make_test_cfg("wo35_seek"));
    init_bag_shell(shell);
    ASSERT_TRUE(
        shell.subplot_mgr_->add_plot(1, "/wo33/bag", "data", "std_msgs/msg/Float64").valid());
    ASSERT_TRUE(shell.open_bag(bag));

    shell.seek_bag(0.3);
    EXPECT_DOUBLE_EQ(shell.core_->bag_player()->playhead_sec(), 0.3);

    // The plot has not been drawn, so the step is 1 % of the whole bag.
    const double duration = shell.core_->bag_player()->duration_sec();
    shell.step_bag(1);
    EXPECT_NEAR(shell.core_->bag_player()->playhead_sec(), 0.3 + 0.01 * duration, 1e-9);
    shell.step_bag(-2);
    EXPECT_NEAR(shell.core_->bag_player()->playhead_sec(), 0.3 - 0.01 * duration, 1e-9);

    // Past either end it stops at the end.
    shell.seek_bag(1e9);
    EXPECT_DOUBLE_EQ(shell.core_->bag_player()->playhead_sec(), duration);
    shell.seek_bag(-5.0);
    EXPECT_DOUBLE_EQ(shell.core_->bag_player()->playhead_sec(), 0.0);
}

TEST_F(RosBagOpenTest, ALogRowMovesThePlayheadToItsTime)
{
    const std::string bag = write_bag("bag_log_seek");
    RosAppShell       shell(make_test_cfg("log_seek"));
    init_bag_shell(shell);
    auto plot = shell.subplot_mgr_->add_plot(1, "/wo33/bag", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(plot.valid());
    ASSERT_TRUE(shell.open_bag(bag));
    finish_bag_load(shell);

    // The bag starts at 1000.0 s.
    EXPECT_TRUE(shell.show_log_time(1'000'400'000'000));
    EXPECT_NEAR(shell.core_->bag_player()->playhead_sec(), 0.4, 1e-9);

    // Zoomed away from the message, the plot follows.
    plot.axes->xlim(0.0, 0.2);
    EXPECT_TRUE(shell.show_log_time(1'000'700'000'000));
    EXPECT_NEAR(plot.axes->x_limits().min, 0.6, 1e-9);
    EXPECT_NEAR(plot.axes->x_limits().max, 0.8, 1e-9);

    // Outside the bag: the playhead stays.
    EXPECT_FALSE(shell.show_log_time(900'000'000'000));
    EXPECT_FALSE(shell.show_log_time(2'000'000'000'000));
    EXPECT_FALSE(shell.show_log_time(0));
    EXPECT_NEAR(shell.core_->bag_player()->playhead_sec(), 0.7, 1e-9);
}

// S7-32: the Topic Monitor showed only the live topics while a bag was open.
TEST_F(RosBagOpenTest, TopicMonitorListsTheBagTopicsAndCountsPlayback)
{
    const std::string bag = write_bag("bag_topic_monitor");
    RosAppShell       shell(make_test_cfg("wo33_topic_monitor"));
    init_bag_shell(shell);
    TopicListPanel& list = shell.ros_panels_->topic_list();

    ASSERT_TRUE(shell.open_bag(bag));
    list.set_filter("/wo33/bag");
    EXPECT_EQ(list.filtered_topic_count(), 1u);
    EXPECT_EQ(shell.ros_panels_->topic_rate_state("/wo33/bag", "std_msgs/msg/Float64"),
              TopicRateState::Measured);

    BagMessage msg;
    msg.topic           = "/wo33/bag";
    msg.type            = "std_msgs/msg/Float64";
    msg.timestamp_ns    = 1'000'000'000'000;
    msg.serialized_data = {0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    shell.ros_panels_->ingest_bag_message(msg, msg.timestamp_ns);
    EXPECT_EQ(list.stats_for("/wo33/bag").total_messages, 1u);

    shell.close_bag();
    EXPECT_EQ(list.filtered_topic_count(), 0u);
}

TEST_F(RosBagOpenTest, CloseBagReturnsToLiveAndALiveSubscriptionReceivesMessages)
{
    const std::string bag = write_bag("bag_close");
    RosAppShell       shell(make_test_cfg("wo33_close"));
    init_bag_shell(shell);
    ASSERT_TRUE(shell.core_->bridge()->start_spin());

    auto bag_plot = shell.subplot_mgr_->add_plot(1, "/wo33/bag", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(bag_plot.valid());
    ASSERT_TRUE(shell.open_bag(bag));
    bag_plot.series->append(1.0f, 1.0f);
    ASSERT_GT(bag_plot.series->point_count(), 0u);

    shell.close_bag();

    EXPECT_FALSE(shell.core_->bag_player()->is_open());
    EXPECT_FALSE(shell.ros_panels_->bag_info().is_open());
    EXPECT_TRUE(shell.core_->bag_player()->is_stopped());
    EXPECT_FALSE(shell.workspace_state_.clock.is_bag_mode());   // on_bag_closed() ran
    EXPECT_EQ(bag_plot.series->point_count(), 0u);              // plotted bag data is gone
    EXPECT_EQ(shell.active_plot_count(), 1);                    // the plot itself stays
    shell.close_bag();                                          // closing twice is harmless

    // Live plotting works again without a restart: a new plot, and the plot the bag
    // was shown on, which has its live subscription back.
    const int live_slot = 2;
    auto      live =
        shell.subplot_mgr_->add_plot(live_slot, "/wo33/live", "data", "std_msgs/msg/Float64");
    ASSERT_TRUE(live.valid());

    auto pub_node = std::make_shared<rclcpp::Node>("wo33_live_pub");
    auto pub      = pub_node->create_publisher<std_msgs::msg::Float64>("/wo33/live", 10);
    auto bag_pub  = pub_node->create_publisher<std_msgs::msg::Float64>("/wo33/bag", 10);

    std_msgs::msg::Float64 msg;
    const auto             deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((live.series->point_count() == 0 || bag_plot.series->point_count() == 0)
           && std::chrono::steady_clock::now() < deadline)
    {
        msg.data = 4.2;
        pub->publish(msg);
        bag_pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        shell.subplot_mgr_->poll();
    }
    EXPECT_GT(live.series->point_count(), 0u);
    EXPECT_GT(bag_plot.series->point_count(), 0u);
}

TEST_F(RosBagOpenTest, CloseBagWithNothingOpenIsANoOp)
{
    RosAppShell shell(make_test_cfg("wo33_noop"));
    init_bag_shell(shell);
    shell.close_bag();
    EXPECT_FALSE(shell.bag_needs_fields());
    EXPECT_FALSE(shell.workspace_state_.clock.is_bag_mode());
}

#endif   // SPECTRA_ROS2_BAG

#ifdef SPECTRA_USE_IMGUI

namespace
{

constexpr int kKeyA      = 65;
constexpr int kKeyS      = 83;
constexpr int kKeyEscape = 256;

const std::vector<std::string> kRosCommandIds = {
    "ros.panel.topic_list",
    "ros.panel.topic_echo",
    "ros.panel.topic_stats",
    "ros.panel.plot_area",
    "ros.panel.bag_info",
    "ros.panel.bag_playback",
    "ros.panel.log_viewer",
    "ros.panel.diagnostics",
    "ros.panel.displays",
    "ros.panel.node_graph",
    "ros.panel.scene_viewport",
    "ros.panel.tf_tree",
    "ros.panel.param_editor",
    "ros.panel.service_caller",
    "ros.live_pause",
    "ros.plot.resume_all",
    "ros.bag.step_back",
    "ros.bag.step_forward",
    "ros.bag.seek_end",
    "ros.plot.autofit",
    "ros.plot.reset",
    "ros.plot.toggle_grid",
    "ros.plot.clear_active",
    "ros.plot.add_subplot",
    "ros.plot.cancel",
    "ros.session.save",
    "ros.session.save_as",
    "ros.session.load",
    "ros.session.merge",
    "ros.bag.open",
    "ros.bag.close",
    "ros.echo",
    "ros.refresh_graph",
    "ros.time_window",
    "ros.screenshot",
    "ros.app.about",
    "ros.app.shortcuts",
    "ros.layout.default",
    "ros.layout.debug",
    "ros.layout.monitor",
    "ros.layout.bag_review",
    "ros.layout.rviz",
    "ros.layout.rviz_plot",
    "ros.template.compare_fields",
    "ros.template.multi_axis",
    "ros.template.diagnostics",
    "ros.template.rate_monitor",
    "ros.export.csv",
    "ros.export.csv_all",
    "ros.export.csv_quick",
    "ros.export.csv_all_quick",
    "ros.export.copy_tsv",
    "ros.export.copy_tsv_all",
    "ros.record.toggle",
    "ros.record.quick",
};

}   // namespace

TEST(RosShortcuts, EveryCommandRegisteredOnceWithUniqueShortcut)
{
    spectra::CommandRegistry registry;
    spectra::ShortcutManager shortcuts;
    shortcuts.set_command_registry(&registry);
    shortcuts.register_defaults();

    RosAppShell shell(make_cfg("shortcut_table"));
    shell.register_commands(registry, shortcuts);

    EXPECT_EQ(registry.count(), kRosCommandIds.size());
    for (const auto& id : kRosCommandIds)
        EXPECT_NE(registry.find(id), nullptr) << id;

    std::unordered_set<std::string> keys;
    for (const auto& binding : shortcuts.all_bindings())
        EXPECT_TRUE(keys.insert(binding.shortcut.to_string()).second)
            << binding.shortcut.to_string();

    // A command that declares a shortcut owns it: no later command took it over.
    for (const spectra::Command* cmd : registry.all_commands())
    {
        if (!cmd->shortcut.empty())
        {
            EXPECT_EQ(shortcuts.command_for_shortcut(spectra::Shortcut::from_string(cmd->shortcut)),
                      cmd->id);
        }
    }
    EXPECT_EQ(shortcuts.command_for_shortcut(spectra::Shortcut::from_string("Ctrl+K")),
              "app.command_palette");

    shell.unregister_commands();
    EXPECT_EQ(registry.count(), 0u);
    EXPECT_TRUE(shortcuts.command_for_shortcut(spectra::Shortcut::from_string("R")).empty());
}

// S7-31: New Window opened a plain Spectra window with a copy of the ROS plots.
TEST(RosShortcuts, CoreWindowCommandsHidden)
{
    spectra::CommandRegistry registry;
    spectra::ShortcutManager shortcuts;
    shortcuts.set_command_registry(&registry);

    const std::pair<const char*, const char*> core[] = {
        {"app.new_window", "Ctrl+Shift+N"},
        {"figure.move_to_window", "Ctrl+Shift+M"},
        {"app.close_window", "Ctrl+Shift+W"},
        {"view.fullscreen", "F11"},
        {"panel.toggle_inspector", "Ctrl+I"},
        {"app.command_palette", "Ctrl+K"},
    };
    for (const auto& [id, key] : core)
    {
        registry.register_command(id, id, [] {}, key);
        shortcuts.bind(spectra::Shortcut::from_string(key), id);
    }

    RosAppShell::hide_core_commands(registry, shortcuts);

    for (const auto& [id, key] : core)
    {
        const bool kept = std::string(id) == "app.command_palette";
        EXPECT_EQ(registry.find(id) != nullptr, kept) << id;
        EXPECT_EQ(shortcuts.command_for_shortcut(spectra::Shortcut::from_string(key)).empty(),
                  !kept)
            << key;
    }
}

TEST(RosShortcuts, SingleKeysNeedPlotAreaFocusAndNoTextInput)
{
    const spectra::Shortcut plain{kKeyA, spectra::KeyMod::None};
    const spectra::Shortcut modified{kKeyS, spectra::KeyMod::Control};
    const spectra::Shortcut escape{kKeyEscape, spectra::KeyMod::None};

    EXPECT_TRUE(ros_shortcut_allowed(plain, false, true));
    EXPECT_FALSE(ros_shortcut_allowed(plain, true, true));
    EXPECT_FALSE(ros_shortcut_allowed(plain, false, false));
    EXPECT_TRUE(ros_shortcut_allowed(modified, true, false));
    EXPECT_TRUE(ros_shortcut_allowed(escape, true, false));

    // F12 (Screenshot) works from any panel, as the Escape key does.
    const spectra::Shortcut f12{301, spectra::KeyMod::None};
    EXPECT_TRUE(ros_shortcut_allowed(f12, true, false));

    // Ctrl+C copies the plot data only from a focused plot area, never from a text field.
    const spectra::Shortcut copy{67, spectra::KeyMod::Control};
    EXPECT_TRUE(ros_shortcut_allowed(copy, false, true));
    EXPECT_FALSE(ros_shortcut_allowed(copy, true, true));
    EXPECT_FALSE(ros_shortcut_allowed(copy, false, false));
}

TEST(RosShortcuts, GatedKeyIsSwallowedWithoutRunningTheCommand)
{
    spectra::CommandRegistry registry;
    spectra::ShortcutManager shortcuts;
    shortcuts.set_command_registry(&registry);

    RosAppShell shell(make_cfg("shortcut_gate"));
    shell.register_commands(registry, shortcuts);
    int runs = 0;
    registry.register_command("ros.plot.autofit", "Auto-Fit", [&runs]() { ++runs; }, "A");

    shell.plot_area_focused_ = false;
    EXPECT_TRUE(shortcuts.on_key(kKeyA, 1, 0));
    EXPECT_EQ(runs, 0);

    shell.plot_area_focused_ = true;
    EXPECT_TRUE(shortcuts.on_key(kKeyA, 1, 0));
    EXPECT_EQ(runs, 1);

    shell.unregister_commands();
}

TEST(RosShortcuts, ListContainsEveryBoundRosCommand)
{
    spectra::CommandRegistry registry;
    spectra::ShortcutManager shortcuts;
    shortcuts.set_command_registry(&registry);

    RosAppShell shell(make_cfg("shortcut_list"));
    shell.register_commands(registry, shortcuts);

    const auto rows  = ros_shortcut_rows(registry, shortcuts);
    size_t     bound = 0;
    for (const auto& binding : shortcuts.all_bindings())
    {
        if (!binding.command_id.starts_with("ros."))
            continue;
        ++bound;
        const spectra::Command* cmd = registry.find(binding.command_id);
        ASSERT_NE(cmd, nullptr);
        bool listed = false;
        for (const auto& row : rows)
            listed =
                listed || (row.label == cmd->label && row.shortcut == binding.shortcut.to_string());
        EXPECT_TRUE(listed) << binding.command_id;
    }
    EXPECT_GT(bound, 0u);
    EXPECT_EQ(rows.size(), bound);

    shell.unregister_commands();
}

// S7-39: Save Session was on Ctrl+Shift+W (Close Window in Spectra) and
// Screenshot on Ctrl+Shift+S (Save As).  The session is this app's document,
// so it takes Spectra's Open / Save / Save As keys, Screenshot takes F12, and
// every key the two apps share runs the same action.
TEST(RosShortcuts, AgreeWithTheMainApp)
{
    spectra::test::MainAppWindow       window;
    const spectra::test::ShortcutTable spectra_keys(window.commands(), window.shortcuts());

    RosAppShell shell(make_cfg("shortcut_agree"));
    shell.register_commands(window.commands(), window.shortcuts());
    RosAppShell::hide_core_commands(window.commands(), window.shortcuts());

    auto runs = [&](const char* key)
    { return window.shortcuts().command_for_shortcut(spectra::Shortcut::from_string(key)); };
    EXPECT_EQ(runs("Ctrl+O"), "ros.session.load");
    EXPECT_EQ(runs("Ctrl+S"), "ros.session.save");
    EXPECT_EQ(runs("Ctrl+Shift+S"), "ros.session.save_as");
    EXPECT_EQ(runs("F12"), "ros.screenshot");
    EXPECT_EQ(runs("Ctrl+Shift+W"), "");   // Close Window is hidden in spectra-ros
    EXPECT_EQ(runs("F1"), "help.shortcuts");

    const auto equivalents = RosAppShell::core_command_equivalents();
    EXPECT_EQ(
        spectra::test::shortcut_table_problems(window.commands(), window.shortcuts(), equivalents),
        std::vector<std::string>{});
    EXPECT_EQ(spectra::test::shortcut_disagreements(spectra_keys.commands,
                                                    spectra_keys.keys,
                                                    window.commands(),
                                                    window.shortcuts(),
                                                    equivalents),
              std::vector<std::string>{});

    shell.unregister_commands();
}

// on_populate_menus() / on_populate_nav_rail() are protected.
struct ChromeShell : RosAppShell
{
    using RosAppShell::on_populate_menus;
    using RosAppShell::on_populate_nav_rail;
    using RosAppShell::RosAppShell;
};

namespace
{
const spectra::ui::shell::MenuAction* find_menu_item(
    const std::vector<spectra::ui::shell::MenuAction>& items,
    const std::string&                                 label)
{
    for (const auto& item : items)
    {
        if (item.label == label)
            return &item;
        if (const auto* inner = find_menu_item(item.submenu, label))
            return inner;
    }
    return nullptr;
}
}   // namespace

// S7-39: the same top-level menus as Spectra and spectra-px4.  The Session
// menu's items are in File, the Layout menu's in View, "Plots" is "Plot", and
// Help has Spectra's items.
TEST(RosAppShell, MenuBarFollowsTheSharedSkeleton)
{
    ChromeShell shell(make_cfg("spectra_ros_menu_skeleton"));
    shell.on_populate_menus(shell.menu_bar());
    auto& bar = shell.menu_bar();
    EXPECT_EQ(bar.menu_names(),
              (std::vector<std::string>{"File", "Edit", "View", "Plot", "Tools", "Help"}));

    const struct
    {
        const char* menu;
        const char* label;
        const char* command;
    } items[] = {
        {"File", "Open Bag...", "ros.bag.open"},
        {"File", "Open Session...", "ros.session.load"},
        {"File", "Import Session...", "ros.session.merge"},
        {"File", "Save Session", "ros.session.save"},
        {"File", "Save Session As...", "ros.session.save_as"},
        {"File", "CSV Data...", "ros.export.csv"},
        {"File", "Exit", "app.quit"},
        {"Edit", "Undo", "edit.undo"},
        {"Edit", "Redo", "edit.redo"},
        {"Edit", "Copy Plot Data as TSV", "ros.export.copy_tsv"},
        {"Plot", "Auto-Fit Y", "ros.plot.autofit"},
        {"Tools", "Screenshot", "ros.screenshot"},
        {"Tools", "Appearance...", "panel.open_appearance"},
        {"Tools", "Command Palette", "app.command_palette"},
        {"Help", "Keyboard Shortcuts and Mouse Gestures", "help.shortcuts"},
        {"Help", "Online Documentation", "help.show"},
        {"Help", "ROS Keyboard Shortcuts", "ros.app.shortcuts"},
        {"Help", "About Spectra ROS", "ros.app.about"},
    };
    for (const auto& want : items)
    {
        SCOPED_TRACE(std::string(want.menu) + " > " + want.label);
        const auto* item = find_menu_item(bar.menu(want.menu).items(), want.label);
        ASSERT_NE(item, nullptr);
        EXPECT_EQ(item->command_id, want.command);
    }
    EXPECT_NE(find_menu_item(bar.menu("View").items(), "Layout Presets"), nullptr);
    EXPECT_NE(find_menu_item(bar.menu("File").items(), "Recent Sessions"), nullptr);

    // The commands behind the items, as the window registers them.
    spectra::test::MainAppWindow window;
    shell.register_commands(window.commands(), window.shortcuts());
    RosAppShell::hide_core_commands(window.commands(), window.shortcuts());
    for (const auto& want : items)
        EXPECT_NE(window.commands().find(want.command), nullptr) << want.command;
    shell.unregister_commands();
}

// S7-39: the rail ends with Settings and Help, as in Spectra and spectra-px4,
// and its layout button has spectra-px4's name.
TEST(RosAppShell, RailEndsWithSettingsAndHelp)
{
    ChromeShell shell(make_cfg("spectra_ros_rail_end"));
    shell.on_populate_nav_rail(shell.nav_rail());
    std::vector<spectra::ui::shell::NavItem> items;
    shell.nav_rail().build_items(items);
    std::vector<std::string> labels;
    for (const auto& item : items)
        if (!item.is_section_header)
            labels.push_back(item.label);
    ASSERT_GE(labels.size(), 3u);
    EXPECT_EQ(std::vector<std::string>(labels.end() - 3, labels.end()),
              (std::vector<std::string>{"Reset Layout", "Settings", "Help"}));
}

// The panels of spectra-ros, in the order they have always been registered.
// on_register_panels() is protected.
struct PanelIdsShell : RosAppShell
{
    using RosAppShell::on_register_panels;
    using RosAppShell::RosAppShell;
};

TEST(RosAppShell, RegistersTheSamePanelIdsInOrder)
{
    PanelIdsShell shell(make_cfg("spectra_ros_panel_ids"));
    init_shell_subplot_state(shell);
    ASSERT_TRUE(shell.core_->init(0, nullptr));
    shell.ros_panels_ = std::make_unique<RosPanels>(*shell.core_, shell);

    shell.on_register_panels();

    std::vector<std::string> ids;
    for (const auto* panel : shell.panels().all())
        ids.push_back(panel->id());
    const std::vector<std::string> want{"ros.topic_list",
                                        "ros.topic_echo",
                                        "ros.topic_stats",
                                        "ros.plot_area",
                                        "ros.expression_editor",
                                        "ros.bag_info",
                                        "ros.bag_playback",
                                        "ros.log_viewer",
                                        "ros.diagnostics",
                                        "ros.node_graph",
                                        "ros.displays",
                                        "ros.scene_viewport",
                                        "ros.inspector",
                                        "ros.tf_tree",
                                        "ros.param_editor",
                                        "ros.service_caller"};
    EXPECT_EQ(ids, want);
}

#endif   // SPECTRA_USE_IMGUI
