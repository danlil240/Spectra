// test_bag_recorder.cpp — Unit tests for BagRecorder (D3)
//
// When SPECTRA_ROS2_BAG is defined (full build):
//   - All 50+ tests run using rosbag2_cpp::Writer + synthetic bag files.
//   - Uses RclcppEnvironment custom main() (same as test_bag_reader.cpp).
//
// When SPECTRA_ROS2_BAG is NOT defined (stub-only build):
//   - 8 stub tests validate the no-op API via GTest::gtest_main.

#ifdef SPECTRA_ROS2_BAG

// ============================================================================
// Full tests (SPECTRA_ROS2_BAG defined)
// ============================================================================

    #include <gtest/gtest.h>

    #include <algorithm>
    #include <atomic>
    #include <chrono>
    #include <cstdio>
    #include <cstdlib>
    #include <filesystem>
    #include <mutex>
    #include <sstream>
    #include <string>
    #include <thread>
    #include <vector>

    #include <rclcpp/rclcpp.hpp>
    #include <rosbag2_cpp/reader.hpp>
    #include <std_msgs/msg/float64.hpp>
    #include <geometry_msgs/msg/twist.hpp>

    #if defined(__linux__)
        #include <csignal>
        #include <sys/resource.h>
    #endif

    #include "bag_message_compat.hpp"
    #include "bag_recorder.hpp"
    #include "bag_reader.hpp"
    #if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
        #include <rosbag2_storage/qos.hpp>
    #endif

namespace fs = std::filesystem;
using namespace spectra::adapters::ros2;

// The bags of this run; removed when it ends.
static const fs::path& tmp_root()
{
    static const fs::path root =
        fs::temp_directory_path()
        / ("spectra_rec_test_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    return root;
}

static std::string make_tmp_dir(const std::string& name)
{
    static int     count = 0;
    const fs::path dir   = tmp_root() / (name + "_" + std::to_string(count++));
    fs::create_directories(dir);
    return dir.string();
}

// ---------------------------------------------------------------------------
// RclcppEnvironment — initialises / shuts down rclcpp once for the process.
// ---------------------------------------------------------------------------

class RclcppEnvironment : public ::testing::Environment
{
   public:
    void SetUp() override
    {
        if (!rclcpp::ok())
        {
            rclcpp::init(0, nullptr);
        }
    }
    void TearDown() override
    {
        if (rclcpp::ok())
        {
            rclcpp::shutdown();
        }
        std::error_code ec;
        fs::remove_all(tmp_root(), ec);
    }
};

// ---------------------------------------------------------------------------
// Fixture — shared node + executor
// ---------------------------------------------------------------------------

class BagRecorderTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        node_     = rclcpp::Node::make_shared("test_bag_recorder_node", rclcpp::NodeOptions());
        executor_ = std::make_unique<rclcpp::executors::SingleThreadedExecutor>();
        executor_->add_node(node_);
        spin_thread_ = std::thread(
            [this]
            {
                while (!stop_spin_.load())
                {
                    executor_->spin_some(std::chrono::milliseconds(10));
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            });
    }

    void TearDown() override
    {
        stop_spin_.store(true);
        if (spin_thread_.joinable())
        {
            spin_thread_.join();
        }
        executor_.reset();
        node_.reset();
    }

    // Publish `n` Float64 messages to `topic` and wait for them to arrive.
    void publish_float64(const std::string& topic, int n, double start_value = 1.0)
    {
        auto pub = node_->create_publisher<std_msgs::msg::Float64>(topic, 10);
        // Allow time for subscription to connect.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        for (int i = 0; i < n; ++i)
        {
            std_msgs::msg::Float64 msg;
            msg.data = start_value + i;
            pub->publish(msg);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    rclcpp::Node::SharedPtr                                    node_;
    std::unique_ptr<rclcpp::executors::SingleThreadedExecutor> executor_;
    std::thread                                                spin_thread_;
    std::atomic<bool>                                          stop_spin_{false};
};

// Messages of `topic` in the finished bag at `path`.
static uint64_t messages_in_bag(const std::string& path, const std::string& topic)
{
    BagReader reader;
    if (!reader.open(path))
    {
        ADD_FAILURE() << reader.last_error();
        return 0;
    }
    uint64_t   n = 0;
    BagMessage msg;
    while (reader.read_next(msg))
        n += msg.topic == topic ? 1 : 0;
    return n;
}

// sqlite3, and mcap where its plugin is installed: Humble's base packages leave it out.
static std::vector<std::string> installed_storages()
{
    const char*        prefixes = std::getenv("AMENT_PREFIX_PATH");
    std::istringstream list(prefixes ? prefixes : "");
    for (std::string prefix; std::getline(list, prefix, ':');)
    {
        if (fs::exists(prefix + "/share/rosbag2_storage_mcap"))
            return {"sqlite3", "mcap"};
    }
    return {"sqlite3"};
}

// Every split of these tests: more than an empty database, and a message that fills it.
static constexpr uint64_t    kSplitBytes   = 90000;
static constexpr std::size_t kMessageBytes = 100000;

// ===========================================================================
// Suite 1: Construction
// ===========================================================================

TEST_F(BagRecorderTest, Construction_NotRecording)
{
    BagRecorder rec(node_);
    EXPECT_EQ(rec.state(), RecordingState::Idle);
    EXPECT_FALSE(rec.is_recording());
}

TEST_F(BagRecorderTest, Construction_DefaultConfig)
{
    BagRecorder rec(node_);
    EXPECT_EQ(rec.max_size_bytes(), 0u);
    EXPECT_DOUBLE_EQ(rec.max_duration_seconds(), 0.0);
    EXPECT_TRUE(rec.reliable_qos());
    EXPECT_TRUE(rec.storage_id().empty());
}

TEST_F(BagRecorderTest, Construction_ZeroStats)
{
    BagRecorder rec(node_);
    EXPECT_EQ(rec.recorded_message_count(), 0u);
    EXPECT_EQ(rec.recorded_bytes(), 0u);
    EXPECT_DOUBLE_EQ(rec.elapsed_seconds(), 0.0);
    EXPECT_EQ(rec.split_index(), 0u);
    EXPECT_TRUE(rec.recorded_topics().empty());
    EXPECT_TRUE(rec.recording_path().empty());
    EXPECT_TRUE(rec.current_path().empty());
}

// ===========================================================================
// Suite 2: Configuration setters / getters
// ===========================================================================

TEST_F(BagRecorderTest, Config_MaxSizeBytes)
{
    BagRecorder rec(node_);
    rec.set_max_size_bytes(1024u * 1024u);
    EXPECT_EQ(rec.max_size_bytes(), 1024u * 1024u);
    rec.set_max_size_bytes(0u);
    EXPECT_EQ(rec.max_size_bytes(), 0u);
}

TEST_F(BagRecorderTest, Config_MaxDurationSeconds)
{
    BagRecorder rec(node_);
    rec.set_max_duration_seconds(30.0);
    EXPECT_DOUBLE_EQ(rec.max_duration_seconds(), 30.0);
    rec.set_max_duration_seconds(0.0);
    EXPECT_DOUBLE_EQ(rec.max_duration_seconds(), 0.0);
}

TEST_F(BagRecorderTest, Config_StorageIdOverride)
{
    BagRecorder rec(node_);
    rec.set_storage_id("mcap");
    EXPECT_EQ(rec.storage_id(), "mcap");
    rec.set_storage_id("sqlite3");
    EXPECT_EQ(rec.storage_id(), "sqlite3");
    rec.set_storage_id("");
    EXPECT_TRUE(rec.storage_id().empty());
}

TEST_F(BagRecorderTest, Config_ReliableQos)
{
    BagRecorder rec(node_);
    rec.set_reliable_qos(false);
    EXPECT_FALSE(rec.reliable_qos());
    rec.set_reliable_qos(true);
    EXPECT_TRUE(rec.reliable_qos());
}

// ===========================================================================
// Suite 3: start() / stop() failure paths
// ===========================================================================

TEST_F(BagRecorderTest, Start_EmptyPathFails)
{
    BagRecorder rec(node_);
    EXPECT_FALSE(rec.start("", {"/chatter"}));
    EXPECT_FALSE(rec.last_error().empty());
    EXPECT_EQ(rec.state(), RecordingState::Idle);
}

TEST_F(BagRecorderTest, Start_NoTopicsFails)
{
    const std::string dir  = make_tmp_dir("no_topics");
    const std::string path = dir + "/test.db3";
    BagRecorder       rec(node_);
    EXPECT_FALSE(rec.start(path, {}));
    EXPECT_FALSE(rec.last_error().empty());
    EXPECT_EQ(rec.state(), RecordingState::Idle);
}

TEST_F(BagRecorderTest, Start_UnknownTopicFails)
{
    const std::string dir  = make_tmp_dir("unknown_topic");
    const std::string path = dir + "/test.db3";
    BagRecorder       rec(node_);
    // Topic "/no_such_topic_xyz" does not exist in graph
    EXPECT_FALSE(rec.start(path, {"/no_such_topic_xyz_abc"}));
    EXPECT_FALSE(rec.last_error().empty());
    EXPECT_EQ(rec.state(), RecordingState::Idle);
}

TEST_F(BagRecorderTest, DoubleStartFails)
{
    // First start a publisher so the topic is in the graph
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_topic", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const std::string dir  = make_tmp_dir("double_start");
    const std::string path = dir + "/test.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_topic"}));
    EXPECT_TRUE(rec.is_recording());

    // Second start should fail
    EXPECT_FALSE(rec.start(path, {"/rec_topic"}));
    EXPECT_FALSE(rec.last_error().empty());

    // ... and leave the first recording running.
    EXPECT_TRUE(rec.is_recording());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (rec.recorded_message_count() == 0 && std::chrono::steady_clock::now() < deadline)
    {
        pub->publish(std_msgs::msg::Float64());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_GT(rec.recorded_message_count(), 0u);

    rec.stop();
}

