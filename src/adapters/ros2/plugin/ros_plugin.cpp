#include "ros_plugin.hpp"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <rclcpp/rclcpp.hpp>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "bag_disk_size.hpp"
#include "ros_bag_log_reader.hpp"
#include "ros_plugin_window.hpp"
#include "ros_session.hpp"
#include "ui/app/file_open_handlers.hpp"
#include "spectra/build_id.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/workspace/plugin_api.hpp"

namespace spectra::adapters::ros2
{

namespace
{
// The process's ROS work runs at most this often, however many windows tick.
constexpr std::chrono::milliseconds kProcessTickPeriod{4};

constexpr const char* kSessionExtension = "spectra-ros-session";

constexpr std::chrono::seconds kAutosavePeriod{5};

// Most lost lines were closed for good: the oldest are forgotten.
constexpr size_t kMaxLostLines = 1000;

// Never leaves a half-written file under `path`.
bool write_text(const std::string& path, const std::string& text)
{
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string part = path + ".tmp";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out)
            return false;
    }
    std::filesystem::rename(part, path, ec);
    return !ec;
}
}   // namespace

NativePluginCreateResult RosPlugin::create(NativePluginHost& host)
{
    NativePluginCreateResult out;
    try
    {
        auto plugin = std::make_unique<RosPlugin>(host);
        if (plugin->start())
            out.plugin = std::move(plugin);
        else
        {
            out.error = plugin->errors_.first();
            if (out.error.empty())
                out.error = "ROS 2 did not start";
        }
    }
    catch (const std::exception& e)
    {
        out.error = std::string("ROS 2 did not start: ") + e.what();
    }
    catch (...)
    {
        out.error = "ROS 2 did not start";
    }
    return out;
}

RosPlugin::RosPlugin(NativePluginHost& host) : host_(host) {}

RosPlugin::~RosPlugin()
{
    shutdown();
}

bool RosPlugin::start()
{
    return guarded(
        errors_,
        "ROS 2",
        [&]
        {
            RosCoreConfig cfg;
            cfg.node_name = "spectra";
            std::vector<const char*> argv{"spectra"};
            if (const auto args = host_.launch_args(kName))
            {
                start_           = parse_ros_start_args(*args);
                cfg.node_name    = start_->config.node_name;
                cfg.use_sim_time = start_->config.sim_time;
                for (const std::string& arg : start_->config.ros_args)
                    argv.push_back(arg.c_str());
            }
            const std::vector<std::string> favorites = RosSessionManager().load_favorites();
            favorites_.insert(favorites.begin(), favorites.end());
            // Without signal handlers: Ctrl+C stays the app's.
            if (!rclcpp::ok())
            {
                rclcpp::init(static_cast<int>(argv.size()),
                             argv.data(),
                             rclcpp::InitOptions(),
                             rclcpp::SignalHandlerOptions::None);
                started_rclcpp_ = true;
            }
            core_ = std::make_unique<RosCore>(cfg);
            core_->set_error_handler(
                [this](std::string_view where, std::string_view what)
                {
                    errors_.report(where, what, /*log=*/false);   // the core logged it
                    host_.request_redraw("ROS error");
                });
            if (!core_->init(0, nullptr))
                throw std::runtime_error("the node /" + cfg.node_name + " did not start");
            if (!core_->start())
                throw std::runtime_error("the ROS executor did not start");
            last_tick_ = std::chrono::steady_clock::now();
            origin_ns_ = core_->bridge()->node()->now().nanoseconds();
            bag_       = std::make_unique<RosPluginBag>(*core_);
            recording_ = std::make_unique<RosRecording>(*core_);
#ifdef SPECTRA_ROS2_BAG
            // Bags: the Log Browser reads .db3 files, and the app's open path
            // offers bags to the player first.
            register_ros_bag_log_reader(host_.log_readers());
            log_reader_registered_ = true;
            file_handler_          = host_.file_open_handlers().add(
                {"db3", "mcap", "zstd", kSessionExtension},
                true,
                [this](uint32_t window_id, const std::string& path)
                {
                    return guarded_value(errors_,
                                         "ROS open bag",
                                         false,
                                         [&] { return open_from_app(window_id, path); });
                });
#endif
        });
}

