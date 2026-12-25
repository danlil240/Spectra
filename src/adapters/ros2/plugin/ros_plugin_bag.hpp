#pragma once

// RosPluginBag — the bag the ROS plugin has open, for the whole process.
//
// One bag at a time, in the core's BagPlayer: its playback drives the 3D
// scene and TF (the live /tf subscription pauses while a bag is open, as in
// spectra-ros), and every window's ROS panels follow it (Bag Info, Echo of
// bag messages, the playhead).  Closing it returns TF and the panels to live
// data.
//
// Threading: app thread (the player's callbacks run on it, from advance()).
// start_open() opens the bag on a thread of its own, as a large bag or one on a
// network drive takes long; advance() takes it over.

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "bag_feed.hpp"
#include "ros_plot_spec.hpp"

namespace spectra::adapters::ros2
{

class RosCore;
class RosPanels;
struct RosSceneFrame;

class RosPluginBag
{
   public:
    // `core` must be init()ed and outlive this.
    explicit RosPluginBag(RosCore& core);
    ~RosPluginBag();   // close(); waits for a bag that is being opened

    RosPluginBag(const RosPluginBag&)            = delete;
    RosPluginBag& operator=(const RosPluginBag&) = delete;

    // Opens a bag file or folder in place of the open one.  False with
    // `error` set when it is not a bag (the open bag then stays) or the
    // player cannot open it.
    bool open(const std::string& path, std::string& error);

    // The same in the background: `done` is called from advance() with what open()
    // would have given.  Until then the open bag stays and plays on.  In place of one
    // that is still being opened, whose `done` is never called.
    using Opened = std::function<void(bool ok, const std::string& error)>;
    void start_open(const std::string& path, Opened done);
    // Drops the bag that is being opened (rosbag2 cannot be interrupted: its thread
    // ends when it is through).
    void cancel_open();
    bool is_opening() const { return opening_.valid(); }
    // Its path and for how long; empty and 0 when none is being opened.
    const std::string& opening_path() const { return opening_path_; }
    double             opening_seconds() const;
    // Runs `fn` when no bag is being opened (any more): at once, or from advance().
    void when_opened(std::function<void()> fn);

    void               close();
    bool               is_open() const;
    const std::string& path() const { return path_; }
    // The type of `topic` in the open bag; empty when none is open or it
    // does not have the topic.
    std::string topic_type(const std::string& topic) const;
    // What is wrong with the open bag, once: a storage file is cut off, a type has another
    // definition here, messages of a plot are missing.  Empty when there is nothing (more).
    std::string take_warning();
    // To be handed out by take_warning().
    void warn(std::string text) { warnings_.push_back(std::move(text)); }
    // Changes whenever a bag is opened or closed.
    uint64_t generation() const { return generation_; }
    // What the lines of the open bag show, by Series::instance_id().  One list
    // for all windows: a line stays the bag's when its tab goes to another.
    std::map<uint64_t, RosPlotSpec>&       lines() { return lines_; }
    const std::map<uint64_t, RosPlotSpec>& lines() const { return lines_; }
    // Those of them that are still empty, as the window that read their data no
    // longer had them: the window that has one reads it again.
    std::set<uint64_t>& unread() { return unread_; }

    // Once per process tick: the player's step, and the playhead to the panels.
    void advance(double dt);

    // A window's panels follow the bag while they are added.
    void add_window(RosPanels& panels);
    void remove_window(RosPanels& panels);

    // The log messages of the bag are being read, for a Log Viewer that is on screen.
    bool reading_log() const { return reading_log_; }

    // Bag mode and playhead for the scene refresh.
    void fill_scene_frame(RosSceneFrame& frame) const;

   private:
    struct Loaded;
    using Opening = std::future<std::unique_ptr<Loaded>>;

    // Opens the readers; on any thread.
    static std::unique_ptr<Loaded> load(const std::string& path);
    // In place of the open bag, which stays when the new one could not be opened.
    bool install(Loaded& loaded, std::string& error);
    void finish_open();
    void show_in(RosPanels& panels);
    void read_log();

    RosCore&                core_;
    std::vector<RosPanels*> windows_;
    std::string             path_;
    uint64_t                bytes_      = 0;   // on disk
    uint64_t                generation_ = 0;

    Opening                               opening_;
    std::string                           opening_path_;
    std::chrono::steady_clock::time_point opening_since_;
    Opened                                opened_;
    std::deque<std::function<void()>>     when_opened_;
    std::vector<Opening>                  dropped_;   // cancelled, not through yet

    std::deque<std::string> warnings_;

    BagFeed log_;   // /rosout, open until all of it is read
    bool    reading_log_ = false;

    std::map<uint64_t, RosPlotSpec> lines_;
    std::set<uint64_t>              unread_;
};

// The storage file of a bag folder (its first .db3 or .mcap, or one of them as .zstd); empty when
// none.
std::string bag_storage_file(const std::string& folder);

}   // namespace spectra::adapters::ros2