TEST_F(BagRecorderTest, StopWhenIdleIsNoop)
{
    BagRecorder rec(node_);
    EXPECT_NO_THROW(rec.stop());
    EXPECT_EQ(rec.state(), RecordingState::Idle);
}

// ===========================================================================
// Suite 4: Successful recording lifecycle
// ===========================================================================

TEST_F(BagRecorderTest, StartStop_FileCreated)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_float", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const std::string dir  = make_tmp_dir("file_created");
    const std::string path = dir + "/output.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_float"})) << rec.last_error();
    EXPECT_EQ(rec.state(), RecordingState::Recording);
    EXPECT_TRUE(rec.is_recording());
    EXPECT_EQ(rec.recording_path(), path);
    EXPECT_EQ(rec.current_path(), path);
    EXPECT_FALSE(rec.recorded_topics().empty());

    rec.stop();

    EXPECT_EQ(rec.state(), RecordingState::Idle);
    EXPECT_FALSE(rec.is_recording());
    // The file (or directory for sqlite3) should exist after stop
    // rosbag2 may write metadata.yaml in a directory with same name minus extension
    // at minimum the path or a sibling should exist
    const bool file_exists = fs::exists(path) || fs::exists(dir);
    EXPECT_TRUE(file_exists);
}

TEST_F(BagRecorderTest, StartStop_ElapsedNonzero)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_elapsed", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const std::string dir  = make_tmp_dir("elapsed");
    const std::string path = dir + "/out.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_elapsed"})) << rec.last_error();

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_GT(rec.elapsed_seconds(), 0.0);

    rec.stop();
    EXPECT_DOUBLE_EQ(rec.elapsed_seconds(), 0.0);   // resets to 0 on stop
}

TEST_F(BagRecorderTest, StartStop_RecordedTopics)
{
    auto pub1 = node_->create_publisher<std_msgs::msg::Float64>("/rec_top_a", 10);
    auto pub2 = node_->create_publisher<std_msgs::msg::Float64>("/rec_top_b", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("recorded_topics");
    const std::string path = dir + "/out.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_top_a", "/rec_top_b"})) << rec.last_error();

    const auto topics = rec.recorded_topics();
    EXPECT_EQ(topics.size(), 2u);

    rec.stop();
    EXPECT_TRUE(rec.recorded_topics().empty());
}

// ===========================================================================
// Suite 5: Message recording — count & bytes
// ===========================================================================

TEST_F(BagRecorderTest, Recording_MessageCount)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_cnt", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("msg_count");
    const std::string path = dir + "/out.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_cnt"})) << rec.last_error();

    // Publish 10 messages
    for (int i = 0; i < 10; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i);
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    // Allow delivery
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_GE(rec.recorded_message_count(), 5u);   // at least 5 received
    EXPECT_GT(rec.recorded_bytes(), 0u);

    rec.stop();
}

