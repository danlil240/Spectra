#pragma once

// RosPlugin — the main app's ROS 2 plugin (libspectra_ros.so).
//
// One per process: it owns the process's RosCore (the node "spectra", its
// executor, discovery, TF, the 3D scene) and gives every window of the app its
// own ROS panels, ROS menu and commands (RosPluginWindow).  Closing a window
// removes only that window's panels; ROS keeps running until the app ends.
//
// Exceptions never leave the plugin: the ROS threads report them through
// RosCore's error handler, the plugin's own callbacks through guarded(), and
// the first one shows in the Plugins panel (problem()).
//
// Threading: everything on the main thread, except the error handler.

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "plugin_guard.hpp"
#include "ros_core.hpp"
#include "ui/workspace/native_plugin.hpp"

namespace spectra::adapters::ros2
{

class RosPluginWindow;
class SceneImageStore;

class RosPlugin final : public NativePlugin
{
   public:
    // Starts ROS (rclcpp without signal handlers when nothing started it yet,
    // then the core).  Refuses with the reason when ROS cannot start.
    static NativePluginCreateResult create(NativePluginHost& host);

    explicit RosPlugin(NativePluginHost& host);
    ~RosPlugin() override;   // shutdown()

    void        attach_window(WindowHost& window) override;
    void        detach_window(WindowHost& window) override;
    void        shutdown() override;
    std::string problem() const override;

    // The process's ROS work, at most once per 4 ms whichever window asks:
    // topic events, the 3D scene (from what the windows showed last frame).
    void process_tick();

    RosCore&          core() { return *core_; }
    NativePluginHost& host() { return host_; }
    PluginErrors&     errors() { return errors_; }
    size_t            window_count() const { return windows_.size(); }

    // The window whose images the scene's image displays use this frame (the
    // first one showing the 3D scene, else the first attached); it also draws
    // the displays' own windows.  Null with no window.
    const RosPluginWindow* scene_owner() const { return scene_owner_; }

   private:
    bool start();

    NativePluginHost&                                    host_;
    PluginErrors                                         errors_;
    std::unique_ptr<RosCore>                             core_;
    std::map<uint32_t, std::unique_ptr<RosPluginWindow>> windows_;
    RosPluginWindow*                                     scene_owner_{nullptr};
    std::chrono::steady_clock::time_point                last_tick_{};
    bool                                                 started_rclcpp_{false};
    bool                                                 shut_down_{false};
};

}   // namespace spectra::adapters::ros2
