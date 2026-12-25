// The start options of the ROS add-on (`spectra --addon "ROS 2" ARGS...`, the
// options of spectra-ros), its panel layouts and the status bar text.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "plugin/ros_start_config.hpp"
#include "plugin/ros_status_text.hpp"

using namespace spectra::adapters::ros2;

namespace
{
RosStartArgs parse(std::vector<std::string> args)
{
    return parse_ros_start_args(args);
}
using Strings = std::vector<std::string>;
}   // namespace

TEST(RosStartConfig, NothingGivenIsTheDefaults)
{
    const RosStartArgs a = parse({});
    EXPECT_EQ(a.error, "");
    EXPECT_FALSE(a.help);
    EXPECT_EQ(a.config.node_name, "spectra_ros");
    EXPECT_EQ(a.config.rows, 1);
    EXPECT_EQ(a.config.cols, 1);
    EXPECT_TRUE(a.config.topics.empty());
    EXPECT_TRUE(a.config.layout.empty());
    EXPECT_FALSE(a.config.window_s.has_value());
    EXPECT_FALSE(a.config.sim_time);
}

TEST(RosStartConfig, ReadsEveryOption)
{
    const RosStartArgs a =
        parse({"--topics",   "/imu:x",     "/odom",       "--rate",   "2.5",         "--loop",
               "true",       "--sim-time", "--session",   "s.json",   "--layout",    "rviz",
               "--window-s", "12",         "--node-name", "probe",    "--rows",      "2",
               "--cols",     "3",          "--bag",       "run.mcap", "--no-restore"});
    ASSERT_EQ(a.error, "");
    EXPECT_EQ(a.config.topics, (Strings{"/imu:x", "/odom"}));
    EXPECT_EQ(a.config.bag_rate, 2.5);
    EXPECT_EQ(a.config.bag_loop, true);
    EXPECT_TRUE(a.config.sim_time);
    EXPECT_EQ(a.config.session, "s.json");
    EXPECT_EQ(a.config.layout, "rviz");
    EXPECT_EQ(a.config.window_s, 12.0);
    EXPECT_EQ(a.config.node_name, "probe");
    EXPECT_EQ(a.config.rows, 2);
    EXPECT_EQ(a.config.cols, 3);
    EXPECT_EQ(a.config.bag, "run.mcap");
    EXPECT_TRUE(a.config.no_restore);
}

TEST(RosStartConfig, ShortOptions)
{
    const RosStartArgs a =
        parse({"-t", "/a", "-b", "b.db3", "-s", "f", "-l", "monitor", "-w", "5", "-n", "node"});
    ASSERT_EQ(a.error, "");
    EXPECT_EQ(a.config.topics, Strings{"/a"});
    EXPECT_EQ(a.config.bag, "b.db3");
    EXPECT_EQ(a.config.session, "f");
    EXPECT_EQ(a.config.layout, "monitor");
    EXPECT_EQ(a.config.window_s, 5.0);
    EXPECT_EQ(a.config.node_name, "node");
}

TEST(RosStartConfig, TopicsEndAtABagAndSplitAtCommas)
{
    const RosStartArgs a = parse({"--topics", "/a,/b:x", "/c", "run.db3", "--topics", "/d"});
    ASSERT_EQ(a.error, "");
    EXPECT_EQ(a.config.topics, (Strings{"/a", "/b:x", "/c", "/d"}));
    EXPECT_EQ(a.config.bag, "run.db3");
}

TEST(RosStartConfig, BagOptionWinsOverTheBareBag)
{
    EXPECT_EQ(parse({"one.db3", "--bag", "two.db3"}).config.bag, "two.db3");
    EXPECT_EQ(parse({"one.db3"}).config.bag, "one.db3");
}

