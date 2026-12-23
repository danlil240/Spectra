#include "ros_plugin_bag.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>

#include "bag_player.hpp"
#include "bag_reader.hpp"
#include "ros_core.hpp"
#include "ros_panels.hpp"

namespace spectra::adapters::ros2
{

RosPluginBag::RosPluginBag(RosCore& core) : core_(core)
{
#ifdef SPECTRA_ROS2_BAG
    if (BagPlayer* player = core_.bag_player())
    {
        player->set_on_raw_message(
            [this](const BagMessage& msg)
            {
                BagPlayer* p = core_.bag_player();
                if (!p || !p->is_open())
                    return;
                for (RosPanels* panels : windows_)
                    panels->ingest_bag_message(msg, p->metadata().start_time_ns);
            });
    }
#endif
}

RosPluginBag::~RosPluginBag()
{
    close();
    if (BagPlayer* player = core_.bag_player())
        player->set_on_raw_message({});
}

bool RosPluginBag::is_open() const
{
    const BagPlayer* player = core_.bag_player();
    return player && player->is_open();
}

bool RosPluginBag::open(const std::string& path, std::string& error)
{
    BagPlayer* player = core_.bag_player();
    if (!player)
    {
        error = "ROS 2 bags are not available in this build";
        return false;
    }
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec))
    {
        error = "No such file: " + path;
        return false;
    }
    {
        // Not a bag (an MCAP file of another kind, say): the open bag stays.
        BagReader probe;
        if (!probe.open(path))
        {
            error = probe.last_error().empty() ? "Not a ROS 2 bag: " + path : probe.last_error();
            return false;
        }
    }
    close();
    if (!player->open(path))
    {
        error = player->last_error();
        if (error.empty())
            error = "Not a ROS 2 bag: " + path;
        return false;
    }
    path_ = path;
    ++generation_;
    lines_.clear();
    unread_.clear();

    // The TF tree shows the bag's frames, not the live graph's.
    core_.tf().stop();
    core_.tf().buffer().clear();
    if (BagDisplaySync* sync = core_.bag_display_sync())
        sync->open(path);
    for (RosPanels* panels : windows_)
        show_in(*panels);
    return true;
}

std::string RosPluginBag::topic_type(const std::string& topic) const
{
    const BagPlayer* player = core_.bag_player();
    if (!player || !player->is_open())
        return {};
    for (const BagTopicInfo& info : player->metadata().topics)
    {
        if (info.name == topic)
            return info.type;
    }
    return {};
}

void RosPluginBag::show_in(RosPanels& panels)
{
    panels.set_bag_mode(true);
    panels.bag_info().open_bag(path_);
    if (const BagPlayer* player = core_.bag_player())
        panels.set_bag_playhead(player->playhead_sec());
}

void RosPluginBag::close()
{
    BagPlayer* player = core_.bag_player();
    if (!player || (!player->is_open() && path_.empty()))
        return;
    player->stop();
    player->close();
    path_.clear();
    ++generation_;
    lines_.clear();
    unread_.clear();

    for (RosPanels* panels : windows_)
    {
        panels->set_bag_mode(false);
        panels->bag_info().close_bag();
    }
    if (BagDisplaySync* sync = core_.bag_display_sync())
    {
        sync->close();
        // Drop what the bag put into the TF buffer and the displays.
        core_.reset_bag_display_state();
    }
    // The live /tf subscription comes back; the buffer starts from live data.
    if (core_.initialized())
    {
        core_.tf().buffer().clear();
        core_.tf().start();
    }
}

void RosPluginBag::advance(double dt)
{
    BagPlayer* player = core_.bag_player();
    if (!player || !player->is_open())
        return;
    player->advance(dt);
    const double playhead = player->playhead_sec();
    for (RosPanels* panels : windows_)
        panels->set_bag_playhead(playhead);
}

void RosPluginBag::add_window(RosPanels& panels)
{
    if (std::find(windows_.begin(), windows_.end(), &panels) != windows_.end())
        return;
    windows_.push_back(&panels);
    if (is_open())
        show_in(panels);
}

void RosPluginBag::remove_window(RosPanels& panels)
{
    std::erase(windows_, &panels);
}

void RosPluginBag::fill_scene_frame(RosSceneFrame& frame) const
{
    const BagPlayer* player = core_.bag_player();
    frame.bag_mode          = player && player->is_open();
    frame.bag_playhead_sec  = frame.bag_mode ? player->playhead_sec() : 0.0;
}

std::string bag_storage_file(const std::string& folder)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(folder, ec))
        return {};
    std::vector<std::string> found;
    for (const auto& entry : fs::directory_iterator(folder, ec))
    {
        const std::string ext = entry.path().extension().string();
        if (entry.is_regular_file(ec) && (ext == ".db3" || ext == ".mcap"))
            found.push_back(entry.path().string());
    }
    std::sort(found.begin(), found.end());
    return found.empty() ? std::string() : found.front();
}

}   // namespace spectra::adapters::ros2
