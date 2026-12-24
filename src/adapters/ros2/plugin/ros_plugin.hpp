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
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "plugin_guard.hpp"
#include "ros_core.hpp"
#include "ros_plugin_bag.hpp"
#include "ros_recording.hpp"
#include "ros_saved_state.hpp"
#include "ros_start_config.hpp"
#include "ui/workspace/native_plugin.hpp"

namespace spectra::adapters::ros2
{

class RosPluginWindow;
class SceneImageStore;

class RosPlugin final : public NativePlugin
{
   public:
    static constexpr const char* kName = kRosAddonName;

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
    // Live plots' time zero: node-clock time when ROS started, in ns.
    int64_t origin_ns() const { return origin_ns_; }
    // The open bag (one per process); null before start().
    RosPluginBag* bag() { return bag_.get(); }
    // The user's favourite topics, kept in the config folder.
    const std::set<std::string>& favorites() const { return favorites_; }
    void                         toggle_favorite(const std::string& topic);
    // The bag being recorded (one per process); null before start().
    RosRecording* recording() { return recording_.get(); }

    // Live lines a window no longer has, by Series::instance_id(): the window
    // that has one (its tab was moved, a closed one reopened, the add-on
    // switched on again) goes on feeding it.
    std::map<uint64_t, RosPlotSpec>& lost_lines() { return lost_lines_; }
    void                             add_lost_line(uint64_t instance, const RosPlotSpec& spec);

    // The 3D scene is shown: the first time, an empty one gets a grid.
    void add_default_display();

    // Started as an application of its own: `spectra --addon "ROS 2" ARGS...`.
    bool is_app() const { return start_.has_value(); }
    // What the command line asks for, once: the first window shows it.
    std::optional<RosStartArgs> take_start();

    // From now on the plots and panels of all windows are written as the last
    // session, now and then and when the last window goes.
    void keep_last_session();

    // The app's open path for .db3 and .mcap files and directories (File >
    // Open, drag and drop, the command line, the ROS menu).  A bag file opens
    // in the player and the window shows Bag Playback; the app then opens the
    // file in its Log Browser too (false).  A bag folder opens the same way and
    // its storage file goes to the Log Browser (true).  Anything else, or a
    // window without ROS panels (the plugin switched off): false.
    // A .spectra-ros-session file opens its panels and plots (true).
    // Bags are opened in the background: a folder that turns out to be no bag is
    // reported in the window.
    bool open_from_app(uint32_t window_id, const std::string& path);
    // A bag of open_from_app() is through; `storage` is what the Log Browser gets.
    void bag_opened(uint32_t           window_id,
                    const std::string& path,
                    const std::string& storage,
                    bool               ok,
                    const std::string& error);

    // The window whose images the scene's image displays use this frame (the
    // first one showing the 3D scene, else the first attached); it also draws
    // the displays' own windows.  Null with no window.
    const RosPluginWindow* scene_owner() const { return scene_owner_; }

   private:
    bool start();
    void save_last_session(RosSavedState session, std::vector<RosSession> figures);
    void autosave(std::chrono::steady_clock::time_point now);

    NativePluginHost&                                    host_;
    PluginErrors                                         errors_;
    std::unique_ptr<RosCore>                             core_;
    std::unique_ptr<RosPluginBag>                        bag_;
    std::unique_ptr<RosRecording>                        recording_;
    std::map<uint32_t, std::unique_ptr<RosPluginWindow>> windows_;
    RosPluginWindow*                                     scene_owner_{nullptr};
    std::chrono::steady_clock::time_point                last_tick_{};
    int64_t                                              origin_ns_{0};
    std::set<std::string>                                favorites_;
    std::optional<RosStartArgs>                          start_;
    bool                                                 start_taken_{false};
    bool                                                 default_display_done_{false};

    std::map<uint64_t, RosPlotSpec> lost_lines_;

    // The last session.  A window that closes and all of them going (the app
    // quits, the add-on is switched off) look alike, so a detached window's
    // plots are kept until a tick shows that the app goes on.
    struct LeftWindow
    {
        RosSavedState           session;
        std::vector<RosSession> figures;
        bool                    has_figures = false;
    };
    bool                                  keeps_last_session_{false};
    std::string                           last_session_;   // as written
    std::chrono::steady_clock::time_point last_autosave_{};
    std::map<uint32_t, LeftWindow>        left_windows_;
    // The panels and settings of the windows there were when the add-on was
    // switched off, by window id: each gets its own back.
    std::map<uint32_t, RosSavedState> switched_off_;
    uint64_t                          file_handler_{0};
    bool                              log_reader_registered_{false};
    bool                              reoffering_{false};
    bool                              started_rclcpp_{false};
    bool                              shut_down_{false};
};

}   // namespace spectra::adapters::ros2