TEST(RosStartConfig, BagFolderIsABag)
{
    namespace fs     = std::filesystem;
    const fs::path d = fs::temp_directory_path() / "spectra_start_config_bag";
    fs::remove_all(d);
    fs::create_directories(d);
    EXPECT_FALSE(looks_like_ros_bag(d.string()));
    EXPECT_NE(parse({d.string()}).error, "");
    std::ofstream(d / "metadata.yaml") << "x";
    EXPECT_TRUE(looks_like_ros_bag(d.string()));
    EXPECT_EQ(parse({d.string()}).config.bag, d.string());
    fs::remove_all(d);
    EXPECT_TRUE(looks_like_ros_bag("/x/RUN.MCAP"));
    EXPECT_TRUE(looks_like_ros_bag("/x/run.db3.zstd"));
    EXPECT_FALSE(looks_like_ros_bag("/x/run.tar.zstd"));
    EXPECT_FALSE(looks_like_ros_bag("/x/run.csv"));
    EXPECT_FALSE(looks_like_ros_bag(""));
}

TEST(RosStartConfig, RosArgumentsPassThrough)
{
    const RosStartArgs a =
        parse({"--sim-time", "--ros-args", "-r", "a:=b", "-p", "x:=1", "--", "--rows", "2"});
    ASSERT_EQ(a.error, "");
    EXPECT_EQ(a.config.ros_args, (Strings{"--ros-args", "-r", "a:=b", "-p", "x:=1", "--"}));
    EXPECT_EQ(a.config.rows, 2);
    // launch_ros ends its arguments with no "--".
    EXPECT_EQ(parse({"--ros-args", "-r", "__node:=n"}).config.ros_args.size(), 3u);
}

TEST(RosStartConfig, SaysWhatIsWrong)
{
    EXPECT_EQ(parse({"--window", "1600x900"}).error, "unknown option --window");
    EXPECT_EQ(parse({"--bag"}).error, "--bag needs a value");
    EXPECT_EQ(parse({"--topics"}).error, "--topics needs at least one topic");
    EXPECT_NE(parse({"--window-s", "1600x900"}).error, "");
    EXPECT_NE(parse({"--rate", "0"}).error, "");
    EXPECT_NE(parse({"--rate", "nan"}).error, "");
    EXPECT_NE(parse({"--loop", "maybe"}).error, "");
    EXPECT_NE(parse({"--rows", "0"}).error, "");
    EXPECT_NE(parse({"--cols", "2.5"}).error, "");
    EXPECT_NE(parse({"--layout", "fancy"}).error.find("rviz-plot"), std::string::npos);
    EXPECT_NE(parse({"/imu"}).error.find("--topics"), std::string::npos);
}

// An option of spectra itself, which spectra-ros passes on.
TEST(RosStartConfig, NoNativeDialogsIsKnown)
{
    const RosStartArgs args = parse({"--no-native-dialogs", "--rows", "2"});
    EXPECT_EQ(args.error, "");
    EXPECT_EQ(args.config.rows, 2);
}

TEST(RosStartConfig, WindowIsClamped)
{
    EXPECT_EQ(parse({"--window-s", "0.1"}).config.window_s, kMinViewSeconds);
    EXPECT_EQ(parse({"--window-s", "1e9"}).config.window_s, kMaxViewSeconds);
}

TEST(RosStartConfig, HelpListsTheOptions)
{
    EXPECT_TRUE(parse({"--help"}).help);
    const std::string usage = ros_start_usage("spectra-ros");
    for (const char* option : {"--topics",
                               "--bag",
                               "--rate",
                               "--loop",
                               "--sim-time",
                               "--session",
                               "--no-restore",
                               "--layout",
                               "--window-s",
                               "--node-name",
                               "--rows",
                               "--cols",
                               "--no-native-dialogs",
                               "--ros-args"})
        EXPECT_NE(usage.find(option), std::string::npos) << option;
}

TEST(RosStartConfig, LayoutsNameTheirPanels)
{
    EXPECT_EQ(ros_layout_panels("default"),
              (Strings{"ros.topic_list", "ros.topic_echo", "ros.topic_stats"}));
    EXPECT_TRUE(ros_layout_panels("plot-only").empty());
    EXPECT_TRUE(ros_layout_panels("nonsense").empty());
    for (const std::string& name : ros_layout_names())
        EXPECT_EQ(parse({"--layout", name}).config.layout, name);
}

