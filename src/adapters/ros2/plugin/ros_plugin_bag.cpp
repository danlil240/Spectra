#include "ros_plugin_bag.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <system_error>
#include <utility>

#include "bag_disk_size.hpp"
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
    cancel_open();
    close();
    if (BagPlayer* player = core_.bag_player())
        player->set_on_raw_message({});
}

bool RosPluginBag::is_open() const
{
    const BagPlayer* player = core_.bag_player();
    return player && player->is_open();
}

struct RosPluginBag::Loaded
{
    std::string path;
    BagReader   player;
    BagReader   scene;
    uint64_t    bytes = 0;
    std::string error;   // empty: both readers are open

    std::vector<std::string> warnings;
};

std::unique_ptr<RosPluginBag::Loaded> RosPluginBag::load(const std::string& path)
{
    auto loaded  = std::make_unique<Loaded>();
    loaded->path = path;
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec))
    {
        loaded->error = "No such file: " + path;
        return loaded;
    }
    for (BagReader* reader : {&loaded->player, &loaded->scene})
    {
        if (reader->open(path))
            continue;
        loaded->error = reader->last_error();
        if (loaded->error.empty())
            loaded->error = "Not a ROS 2 bag: " + path;
        return loaded;
    }
    loaded->bytes = bag_size_on_disk(path);
#ifdef SPECTRA_ROS2_BAG
    if (std::string text = cut_off_text(path); !text.empty())
        loaded->warnings.push_back(std::move(text));
#endif
    loaded->player.check_types();
    std::set<std::string> types;
    for (const BagTopicInfo& topic : loaded->player.topics())
    {
        if (topic.other_definition)
            types.insert(topic.type);
    }
    if (!types.empty())
        loaded->warnings.push_back(std::format(
            "Recorded with another definition of {}{} than the installed one. Its values can be "
            "wrong.",
            *types.begin(),
            types.size() > 1 ? std::format(" and {} other types", types.size() - 1) : ""));
    return loaded;
}

bool RosPluginBag::open(const std::string& path, std::string& error)
{
    cancel_open();
    return install(*load(path), error);
}

void RosPluginBag::start_open(const std::string& path, Opened done)
{
    cancel_open();
    opening_path_  = path;
    opening_since_ = std::chrono::steady_clock::now();
    opened_        = std::move(done);
    opening_       = std::async(std::launch::async, &RosPluginBag::load, path);
}

void RosPluginBag::cancel_open()
{
    if (opening_.valid())
        dropped_.push_back(std::move(opening_));
    opening_ = {};
    opening_path_.clear();
    opened_ = {};
}

double RosPluginBag::opening_seconds() const
{
    if (!is_opening())
        return 0.0;
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - opening_since_).count();
}

void RosPluginBag::when_opened(std::function<void()> fn)
{
    if (is_opening() || !when_opened_.empty())
        when_opened_.push_back(std::move(fn));
    else
        fn();
}

void RosPluginBag::finish_open()
{
    const auto through = [](const Opening& o)
    { return o.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    std::erase_if(dropped_, through);

    if (is_opening() && through(opening_))
    {
        const std::unique_ptr<Loaded> loaded = opening_.get();
        const Opened                  done   = std::exchange(opened_, {});
        opening_path_.clear();
        std::string error;
        const bool  ok = install(*loaded, error);
        if (done)
            done(ok, error);
    }
    // One of them may open another bag, which the next ones wait for.
    while (!is_opening() && !when_opened_.empty())
    {
        const std::function<void()> fn = std::move(when_opened_.front());
        when_opened_.pop_front();
        fn();
    }
}

bool RosPluginBag::install(Loaded& loaded, std::string& error)
{
    BagPlayer* player = core_.bag_player();
    if (!player)
    {
        error = "ROS 2 bags are not available in this build";
        return false;
    }
    // Not a bag (an MCAP file of another kind, say): the open bag stays.
    if (!loaded.error.empty())
    {
        error = loaded.error;
        return false;
    }
    close();
    player->open(std::move(loaded.player), loaded.path);
    path_  = loaded.path;
    bytes_ = loaded.bytes;
    ++generation_;
    lines_.clear();
    unread_.clear();
    warnings_.assign(loaded.warnings.begin(), loaded.warnings.end());

    // The TF tree shows the bag's frames, not the live graph's.
    core_.tf().stop();
    core_.tf().buffer().clear();
    if (BagDisplaySync* sync = core_.bag_display_sync())
        sync->open(std::move(loaded.scene), path_);
    for (RosPanels* panels : windows_)
        show_in(*panels);
    return true;
}

std::string RosPluginBag::take_warning()
{
    if (warnings_.empty())
        return {};
    std::string text = std::move(warnings_.front());
    warnings_.pop_front();
    return text;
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
    if (const BagPlayer* player = core_.bag_player())
    {
        panels.bag_info().show_bag(player->metadata(), path_, bytes_);
        panels.set_bag_playhead(player->playhead_sec());
    }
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
    warnings_.clear();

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
    finish_open();
    BagPlayer* player = core_.bag_player();
    if (!player || !player->is_open())
        return;
#ifdef SPECTRA_ROS2_BAG
    std::vector<std::string> topics;
    for (const RosPanels* panels : windows_)
    {
        if (std::string topic = panels->bag_topic_wanted(); !topic.empty())
            topics.push_back(std::move(topic));
    }
    player->set_topics(topics);
#endif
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
        if (entry.is_regular_file(ec) && is_bag_storage_file(entry.path()))
            found.push_back(entry.path().string());
    }
    std::sort(found.begin(), found.end());
    return found.empty() ? std::string() : found.front();
}

}   // namespace spectra::adapters::ros2
