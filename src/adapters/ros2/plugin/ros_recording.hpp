#pragma once

// RosRecording — recording topics into a bag, one recording per process
// (BagRecorder on the plugin's node), and the Record Bag panel.
//
// Threading: app thread.  The recorder reports write errors from its own
// thread; take_error() hands them over.

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "recorded_topics.hpp"

namespace spectra::adapters::ros2
{

class BagRecorder;
class RosCore;

struct RosRecordingOptions
{
    std::string              path{};     // the bag folder to make; empty = default_recording_path()
    std::vector<std::string> topics{};   // empty = every topic there is now
    bool                     hidden{false};   // ... also those with a hidden name
    std::string              storage{};       // "mcap", "sqlite3"; empty = default_storage()
    double                   split_mb{0.0};   // a new file after this size; 0 = never
    double                   split_s{0.0};    // ... or this time
};

// "<folder>/rosbag2_2026_12_31-23_59_59", as `ros2 bag record` names a bag, in
// the home folder (the working directory without one).
std::string default_recording_path();
// `path`, or the first of path_2, path_3, ... that does not exist yet.
std::string next_free_path(const std::string& path);
// What `ros2 bag record` of this ROS distro writes: "mcap" or "sqlite3".
std::string default_storage();

class RosRecording
{
   public:
    explicit RosRecording(RosCore& core);   // `core` must outlive this
    ~RosRecording();                        // stop()

    RosRecording(const RosRecording&)            = delete;
    RosRecording& operator=(const RosRecording&) = delete;

    bool start(const RosRecordingOptions& options, std::string& error);
    // The bag is complete when saving() is false: the rest is written in the background.
    void stop();
    bool active() const;
    bool saving() const;
    // True once after a stop(), when the bag is complete.  Ask before take_error(): an error
    // of the last write says that it is not.
    bool take_finished();

    // The bag being recorded, or the last one; empty before the first.
    const std::string& path() const { return path_; }
    double             seconds() const;
    uint64_t           messages() const;
    uint64_t           bytes() const;
    uint64_t           dropped() const;
    uint64_t           queued() const;
    size_t             topic_count() const { return topic_count_; }
    // Every topic asked for, of the current or the last recording.
    std::vector<RecordedTopic> topics() const;
    // A write error since the last call; empty when there was none.
    std::string take_error();

   private:
    RosCore&                     core_;
    std::unique_ptr<BagRecorder> recorder_;   // made on the first start()
    std::string                  path_;
    size_t                       topic_count_{0};
    bool                         finishing_{false};
    std::mutex                   error_mutex_;
    std::string                  error_;
};

// The panel: what to record and where, start, stop, progress.  One per window.
class RosRecordPanel
{
   public:
    struct Actions
    {
        // Returns why it did not start; empty when it did.
        std::function<std::string(const RosRecordingOptions&)> start;
        std::function<void()>                                  stop;
        std::function<void(const std::string& path)>           open;   // the finished bag
    };
    RosRecordPanel(RosCore& core, RosRecording& recording, Actions actions);

    // Inside an ImGui frame; a no-op without ImGui.
    void draw(bool* p_open);

   private:
    void draw_running();
    void draw_topics();
    void draw_setup();

    RosCore&              core_;
    RosRecording&         recording_;
    Actions               actions_;
    bool                  all_topics_{true};
    bool                  hidden_topics_{false};
    std::set<std::string> chosen_;
    bool                  mcap_{default_storage() == "mcap"};
    double                split_mb_{0.0};
    double                split_s_{0.0};
    char                  path_[1024]{};
    std::string           start_error_;

    std::vector<RecordedTopic> shown_topics_;   // looked at twice a second
    double                     topics_time_{-1.0};
};

}   // namespace spectra::adapters::ros2