TEST_F(BagRecorderTest, Recording_BytesIncrease)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_bytes", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("bytes");
    const std::string path = dir + "/out.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_bytes"})) << rec.last_error();

    const uint64_t bytes_before = rec.recorded_bytes();

    std_msgs::msg::Float64 msg;
    msg.data = 42.0;
    pub->publish(msg);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const uint64_t bytes_after = rec.recorded_bytes();
    EXPECT_GE(bytes_after, bytes_before);

    rec.stop();
}

// ===========================================================================
// Suite 6: A new file after a size
// ===========================================================================

// One bag, as `ros2 bag record -b` makes it, so it opens and plays as a whole.
TEST_F(BagRecorderTest, AutoSplit_BySize_StaysOneBag)
{
    using Float64 = std_msgs::msg::Float64;
    auto pub      = node_->create_publisher<Float64>("/rec_split", 10);
    auto latched  = node_->create_publisher<Float64>("/rec_split_tl",
                                                    rclcpp::QoS(1).reliable().transient_local());
    latched->publish(Float64());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    for (const std::string& storage : installed_storages())
    {
        SCOPED_TRACE(storage);
        const std::string dir  = make_tmp_dir("split_" + storage);
        const std::string path = dir + "/out";
        fs::create_directories(dir + "/out_split001");   // of an older version, not in the way

        std::vector<RecordingSplitInfo> splits;
        BagRecorder                     rec(node_);
        rec.set_storage_id(storage);
        rec.set_max_size_bytes(kSplitBytes);
        rec.set_split_callback([&](const RecordingSplitInfo& info) { splits.push_back(info); });
        ASSERT_TRUE(rec.start(path, {"/rec_split", "/rec_split_tl"})) << rec.last_error();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (rec.recorded_message_count() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const std::vector<uint8_t> bytes(kMessageBytes, 7);
        const int64_t              now = node_->now().nanoseconds();
        for (int i = 0; i < 40; ++i)
            ASSERT_TRUE(rec.enqueue_message("/rec_split", now + i, bytes.data(), bytes.size()));
        rec.stop();   // `splits` is written on the recording thread

        EXPECT_TRUE(rec.last_error().empty()) << rec.last_error();
        EXPECT_GE(splits.size(), 3u);
        EXPECT_EQ(rec.split_index(), splits.size());
        uint64_t in_files = 0;
        for (size_t i = 0; i < splits.size(); ++i)
        {
            EXPECT_EQ(splits[i].split_index, i + 1);
            EXPECT_EQ(fs::path(splits[i].new_path).parent_path().string(), path);
            EXPECT_TRUE(fs::exists(splits[i].closed_path)) << splits[i].closed_path;
            EXPECT_GT(splits[i].messages_in_closed, 0u);
            in_files += splits[i].messages_in_closed;
        }
        EXPECT_LE(in_files, 41u);
        EXPECT_EQ(rec.recorded_message_count(), 41u);
        EXPECT_EQ(messages_in_bag(path, "/rec_split"), 40u);
        EXPECT_EQ(messages_in_bag(path, "/rec_split_tl"), 1u);
        EXPECT_EQ(std::distance(fs::directory_iterator(dir), fs::directory_iterator()), 2);
    }
}

// The next file cannot be made: the recording ends, and says so.
TEST_F(BagRecorderTest, AutoSplit_FailureIsReported)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_split_fail", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string path = make_tmp_dir("split_fail") + "/out.db3";
    std::atomic<int>  errors{0};
    std::string       what;

    BagRecorder rec(node_);
    rec.set_max_size_bytes(kSplitBytes);
    rec.set_error_callback(
        [&](const std::string& text)
        {
            what = text;
            ++errors;
        });
    ASSERT_TRUE(rec.start(path, {"/rec_split_fail"})) << rec.last_error();
    const std::vector<uint8_t> bytes(kMessageBytes, 7);
    ASSERT_TRUE(rec.enqueue_message("/rec_split_fail", 1, bytes.data(), bytes.size()));
    while (rec.recorded_message_count() == 0 && rec.is_recording())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    fs::remove_all(path);
    for (int i = 0; i < 300 && rec.is_recording(); ++i)
    {
        rec.enqueue_message("/rec_split_fail", 2 + i, bytes.data(), bytes.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_FALSE(rec.is_recording());
    rec.stop();   // `what` is written on the recording thread

    EXPECT_EQ(errors.load(), 1);
    EXPECT_NE(what.find("Recording ended"), std::string::npos) << what;
}

// ===========================================================================
// Suite 7: A new file after a time
// ===========================================================================

TEST_F(BagRecorderTest, AutoSplit_ByDuration)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_split_dur", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string path = make_tmp_dir("split_dur") + "/out.db3";
    BagRecorder       rec(node_);
    rec.set_max_duration_seconds(0.5);   // a whole second for rosbag2
    ASSERT_TRUE(rec.start(path, {"/rec_split_dur"})) << rec.last_error();
    const uint8_t bytes[8] = {0};
    for (int64_t i = 0; i < 10; ++i)
        ASSERT_TRUE(
            rec.enqueue_message("/rec_split_dur", 1 + i * 400'000'000, bytes, sizeof(bytes)));
    rec.stop();

    EXPECT_GE(rec.split_index(), 2u);
    EXPECT_EQ(messages_in_bag(path, "/rec_split_dur"), 10u);
}

// ===========================================================================
// Suite 8: Callbacks
// ===========================================================================

TEST_F(BagRecorderTest, ErrorCallback_NotFiredOnSuccess)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_err_cb", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("err_cb");
    const std::string path = dir + "/out.db3";

    std::atomic<int> error_count{0};
    BagRecorder      rec(node_);
    rec.set_error_callback([&](const std::string&) { ++error_count; });

    ASSERT_TRUE(rec.start(path, {"/rec_err_cb"})) << rec.last_error();

    std_msgs::msg::Float64 msg;
    msg.data = 99.0;
    pub->publish(msg);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    rec.stop();
    EXPECT_EQ(error_count.load(), 0);
}

// ===========================================================================
// Suite 9: Storage ID detection
// ===========================================================================

TEST_F(BagRecorderTest, StorageId_Db3Extension)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_db3", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("db3_ext");
    const std::string path = dir + "/out.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_db3"})) << rec.last_error();
    rec.stop();
}