bool RosPlugin::open_from_app(uint32_t window_id, const std::string& path)
{
    // Our own re-offer of a folder's storage file: the app opens it.
    if (reoffering_ || !bag_ || shut_down_)
        return false;
    // Only a window with ROS panels opens bags (none while the plugin is
    // switched off): the player would play where nobody sees it.
    auto             it     = windows_.find(window_id);
    RosPluginWindow* window = it == windows_.end() ? nullptr : it->second.get();
    if (!window)
        return false;
    if (path.ends_with(std::string(".") + kSessionExtension))
    {
        window->open_session(path);
        return true;
    }
    std::error_code   ec;
    const bool        folder  = std::filesystem::is_directory(path, ec);
    const std::string storage = folder ? bag_storage_file(path) : path;
    if (!is_bag_storage_file(storage))
        return false;   // a folder that is not a bag, or some other .zstd file

    // The app opens a file as well, as it would without the plugin; it may be no ROS 2 bag
    // (an MCAP file of another kind, say).  Of a folder it opens the storage file, and it
    // cannot read a compressed one.
    const bool ours = folder || is_compressed_bag_file(storage);
    bag_->start_open(path,
                     [this, window_id, path, ours, storage](bool ok, const std::string& error)
                     { bag_opened(window_id, path, ours ? storage : std::string(), ok, error); });
    return ours;
}

void RosPlugin::bag_opened(uint32_t           window_id,
                           const std::string& path,
                           const std::string& storage,
                           bool               ok,
                           const std::string& error)
{
    const auto it = windows_.find(window_id);
    if (it == windows_.end() || !it->second)
        return;
    RosPluginWindow& window = *it->second;
    if (ok)
        window.bag_opened(path);
    else if (storage.empty())
        SPECTRA_LOG_DEBUG("ros", "Not opened as a ROS 2 bag: {}", error);
    else
        window.host().toasts().error("Could not open the bag", error);
    if (!ok || storage.empty() || is_compressed_bag_file(storage))
        return;
    reoffering_ = true;
    guarded(errors_, "ROS open bag", [&] { window.host().open_path(storage); });
    reoffering_ = false;
}

void RosPlugin::add_lost_line(uint64_t instance, const RosPlotSpec& spec)
{
    lost_lines_[instance] = spec;
    if (lost_lines_.size() > kMaxLostLines)
        lost_lines_.erase(lost_lines_.begin());
}

void RosPlugin::add_default_display()
{
    if (!std::exchange(default_display_done_, true) && core_->displays().empty())
        core_->add_display(core_->display_registry().create("grid"));
}

void RosPlugin::toggle_favorite(const std::string& topic)
{
    if (!favorites_.erase(topic))
        favorites_.insert(topic);
    if (!RosSessionManager().save_favorites({favorites_.begin(), favorites_.end()}))
        SPECTRA_LOG_WARN("ros", "Could not save the favourite topics");
}

std::optional<RosStartArgs> RosPlugin::take_start()
{
    if (start_taken_)
        return std::nullopt;
    start_taken_ = true;
    return start_;
}

void RosPlugin::attach_window(WindowHost& window)
{
    if (!core_ || shut_down_)
        return;
    const uint32_t id = window.window_id();
    if (windows_.count(id) != 0)
        return;
    guarded(errors_,
            "ROS attach window",
            [&]
            {
                const auto before = switched_off_.extract(id);
                windows_[id] =
                    std::make_unique<RosPluginWindow>(*this,
                                                      window,
                                                      before.empty() ? nullptr : &before.mapped());
            });
}

void RosPlugin::detach_window(WindowHost& window)
{
    auto it = windows_.find(window.window_id());
    if (it == windows_.end())
        return;
    guarded(errors_,
            "ROS last session",
            [&]
            {
                RosPluginWindow& w = *it->second;
                LeftWindow       left;
                left.session = w.capture_session();
                if (keeps_last_session_)
                {
                    left.figures     = w.capture_figures();
                    left.has_figures = w.has_figures();
                }
                left_windows_[it->first] = std::move(left);
            });
    std::unique_ptr<RosPluginWindow> gone = std::move(it->second);
    windows_.erase(it);
    if (scene_owner_ == gone.get())
        scene_owner_ = nullptr;
    gone.reset();   // the destructor guards itself
    if (!windows_.empty())
        return;
    // Nobody would see it, or could stop it.
    if (recording_)
        guarded(errors_, "ROS bag recording", [&] { recording_->stop(); });
    if (left_windows_.empty())
        return;

    const auto left = std::exchange(left_windows_, {});
    switched_off_.clear();
    for (const auto& [id, w] : left)
        switched_off_[id] = w.session;
    // Not when the app closed the figures first: the last write has them.
    if (!keeps_last_session_
        || std::ranges::none_of(left, [](const auto& w) { return w.second.has_figures; }))
        return;
    std::vector<RosSession> figures;
    for (const auto& [id, w] : left)
        figures.insert(figures.end(), w.figures.begin(), w.figures.end());
    guarded(errors_,
            "ROS last session",
            [&] { save_last_session(left.begin()->second.session, std::move(figures)); });
}

