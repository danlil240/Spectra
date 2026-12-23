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

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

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
    ~RosPluginBag();   // close()

    RosPluginBag(const RosPluginBag&)            = delete;
    RosPluginBag& operator=(const RosPluginBag&) = delete;

    // Opens a bag file or folder in place of the open one.  False with
    // `error` set when it is not a bag (the open bag then stays) or the
    // player cannot open it.
    bool               open(const std::string& path, std::string& error);
    void               close();
    bool               is_open() const;
    const std::string& path() const { return path_; }
    // The type of `topic` in the open bag; empty when none is open or it
    // does not have the topic.
    std::string topic_type(const std::string& topic) const;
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

    // Bag mode and playhead for the scene refresh.
    void fill_scene_frame(RosSceneFrame& frame) const;

   private:
    void show_in(RosPanels& panels);

    RosCore&                core_;
    std::vector<RosPanels*> windows_;
    std::string             path_;
    uint64_t                generation_ = 0;

    std::map<uint64_t, RosPlotSpec> lines_;
    std::set<uint64_t>              unread_;
};

// The storage file of a bag folder (its first .db3 or .mcap); empty when none.
std::string bag_storage_file(const std::string& folder);

}   // namespace spectra::adapters::ros2