TEST_F(BagRecorderTest, StorageId_McapExtension)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_mcap", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("mcap_ext");
    const std::string path = dir + "/out.mcap";

    BagRecorder rec(node_);
    // May fail if mcap plugin not installed — treat as acceptable
    const bool ok = rec.start(path, {"/rec_mcap"});
    if (ok)
    {
        rec.stop();
    }
    // Either success (mcap plugin present) or graceful error — not a crash
}

TEST_F(BagRecorderTest, StorageId_Override)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_override", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("override_id");
    const std::string path = dir + "/out.bag";   // no recognised extension

    BagRecorder rec(node_);
    rec.set_storage_id("sqlite3");   // explicit override
    ASSERT_TRUE(rec.start(path, {"/rec_override"})) << rec.last_error();
    rec.stop();
}

// ===========================================================================
// Suite 10: Re-use (start → stop → start again)
// ===========================================================================

TEST_F(BagRecorderTest, Reuse_StartStopStart)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_reuse", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    BagRecorder rec(node_);

    const std::string dir1  = make_tmp_dir("reuse1");
    const std::string path1 = dir1 + "/out.db3";

    ASSERT_TRUE(rec.start(path1, {"/rec_reuse"})) << rec.last_error();
    EXPECT_TRUE(rec.is_recording());
    rec.stop();
    EXPECT_FALSE(rec.is_recording());

    const std::string dir2  = make_tmp_dir("reuse2");
    const std::string path2 = dir2 + "/out.db3";

    ASSERT_TRUE(rec.start(path2, {"/rec_reuse"})) << rec.last_error();
    EXPECT_TRUE(rec.is_recording());
    EXPECT_EQ(rec.recording_path(), path2);
    rec.stop();
}

TEST_F(BagRecorderTest, Reuse_StatsClearedOnNewStart)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_stats_clear", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    BagRecorder rec(node_);

    // First recording — publish some messages
    const std::string dir1 = make_tmp_dir("stats_clear1");
    ASSERT_TRUE(rec.start(dir1 + "/out.db3", {"/rec_stats_clear"})) << rec.last_error();
    for (int i = 0; i < 5; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i);
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    rec.stop();

    // Second recording — stats should reset
    const std::string dir2 = make_tmp_dir("stats_clear2");
    ASSERT_TRUE(rec.start(dir2 + "/out.db3", {"/rec_stats_clear"})) << rec.last_error();
    EXPECT_EQ(rec.recorded_message_count(), 0u);
    EXPECT_EQ(rec.recorded_bytes(), 0u);
    EXPECT_EQ(rec.split_index(), 0u);
    rec.stop();
}

// ===========================================================================
// Suite 11: Edge cases
// ===========================================================================

TEST_F(BagRecorderTest, EdgeCase_DestroyWhileRecording)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_destroy", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("destroy");
    const std::string path = dir + "/out.db3";

    {
        BagRecorder rec(node_);
        ASSERT_TRUE(rec.start(path, {"/rec_destroy"})) << rec.last_error();
        std_msgs::msg::Float64 msg;
        msg.data = 1.0;
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        // rec destroyed here without explicit stop — must not crash
    }
}

TEST_F(BagRecorderTest, EdgeCase_ClearError)
{
    BagRecorder rec(node_);
    // Trigger an error
    EXPECT_FALSE(rec.start("", {"/topic"}));
    EXPECT_FALSE(rec.last_error().empty());
    rec.clear_error();
    EXPECT_TRUE(rec.last_error().empty());
}

TEST_F(BagRecorderTest, EdgeCase_MultipleTopics_Db3)
{
    auto pub1 = node_->create_publisher<std_msgs::msg::Float64>("/rec_mt_a", 10);
    auto pub2 = node_->create_publisher<std_msgs::msg::Float64>("/rec_mt_b", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const std::string dir  = make_tmp_dir("multi_topic");
    const std::string path = dir + "/out.db3";

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_mt_a", "/rec_mt_b"})) << rec.last_error();
    EXPECT_EQ(rec.recorded_topics().size(), 2u);

    for (int i = 0; i < 5; ++i)
    {
        std_msgs::msg::Float64 ma, mb;
        ma.data = static_cast<double>(i);
        mb.data = static_cast<double>(i) * 2;
        pub1->publish(ma);
        pub2->publish(mb);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_GE(rec.recorded_message_count(), 5u);

    rec.stop();
}

// ===========================================================================
// Suite 12: RecordingState enum coverage
// ===========================================================================

TEST_F(BagRecorderTest, StateEnum_AllValues)
{
    EXPECT_NE(RecordingState::Idle, RecordingState::Recording);
    EXPECT_NE(RecordingState::Idle, RecordingState::Stopping);
    EXPECT_NE(RecordingState::Recording, RecordingState::Stopping);
}

TEST_F(BagRecorderTest, StateEnum_IdleAfterStop)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_state", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const std::string dir = make_tmp_dir("state_enum");
    BagRecorder       rec(node_);
    ASSERT_TRUE(rec.start(dir + "/out.db3", {"/rec_state"})) << rec.last_error();
    EXPECT_EQ(rec.state(), RecordingState::Recording);
    rec.stop();
    EXPECT_EQ(rec.state(), RecordingState::Idle);
}

// ===========================================================================
// Suite 12b: Writer queue (bounded, drop-and-count)
// ===========================================================================

TEST_F(BagRecorderTest, Queue_DefaultBounds)
{
    BagRecorder rec(node_);
    EXPECT_GT(rec.max_queue_messages(), 0u);
    EXPECT_GT(rec.max_queue_bytes(), 0u);
    EXPECT_EQ(rec.dropped_message_count(), 0u);
    EXPECT_EQ(rec.queued_message_count(), 0u);
}

TEST_F(BagRecorderTest, Queue_NotAcceptingWhenIdle)
{
    BagRecorder   rec(node_);
    const uint8_t bytes[8] = {0};
    EXPECT_FALSE(rec.enqueue_message("/rec_idle", 1, bytes, sizeof(bytes)));
    EXPECT_EQ(rec.queued_message_count(), 0u);
}

TEST_F(BagRecorderTest, Queue_OverflowDropsAndCounts)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_overflow", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    BagRecorder rec(node_);
    rec.set_max_queue_messages(3);
    ASSERT_TRUE(rec.start(make_tmp_dir("overflow") + "/out.db3", {"/rec_overflow"}))
        << rec.last_error();
    rec.set_writer_paused_for_test(true);

    const uint8_t bytes[8] = {0};
    int           accepted = 0;
    for (int i = 0; i < 10; ++i)
        if (rec.enqueue_message("/rec_overflow", 1000 + i, bytes, sizeof(bytes)))
            ++accepted;

    EXPECT_EQ(accepted, 3);
    EXPECT_EQ(rec.queued_message_count(), 3u);
    EXPECT_EQ(rec.dropped_message_count(), 7u);

    rec.set_writer_paused_for_test(false);
    rec.stop();
    EXPECT_EQ(rec.queued_message_count(), 0u);
}

