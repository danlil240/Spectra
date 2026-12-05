#include "ros_plugin.hpp"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <rclcpp/rclcpp.hpp>

#include "ros_plugin_window.hpp"
#include "spectra/build_id.hpp"
#include "ui/workspace/plugin_api.hpp"

namespace spectra::adapters::ros2
{

namespace
{
// The process's ROS work runs at most this often, however many windows tick.
constexpr std::chrono::milliseconds kProcessTickPeriod{4};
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
            // Without signal handlers: Ctrl+C stays the app's.
            if (!rclcpp::ok())
            {
                rclcpp::init(0, nullptr, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
                started_rclcpp_ = true;
            }
            RosCoreConfig cfg;
            cfg.node_name = "spectra";
            core_         = std::make_unique<RosCore>(cfg);
            core_->set_error_handler(
                [this](std::string_view where, std::string_view what)
                {
                    errors_.report(where, what);
                    host_.request_redraw("ROS error");
                });
            if (!core_->init(0, nullptr))
                throw std::runtime_error("the node /spectra did not start");
            if (!core_->start())
                throw std::runtime_error("the ROS executor did not start");
            last_tick_ = std::chrono::steady_clock::now();
        });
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
            [&] { windows_[id] = std::make_unique<RosPluginWindow>(*this, window); });
}

void RosPlugin::detach_window(WindowHost& window)
{
    auto it = windows_.find(window.window_id());
    if (it == windows_.end())
        return;
    std::unique_ptr<RosPluginWindow> gone = std::move(it->second);
    windows_.erase(it);
    if (scene_owner_ == gone.get())
        scene_owner_ = nullptr;
    gone.reset();   // the destructor guards itself
}

void RosPlugin::shutdown()
{
    if (shut_down_)
        return;
    shut_down_ = true;
    while (!windows_.empty())
        detach_window(windows_.begin()->second->host());
    scene_owner_ = nullptr;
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
    const auto now = std::chrono::steady_clock::now();
    if (now - last_tick_ < kProcessTickPeriod)
        return;
    const float dt = static_cast<float>(
        std::clamp(std::chrono::duration<double>(now - last_tick_).count(), 1.0 / 300.0, 0.25));
    last_tick_ = now;

    guarded(errors_, "ROS topic events", [&] { core_->poll(); });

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
