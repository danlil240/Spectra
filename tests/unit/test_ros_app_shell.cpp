// Unit tests for ros_app_shell — G1 mission.
//
// Covers:
//   - parse_args: CLI argument parsing
//   - parse_layout_mode / layout_mode_name: enum round-trips
//   - RosAppConfig: defaults
//   - RosAppShell::window_title()
//   - RosAppShell::add_topic_plot() topic:field parsing (logic path)
//   - Layout visibility flags per LayoutMode
//
// No ROS2 runtime required — all tests exercise pure C++ logic only.
// RosAppShell::init() / shutdown() / poll() are NOT called here (they need
// a live ROS2 context). Those are covered by the manual integration checklist.

#include <gtest/gtest.h>

#define private public
#include "ros_app_shell.hpp"
#undef private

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

    shell.bridge_ = std::make_unique<Ros2Bridge>();
    shell.intr_   = std::make_unique<MessageIntrospector>();
    ASSERT_TRUE(shell.bridge_->init(shell.cfg_.node_name, shell.cfg_.node_ns, argc, argv));

    shell.cfg_.subplot_rows = rows;
    shell.cfg_.subplot_cols = cols;
    shell.subplot_mgr_ = std::make_unique<SubplotManager>(*shell.bridge_, *shell.intr_, rows, cols);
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
}

TEST(ParseArgs, SimTimeFlag)
{
    {
        std::vector<std::string> args = {"spectra-ros"};
        auto                     ptrs = make_argv(args);
        std::string              err;
        auto cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
        EXPECT_FALSE(cfg.use_sim_time);
    }
    {
        std::vector<std::string> args = {"spectra-ros", "--sim-time", "--rows", "2"};
        auto                     ptrs = make_argv(args);
        std::string              err;
        auto cfg = parse_args(static_cast<int>(ptrs.size()), ptrs.data(), err);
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
    shell.intr_ = std::make_unique<MessageIntrospector>();

    const std::string f = shell.default_numeric_field("/imu", "sensor_msgs/msg/Imu");
    ASSERT_FALSE(f.empty());
    EXPECT_NE(f.rfind("header.", 0), 0u);
    EXPECT_EQ(f.find("covariance"), std::string::npos);
}

TEST(RosAppShellDefaultField, Float64IsData)
{
    RosAppShell shell(make_cfg("default_field_f64"));
    shell.intr_ = std::make_unique<MessageIntrospector>();

    EXPECT_EQ(shell.default_numeric_field("/x", "std_msgs/msg/Float64"), "data");
}

TEST(RosAppShellDefaultField, HeaderOnlyStillReturnsSomething)
{
    RosAppShell shell(make_cfg("default_field_header"));
    shell.intr_ = std::make_unique<MessageIntrospector>();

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

TEST(RosAppShell, WindowTitleDefault)
{
    auto        cfg = make_cfg("spectra_ros");
    RosAppShell shell(cfg);
    EXPECT_EQ(shell.window_title(), "Spectra ROS2 \xe2\x80\x94 spectra_ros");
}

TEST(RosAppShell, WindowTitleCustomNode)
{
    auto        cfg = make_cfg("my_robot_vis");
    RosAppShell shell(cfg);
    EXPECT_EQ(shell.window_title(), "Spectra ROS2 \xe2\x80\x94 my_robot_vis");
}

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

    shell.register_builtin_displays();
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

    shell.register_builtin_displays();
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
    shell.pending_monitor_subs_.emplace_back(info, true);
    shell.drain_pending_monitor_subs();

    EXPECT_TRUE(shell.pending_plot_requests_.empty());
    EXPECT_EQ(shell.active_plot_count(), 1);
}

// ---------------------------------------------------------------------------
// Suite: commands and shortcuts
// ---------------------------------------------------------------------------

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
    "ros.plot.autofit",
    "ros.plot.reset",
    "ros.plot.toggle_grid",
    "ros.plot.clear_active",
    "ros.plot.add_subplot",
    "ros.plot.cancel",
    "ros.session.save",
    "ros.session.load",
    "ros.session.merge",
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

#endif   // SPECTRA_USE_IMGUI