void RosPlugin::keep_last_session()
{
    keeps_last_session_ = true;
    last_autosave_      = std::chrono::steady_clock::now();
}

void RosPlugin::save_last_session(RosSavedState session, std::vector<RosSession> figures)
{
    session.add_figures(std::move(figures));
    std::string text = to_text(session);
    if (text == last_session_)
        return;
    const std::string path = RosSessionManager::default_autosave_path();
    if (!write_text(path, text))
        SPECTRA_LOG_WARN("ros", "Could not write {}", path);
    last_session_ = std::move(text);   // also after a failure: one message
}

void RosPlugin::autosave(std::chrono::steady_clock::time_point now)
{
    if (!keeps_last_session_ || windows_.empty() || now - last_autosave_ < kAutosavePeriod)
        return;
    last_autosave_ = now;
    std::vector<RosSession> figures;
    for (auto& [id, window] : windows_)
    {
        for (RosSession& figure : window->capture_figures())
            figures.push_back(std::move(figure));
    }
    save_last_session(windows_.begin()->second->capture_session(), std::move(figures));
}

void RosPlugin::shutdown()
{
    if (shut_down_)
        return;
    shut_down_ = true;
    while (!windows_.empty())
        detach_window(windows_.begin()->second->host());
    scene_owner_ = nullptr;
    if (file_handler_ != 0)
        host_.file_open_handlers().remove(file_handler_);
    file_handler_ = 0;
    if (log_reader_registered_)
        unregister_ros_bag_log_reader(host_.log_readers());
    log_reader_registered_ = false;
    if (recording_)
        guarded(errors_, "ROS shutdown", [&] { recording_.reset(); });
    if (bag_)
        guarded(errors_, "ROS shutdown", [&] { bag_.reset(); });
    if (core_)
    {
        guarded(errors_, "ROS shutdown", [&] { core_->shutdown(); });
        guarded(errors_, "ROS shutdown", [&] { core_.reset(); });
    }
    if (started_rclcpp_)
    {
        guarded(errors_,
                "ROS shutdown",
                [&]
                {
                    if (rclcpp::ok())
                        rclcpp::shutdown();
                });
        started_rclcpp_ = false;
    }
}

std::string RosPlugin::problem() const
{
    const uint64_t n = errors_.count();
    if (n == 0)
        return {};
    std::string text = errors_.first();
    if (n > 1)
        text += " (+" + std::to_string(n - 1) + " more, see the log)";
    return text;
}

void RosPlugin::process_tick()
{
    if (!core_ || shut_down_)
        return;
    left_windows_.clear();   // they closed: so did their plots
    const auto now = std::chrono::steady_clock::now();
    if (now - last_tick_ < kProcessTickPeriod)
        return;
    const float dt = static_cast<float>(
        std::clamp(std::chrono::duration<double>(now - last_tick_).count(), 1.0 / 300.0, 0.25));
    last_tick_ = now;

    guarded(errors_, "ROS last session", [&] { autosave(now); });
    // With simulated time there is none until /clock is published.
    if (origin_ns_ == 0)
        origin_ns_ = core_->bridge()->node()->now().nanoseconds();
    guarded(errors_, "ROS topic events", [&] { core_->poll(); });
    if (bag_)
        guarded(errors_, "ROS bag playback", [&] { bag_->advance(dt); });

    // What the windows showed in their last frame.
    RosSceneFrame    frame;
    RosPluginWindow* owner = nullptr;
    for (auto& [id, window] : windows_)
    {
        frame.on_screen       = frame.on_screen || window->scene_on_screen();
        frame.tf_tree_visible = frame.tf_tree_visible || window->tf_tree_visible();
        if (!owner && window->scene_on_screen())
            owner = window.get();
    }
    if (!owner && !windows_.empty())
        owner = windows_.begin()->second.get();
    scene_owner_ = owner;
    frame.images = owner ? &owner->panels().scene_images() : nullptr;
    if (bag_)
        bag_->fill_scene_frame(frame);
    guarded(errors_, "ROS 3D scene", [&] { core_->refresh_scene(dt, frame); });
}

}   // namespace spectra::adapters::ros2

namespace
{
spectra::NativePluginCreateResult create_ros_plugin(spectra::NativePluginHost& host)
{
    return spectra::adapters::ros2::RosPlugin::create(host);
}

const spectra::SpectraNativePluginEntry kEntry{SPECTRA_BUILD_ID, &create_ros_plugin};
}   // namespace

extern "C" SPECTRA_PLUGIN_API const spectra::SpectraNativePluginEntry* spectra_native_plugin_entry()
{
    return &kEntry;
}