// The example launch files start spectra-ros with options it has, and with one
// argument per topic.
TEST(RosStartConfig, LaunchFilesUseKnownOptions)
{
    namespace fs            = std::filesystem;
    const std::string usage = ros_start_usage("spectra-ros");
    int               files = 0;
    for (const auto& entry : fs::directory_iterator(SPECTRA_TEST_ROS_LAUNCH_DIR))
    {
        if (entry.path().extension() != ".py")
            continue;
        ++files;
        std::stringstream text;
        text << std::ifstream(entry.path()).rdbuf();
        const std::string s = text.str();
        const std::regex  option("\"(--[a-z-]+)\"");
        for (std::sregex_iterator it(s.begin(), s.end(), option), end; it != end; ++it)
            EXPECT_NE(usage.find((*it)[1].str() + " "), std::string::npos)
                << entry.path() << " passes " << (*it)[1];
        // ".field," joined the topics into one argument no parser could read.
        EXPECT_EQ(s.find(",\","), std::string::npos) << entry.path();
    }
    EXPECT_GE(files, 6);
}

TEST(RosStatusText, NamesTheBagThatIsBeingOpened)
{
    RosStatus s;
    s.running   = true;
    s.node      = "/n";
    s.opening   = "run.mcap";
    s.opening_s = 12.4;
    EXPECT_EQ(ros_status_text(s), "ROS /n on domain 0  |  opening run.mcap (12 s)");
}

TEST(RosStatusText, SaysWhenTheTimeIsWrong)
{
    RosStatus s;
    s.running  = true;
    s.node     = "/n";
    s.sim_time = true;
    EXPECT_EQ(ros_losses_text(s), "");
    s.clock_stands = true;
    EXPECT_EQ(ros_status_text(s), "ROS /n on domain 0  |  sim time stands still: no /clock");
    EXPECT_NE(ros_losses_text(s), "");
    s.sim_time     = false;
    s.clock_stands = false;
    s.clock_unused = true;
    EXPECT_EQ(ros_status_text(s), "ROS /n on domain 0  |  /clock not used");
    EXPECT_NE(ros_losses_text(s).find("--sim-time"), std::string::npos);
}

TEST(RosStatusText, SaysWhatIsGoingOn)
{
    RosStatus s;
    EXPECT_EQ(ros_status_text(s), "ROS stopped");
    s.running = true;
    s.node    = "/spectra_ros";
    EXPECT_EQ(ros_status_text(s), "ROS /spectra_ros on domain 0");
    s.sim_time   = true;
    s.bag        = "run";
    s.playhead_s = 1.25;
    s.duration_s = 60;
    s.waiting    = 1;
    EXPECT_EQ(ros_status_text(s),
              "ROS /spectra_ros on domain 0  |  sim time  |  run 1.2 / 60.0 s (paused)  |  waiting "
              "for 1 topic");
    s.bag_playing = true;
    s.waiting     = 2;
    s.sim_time    = false;
    EXPECT_EQ(ros_status_text(s),
              "ROS /spectra_ros on domain 0  |  run 1.2 / 60.0 s  |  waiting for 2 topics");
    s.bag.clear();
    s.waiting           = 0;
    s.recording         = true;
    s.recorded_s        = 12.4;
    s.recorded_messages = 345;
    EXPECT_EQ(ros_status_text(s), "ROS /spectra_ros on domain 0  |  REC 12 s, 345 messages");

    s.recording_dropped = 6;
    EXPECT_EQ(ros_status_text(s),
              "ROS /spectra_ros on domain 0  |  REC 12 s, 345 messages, 6 dropped");
    EXPECT_NE(ros_losses_text(s), "");

    s.recording = false;
    EXPECT_EQ(ros_losses_text(s), "");
    s.dropped_samples = 5;
    s.late_samples    = 2;
    EXPECT_EQ(ros_status_text(s),
              "ROS /spectra_ros on domain 0  |  5 samples lost  |  2 samples out of order");
    EXPECT_NE(ros_losses_text(s), "");
}