TEST_F(BagRecorderTest, Queue_ByteBoundDrops)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_byte_bound", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    BagRecorder rec(node_);
    rec.set_max_queue_bytes(20);
    ASSERT_TRUE(rec.start(make_tmp_dir("byte_bound") + "/out.db3", {"/rec_byte_bound"}))
        << rec.last_error();
    rec.set_writer_paused_for_test(true);

    const uint8_t bytes[8] = {0};
    int           accepted = 0;
    for (int i = 0; i < 5; ++i)
        if (rec.enqueue_message("/rec_byte_bound", i, bytes, sizeof(bytes)))
            ++accepted;

    EXPECT_GE(accepted, 1);
    EXPECT_LT(accepted, 5);
    EXPECT_EQ(rec.dropped_message_count(), static_cast<uint64_t>(5 - accepted));

    rec.set_writer_paused_for_test(false);
    rec.stop();
}

TEST_F(BagRecorderTest, Queue_StopFlushesWithoutDrops)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_flush", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(make_tmp_dir("flush") + "/out.db3", {"/rec_flush"})) << rec.last_error();
    rec.set_writer_paused_for_test(true);

    for (int i = 0; i < 5; ++i)
    {
        std_msgs::msg::Float64 msg;
        msg.data = static_cast<double>(i);
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_GE(rec.queued_message_count(), 1u);   // held back by the paused writer

    rec.stop();   // drains the queue even though the writer was held
    EXPECT_EQ(rec.queued_message_count(), 0u);
    EXPECT_EQ(rec.dropped_message_count(), 0u);
}

TEST_F(BagRecorderTest, Queue_DropCountResetsOnStart)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_drop_reset", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    BagRecorder rec(node_);
    rec.set_max_queue_messages(1);
    ASSERT_TRUE(rec.start(make_tmp_dir("drop_reset1") + "/out.db3", {"/rec_drop_reset"}))
        << rec.last_error();
    rec.set_writer_paused_for_test(true);
    const uint8_t bytes[4] = {0};
    for (int i = 0; i < 4; ++i)
        rec.enqueue_message("/rec_drop_reset", i, bytes, sizeof(bytes));
    EXPECT_EQ(rec.dropped_message_count(), 3u);
    rec.set_writer_paused_for_test(false);
    rec.stop();

    ASSERT_TRUE(rec.start(make_tmp_dir("drop_reset2") + "/out.db3", {"/rec_drop_reset"}))
        << rec.last_error();
    EXPECT_EQ(rec.dropped_message_count(), 0u);
    EXPECT_EQ(rec.queued_message_count(), 0u);
    rec.stop();
}

// ===========================================================================
// Suite 12c: Every kind of publisher, and topics that cannot be recorded
// ===========================================================================

TEST_F(BagRecorderTest, Recording_BestEffortAndLatchedTopicsAreInTheBag)
{
    using Float64    = std_msgs::msg::Float64;
    auto best_effort = node_->create_publisher<Float64>("/rec_be", rclcpp::QoS(10).best_effort());
    auto latched = node_->create_publisher<Float64>("/rec_tl", rclcpp::QoS(1).transient_local());
    auto plain   = node_->create_publisher<Float64>("/rec_rel", 10);
    latched->publish(Float64());   // before the recording, and never again
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    const std::string path = make_tmp_dir("qos") + "/bag";
    BagRecorder       rec(node_);
    ASSERT_TRUE(rec.start(path, {"/rec_be", "/rec_tl", "/rec_rel"})) << rec.last_error();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (int i = 0; i < 10; ++i)
    {
        best_effort->publish(Float64());
        plain->publish(Float64());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    rec.stop();

    EXPECT_EQ(messages_in_bag(path, "/rec_be"), 10u);
    EXPECT_EQ(messages_in_bag(path, "/rec_tl"), 1u);
    EXPECT_EQ(messages_in_bag(path, "/rec_rel"), 10u);
}

// What the bag (its folder, or one of its files) says of `topic`.
static rosbag2_storage::TopicMetadata stored_topic(const std::string& uri,
                                                   const std::string& storage_id,
                                                   const std::string& topic)
{
    rosbag2_storage::StorageOptions options;
    options.uri        = uri;
    options.storage_id = storage_id;
    rosbag2_cpp::Reader reader;
    reader.open(options);
    for (const auto& stored : reader.get_all_topics_and_types())
    {
        if (stored.name == topic)
            return stored;
    }
    ADD_FAILURE() << topic << " is not in " << uri;
    return {};
}

// The stored offers, the strongest first.
static std::vector<TopicQos> stored_offers(const rosbag2_storage::TopicMetadata& topic)
{
    std::vector<TopicQos> offers;
    #if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
    for (const rclcpp::QoS& qos : topic.offered_qos_profiles)
    {
        offers.push_back({qos.reliability() == rclcpp::ReliabilityPolicy::Reliable,
                          qos.durability() == rclcpp::DurabilityPolicy::TransientLocal});
    }
    #else
    std::istringstream words(topic.offered_qos_profiles);
    for (std::string word; words >> word;)
    {
        int value = 0;
        if (word == "reliability:" && words >> value)
            offers.push_back({value == RMW_QOS_POLICY_RELIABILITY_RELIABLE, false});
        else if (word == "durability:" && words >> value)
            offers.back().transient_local = value == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
    }
    #endif
    std::sort(offers.begin(),
              offers.end(),
              [](const TopicQos& a, const TopicQos& b)
              { return a.reliable + a.transient_local > b.reliable + b.transient_local; });
    return offers;
}

// `ros2 bag play` publishes with the QoS that it finds in the bag.
TEST_F(BagRecorderTest, TheBagKeepsTheQosOfEveryPublisher)
{
    using Float64 = std_msgs::msg::Float64;
    auto latched =
        node_->create_publisher<Float64>("/rec_q_tl", rclcpp::QoS(1).reliable().transient_local());
    auto best_effort = node_->create_publisher<Float64>("/rec_q_be", rclcpp::QoS(5).best_effort());
    auto two_a       = node_->create_publisher<Float64>("/rec_q_two", rclcpp::QoS(5).best_effort());
    auto two_b =
        node_->create_publisher<Float64>("/rec_q_two", rclcpp::QoS(1).reliable().transient_local());
    latched->publish(Float64());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    const std::vector<TopicQos> keeps{{true, true}};
    const std::vector<TopicQos> loses{{false, false}};
    const std::vector<TopicQos> both{{true, true}, {false, false}};
    for (const std::string& storage : installed_storages())
    {
        SCOPED_TRACE(storage);
        const std::string path = make_tmp_dir("offers_" + storage) + "/bag";
        BagRecorder       rec(node_);
        rec.set_storage_id(storage);
        rec.set_max_size_bytes(kSplitBytes);
        ASSERT_TRUE(rec.start(path, {"/rec_q_tl", "/rec_q_be", "/rec_q_two"})) << rec.last_error();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::vector<uint8_t> bytes(kMessageBytes, 0);
        for (int i = 0; i < 20 && rec.split_index() == 0; ++i)
        {
            rec.enqueue_message("/rec_q_be", 1 + i, bytes.data(), bytes.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        rec.stop();

        ASSERT_EQ(rec.split_index(), 1u);
        std::vector<std::string> uris{path};
        for (const auto& entry : fs::directory_iterator(path))
        {
            if (entry.path().extension() != ".yaml")
                uris.push_back(entry.path().string());   // a file on its own, without metadata.yaml
        }
        EXPECT_EQ(uris.size(), 3u);
        for (const std::string& uri : uris)
        {
            SCOPED_TRACE(uri);
            EXPECT_EQ(stored_offers(stored_topic(uri, storage, "/rec_q_tl")), keeps);
            EXPECT_EQ(stored_offers(stored_topic(uri, storage, "/rec_q_be")), loses);
            EXPECT_EQ(stored_offers(stored_topic(uri, storage, "/rec_q_two")), both);
    #if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
            EXPECT_EQ(stored_topic(uri, storage, "/rec_q_tl").type_description_hash.substr(0, 7),
                      "RIHS01_");
    #endif
        }
    }
}

// A topic that somebody listens to is known before the node that publishes it runs.
TEST_F(BagRecorderTest, TheBagKeepsTheQosOfAPublisherThatCameLater)
{
    using Float64    = std_msgs::msg::Float64;
    const auto qos   = rclcpp::QoS(1).reliable().transient_local();
    auto       heard = node_->create_subscription<Float64>("/rec_q_late",
                                                     qos,
                                                     [](std::shared_ptr<const Float64>) {});
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    for (const std::string& storage : installed_storages())
    {
        SCOPED_TRACE(storage);
        const std::string path = make_tmp_dir("late_" + storage) + "/bag";
        BagRecorder       rec(node_);
        rec.set_storage_id(storage);
        ASSERT_TRUE(rec.start(path, {"/rec_q_late"})) << rec.last_error();
        auto latched = node_->create_publisher<Float64>("/rec_q_late", qos);
        latched->publish(Float64());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (rec.recorded_message_count() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        rec.stop();

        EXPECT_EQ(rec.recorded_message_count(), 1u) << rec.last_error();
        const std::vector<TopicQos> keeps{{true, true}};
        EXPECT_EQ(stored_offers(stored_topic(path, storage, "/rec_q_late")), keeps);
    }
}

    #if defined(SPECTRA_ROSBAG2_RECV_TIMESTAMP)
// What a build for Humble writes, read by the rosbag2 of this one (5: Humble's version).
TEST(BagQosText, IsReadBackByRosbag2)
{
    const std::vector<rclcpp::QoS> offered{
        rclcpp::QoS(1).reliable().transient_local(),
        rclcpp::QoS(5).best_effort().deadline(rclcpp::Duration(2, 500)),
    };
    const std::string text = bag_compat::qos_profiles_yaml(offered);
    EXPECT_EQ(rosbag2_storage::to_rclcpp_qos_vector(text, 5), offered) << text;
    EXPECT_TRUE(bag_compat::qos_profiles_yaml({}).empty());
}
    #endif

TEST_F(BagRecorderTest, Start_SkipsATopicThatCannotBeRecorded)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_there", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(make_tmp_dir("skip") + "/bag", {"/rec_gone", "/rec_there"}))
        << rec.last_error();
    EXPECT_EQ(rec.recorded_topics(), std::vector<std::string>{"/rec_there"});
}

TEST_F(BagRecorderTest, StatusDoesNotWaitForTheDisk)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_slow", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // The split callback runs in the middle of the writer's work: a slow disk.
    std::atomic<bool> writing{false};
    BagRecorder       rec(node_);
    rec.set_max_size_bytes(kSplitBytes);
    rec.set_split_callback(
        [&](const RecordingSplitInfo&)
        {
            writing = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        });
    ASSERT_TRUE(rec.start(make_tmp_dir("slow") + "/bag", {"/rec_slow"})) << rec.last_error();
    const std::vector<uint8_t> bytes(kMessageBytes, 0);
    ASSERT_TRUE(rec.enqueue_message("/rec_slow", 1, bytes.data(), bytes.size()));
    ASSERT_TRUE(rec.enqueue_message("/rec_slow", 2, bytes.data(), bytes.size()));
    while (!writing)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(rec.is_recording());
    EXPECT_EQ(rec.recorded_message_count(), 1u);
    EXPECT_EQ(rec.recorded_bytes(), kMessageBytes);
    EXPECT_GT(rec.elapsed_seconds(), 0.0);
    EXPECT_EQ(rec.recorded_topics().size(), 1u);
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::milliseconds(200));
}

// A bag with a hole that nobody sees is worse than one that ends with a message.
TEST_F(BagRecorderTest, AFailedWriteEndsTheRecording)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_fail", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::mutex  mutex;
    std::string reported;
    BagRecorder rec(node_);
    rec.set_error_callback(
        [&](const std::string& error)
        {
            std::lock_guard<std::mutex> lock(mutex);
            reported = error;
        });
    ASSERT_TRUE(rec.start(make_tmp_dir("fail") + "/bag", {"/rec_fail"})) << rec.last_error();
    const uint8_t bytes[8] = {0};
    ASSERT_TRUE(rec.enqueue_message("/rec_fail", 1, bytes, sizeof(bytes)));
    // The writer refuses a topic it was not told of.
    ASSERT_TRUE(rec.enqueue_message("/not_in_the_bag", 2, bytes, sizeof(bytes)));
    for (int i = 0; i < 500 && rec.is_recording(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    EXPECT_FALSE(rec.is_recording());
    EXPECT_FALSE(rec.enqueue_message("/rec_fail", 3, bytes, sizeof(bytes)));
    EXPECT_EQ(rec.recorded_message_count(), 1u);
    rec.stop();
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_NE(reported.find("Recording ended"), std::string::npos) << reported;
}

// ===========================================================================
// Suite 12d: A disk that takes no more
// ===========================================================================

TEST_F(BagRecorderTest, AFullDiskEndsTheRecordingAndTheBagOpens)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_full", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    constexpr uint64_t kMoreThanThereIs = uint64_t{1} << 62;

    BagRecorder       rec(node_);
    const std::string refused = make_tmp_dir("full") + "/bag";
    rec.set_min_free_bytes(kMoreThanThereIs);
    EXPECT_FALSE(rec.start(refused, {"/rec_full"}));
    EXPECT_NE(rec.last_error().find("the disk is full"), std::string::npos) << rec.last_error();
    EXPECT_FALSE(fs::exists(refused));

    const std::string path = make_tmp_dir("full") + "/bag";
    std::atomic<int>  errors{0};
    rec.set_error_callback([&](const std::string&) { ++errors; });
    rec.set_min_free_bytes(0);
    ASSERT_TRUE(rec.start(path, {"/rec_full"})) << rec.last_error();
    const std::vector<uint8_t> bytes(kMessageBytes, 7);
    ASSERT_TRUE(rec.enqueue_message("/rec_full", 1, bytes.data(), bytes.size()));
    while (rec.recorded_message_count() == 0 && rec.is_recording())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    rec.set_min_free_bytes(kMoreThanThereIs);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (rec.is_recording() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(rec.is_recording());
    rec.stop();
    EXPECT_EQ(errors, 1);
    EXPECT_NE(rec.last_error().find("the disk is full"), std::string::npos) << rec.last_error();
    EXPECT_EQ(messages_in_bag(path, "/rec_full"), 1u);
}

    #if defined(__linux__)
// Writes past this size fail while it lives, as on a full disk.
class FileSizeLimit
{
   public:
    explicit FileSizeLimit(rlim_t bytes)
    {
        old_signal_ = std::signal(SIGXFSZ, SIG_IGN);
        getrlimit(RLIMIT_FSIZE, &old_);
        const rlimit limit{bytes, old_.rlim_max};
        setrlimit(RLIMIT_FSIZE, &limit);
    }
    ~FileSizeLimit()
    {
        setrlimit(RLIMIT_FSIZE, &old_);
        std::signal(SIGXFSZ, old_signal_);
    }

   private:
    rlimit old_{};
    void (*old_signal_)(int){nullptr};
};

TEST_F(BagRecorderTest, AWriteThatDoesNotReachTheDiskIsReported)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_limit", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const std::vector<uint8_t> bytes(10000, 7);
    for (const std::string& storage : installed_storages())
    {
        // More than what the storage keeps in memory, and less.
        for (const int count : {4000, 300})
        {
            SCOPED_TRACE(storage + " " + std::to_string(count));
            std::mutex  mutex;
            std::string reported;
            BagRecorder rec(node_);
            rec.set_storage_id(storage);
            rec.set_error_callback(
                [&](const std::string& error)
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    reported = error;
                });
            ASSERT_TRUE(rec.start(make_tmp_dir("limit") + "/bag", {"/rec_limit"}))
                << rec.last_error();
            {
                const FileSizeLimit limit(1000000);
                for (int i = 0; i < count; ++i)
                {
                    rec.enqueue_message("/rec_limit", 1 + i, bytes.data(), bytes.size());
                    if (i % 100 == 0)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                rec.stop();
            }
            std::lock_guard<std::mutex> lock(mutex);
            EXPECT_FALSE(reported.empty());
            EXPECT_FALSE(rec.last_error().empty());
        }
    }
}
    #endif

TEST_F(BagRecorderTest, TopicStatusNamesWhatIsMissing)
{
    auto heard  = node_->create_publisher<std_msgs::msg::Float64>("/rec_heard", 10);
    auto silent = node_->create_publisher<std_msgs::msg::Float64>("/rec_silent", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(make_tmp_dir("status") + "/bag",
                          {"/rec_heard", "/rec_silent", "/rec_gone", "/rec_heard"}))
        << rec.last_error();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    heard->publish(std_msgs::msg::Float64());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    rec.stop();

    const std::vector<RecordedTopic> topics = rec.topic_status();
    ASSERT_EQ(topics.size(), 3u);
    EXPECT_EQ(count_recorded(topics), 2u);
    EXPECT_EQ(topics[0].messages, 1u);
    EXPECT_EQ(topics[1].messages, 0u);
    EXPECT_EQ(topics[1].publishers, 1u);
    EXPECT_TRUE(topics[1].skipped.empty());
    EXPECT_FALSE(topics[2].skipped.empty());
    EXPECT_EQ(silent_topics_text(topics), "No messages from /rec_silent, /rec_gone");
}

TEST_F(BagRecorderTest, Recording_FollowsAPublisherThatOffersLess)
{
    auto reliable = node_->create_publisher<std_msgs::msg::Float64>("/rec_mixed", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    BagRecorder rec(node_);
    ASSERT_TRUE(rec.start(make_tmp_dir("mixed") + "/bag", {"/rec_mixed"})) << rec.last_error();
    auto best_effort =
        node_->create_publisher<std_msgs::msg::Float64>("/rec_mixed",
                                                        rclcpp::QoS(10).best_effort());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (rec.recorded_message_count() == 0 && std::chrono::steady_clock::now() < deadline)
    {
        best_effort->publish(std_msgs::msg::Float64());
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT_GT(rec.recorded_message_count(), 0u);
}

TEST_F(BagRecorderTest, RequestStopWritesTheRestInTheBackground)
{
    auto pub = node_->create_publisher<std_msgs::msg::Float64>("/rec_bg", 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::atomic<bool> hold{true};
    const std::string path = make_tmp_dir("background") + "/bag";
    BagRecorder       rec(node_);
    rec.set_max_size_bytes(kSplitBytes);   // a split before the second message
    rec.set_split_callback(
        [&](const RecordingSplitInfo&)
        {
            while (hold)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
    // No ASSERT while the callback holds: leaving the test here would wait for it forever.
    EXPECT_TRUE(rec.start(path, {"/rec_bg"})) << rec.last_error();
    const std::vector<uint8_t> bytes(kMessageBytes, 0);
    for (int i = 0; i < 5; ++i)
        EXPECT_TRUE(rec.enqueue_message("/rec_bg", 1 + i, bytes.data(), bytes.size()));

    rec.request_stop();
    EXPECT_EQ(rec.state(), RecordingState::Stopping);
    EXPECT_FALSE(rec.is_recording());
    EXPECT_FALSE(rec.start(path + "2", {"/rec_bg"}));   // one at a time

    hold                = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (rec.state() != RecordingState::Idle && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(rec.state(), RecordingState::Idle);
    EXPECT_EQ(rec.recorded_message_count(), 5u);
    EXPECT_EQ(rec.dropped_message_count(), 0u);
    EXPECT_EQ(messages_in_bag(path, "/rec_bg"), 5u);
}

TEST(RecordedTopicsText, NamesAFewAndCountsTheRest)
{
    std::vector<RecordedTopic> topics;
    EXPECT_EQ(silent_topics_text(topics), "");
    for (const char* name : {"/a", "/b", "/c", "/d", "/e"})
        topics.push_back({.name = name});
    topics[1].messages = 7;
    EXPECT_EQ(silent_topics_text(topics), "No messages from /a, /c, /d and 1 more topic");
    EXPECT_EQ(silent_topics_text(topics, 2), "No messages from /a, /c and 2 more topics");
}

// ===========================================================================
// Suite 13: RecordingSplitInfo struct
// ===========================================================================

TEST(RecordingSplitInfoTest, DefaultFields)
{
    RecordingSplitInfo info;
    EXPECT_TRUE(info.closed_path.empty());
    EXPECT_TRUE(info.new_path.empty());
    EXPECT_EQ(info.split_index, 0u);
    EXPECT_EQ(info.messages_in_closed, 0u);
    EXPECT_EQ(info.bytes_in_closed, 0u);
}

TEST(RecordingSplitInfoTest, Copyable)
{
    RecordingSplitInfo a;
    a.closed_path        = "old.db3";
    a.new_path           = "new.db3";
    a.split_index        = 2u;
    a.messages_in_closed = 100u;
    a.bytes_in_closed    = 4096u;

    const RecordingSplitInfo b = a;
    EXPECT_EQ(b.closed_path, "old.db3");
    EXPECT_EQ(b.new_path, "new.db3");
    EXPECT_EQ(b.split_index, 2u);
    EXPECT_EQ(b.messages_in_closed, 100u);
    EXPECT_EQ(b.bytes_in_closed, 4096u);
}

// ===========================================================================
// main
// ===========================================================================

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new RclcppEnvironment);
    return RUN_ALL_TESTS();
}

#else   // SPECTRA_ROS2_BAG not defined — stub tests only

// ============================================================================
// Stub tests (SPECTRA_ROS2_BAG absent) — validate the no-op API compiles and
// behaves correctly.  Uses GTest::gtest_main (no custom main).
// ============================================================================

    #include <gtest/gtest.h>
    #include "bag_recorder.hpp"

using namespace spectra::adapters::ros2;

TEST(BagRecorderStub, DefaultState)
{
    BagRecorder rec(nullptr);
    EXPECT_EQ(rec.state(), RecordingState::Idle);
    EXPECT_FALSE(rec.is_recording());
}

TEST(BagRecorderStub, StartReturnsFalse)
{
    BagRecorder rec(nullptr);
    EXPECT_FALSE(rec.start("/tmp/test.db3", {"/topic"}));
}

TEST(BagRecorderStub, StopIsNoop)
{
    BagRecorder rec(nullptr);
    EXPECT_NO_THROW(rec.stop());
}

TEST(BagRecorderStub, ZeroStats)
{
    BagRecorder rec(nullptr);
    EXPECT_EQ(rec.recorded_message_count(), 0u);
    EXPECT_EQ(rec.recorded_bytes(), 0u);
    EXPECT_DOUBLE_EQ(rec.elapsed_seconds(), 0.0);
    EXPECT_EQ(rec.split_index(), 0u);
    EXPECT_TRUE(rec.recorded_topics().empty());
}

TEST(BagRecorderStub, LastErrorSet)
{
    BagRecorder rec(nullptr);
    EXPECT_FALSE(rec.last_error().empty());
}

TEST(BagRecorderStub, ClearError)
{
    BagRecorder rec(nullptr);
    rec.clear_error();
    EXPECT_TRUE(rec.last_error().empty());
}

TEST(BagRecorderStub, CallbacksAccepted)
{
    BagRecorder rec(nullptr);
    EXPECT_NO_THROW(rec.set_split_callback([](const RecordingSplitInfo&) {}));
    EXPECT_NO_THROW(rec.set_error_callback([](const std::string&) {}));
}

TEST(BagRecorderStub, QueueApiIsInert)
{
    BagRecorder   rec(nullptr);
    const uint8_t bytes[4] = {0};
    rec.set_max_queue_messages(5);
    rec.set_max_queue_bytes(100);
    rec.set_writer_paused_for_test(true);
    EXPECT_FALSE(rec.enqueue_message("/t", 1, bytes, sizeof(bytes)));
    EXPECT_EQ(rec.dropped_message_count(), 0u);
    EXPECT_EQ(rec.queued_message_count(), 0u);
}

TEST(BagRecorderStub, ConfigGettersSetters)
{
    BagRecorder rec(nullptr);
    rec.set_max_size_bytes(1024u);
    EXPECT_EQ(rec.max_size_bytes(), 0u);   // stub always returns 0

    rec.set_max_duration_seconds(30.0);
    EXPECT_DOUBLE_EQ(rec.max_duration_seconds(), 0.0);   // stub always 0

    rec.set_reliable_qos(false);
    EXPECT_TRUE(rec.reliable_qos());   // stub always true

    rec.set_storage_id("mcap");
    EXPECT_TRUE(rec.storage_id().empty());   // stub always empty
}

#endif   // SPECTRA_ROS2_BAG
