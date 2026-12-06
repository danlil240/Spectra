#pragma once

// RosPluginWindow — what the ROS plugin adds to one window of the main app:
// its own ROS panels (all hidden at first; the 3D Scene docked on the right
// and docked-only, because the scene is drawn under the UI), the ROS menu,
// one command per menu item, the scene render callback, the background tick
// and the drop target for ROS fields.  The destructor removes all of it.

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "ros_live_plots.hpp"
#include "ros_panels.hpp"

namespace spectra
{
class Axes;
class Figure;
class WindowHost;
}   // namespace spectra

namespace spectra::adapters::ros2
{

class RosBagPlots;
class RosPlugin;
class RosTopicProvider;

class RosPluginWindow final : public RosPanelActions
{
   public:
    RosPluginWindow(RosPlugin& plugin, WindowHost& host);
    // Removes everything it registered and frees the scene's GPU objects (the
    // GPU is idle when a window is detached).
    ~RosPluginWindow() override;

    RosPluginWindow(const RosPluginWindow&)            = delete;
    RosPluginWindow& operator=(const RosPluginWindow&) = delete;

    RosPanels&        panels() { return *panels_; }
    RosLivePlots&     live_plots() { return *plots_; }
    RosTopicProvider* topic_provider() const { return provider_; }
    WindowHost&       host() { return host_; }

    // A bag opened from this window: Bag Playback shows, the status says so.
    void bag_opened(const std::string& path);

    // What this window showed in its last frame (for the process tick).
    bool scene_on_screen() const { return scene_on_screen_; }
    bool tf_tree_visible() const { return tf_tree_visible_; }

    // RosPanelActions
    void request_select_topic(const std::string& topic, const std::string& type_hint) override;
    void request_plot(const std::string& topic_field, const std::string& type_hint) override;
    void request_plot_field(const std::string& topic,
                            const std::string& field,
                            const std::string& type) override;
    void request_plot_drop(const FieldDragPayload& payload, PlotTarget target) override;
    void request_show_panel(const char* id) override;
    void request_show_log_time(int64_t stamp_ns) override;
    bool request_open_bag(const std::string& path) override;
    void request_close_bag() override;
    bool is_favorite_topic(const std::string& topic) const override;
    void toggle_favorite_topic(const std::string& topic) override;

    // The ROS menu's command ids, in menu order (panel toggles, then bag).
    static std::vector<std::string> command_ids();

   private:
    void register_panels();
    void register_commands_and_menu();
    void unregister_all();
    // Once per main-loop pass: the process tick, then this window's panels.
    // True while a ROS panel is shown (it asks for a redraw).
    bool background_tick();
    void render_scene(Renderer& renderer);
    bool panel_visible(const char* id) const;
    void set_status(const std::string& message, bool error);
    // ROS > Open Bag (a file) or Open Bag Folder: the native dialog, then the
    // app's open path.  A status line instead while dialogs are off.
    void open_bag_dialog(bool folder);
    // Plots `field` of `topic` (its default field when empty; `type_hint` may
    // name the topic's type) into `axes`, or the Data sidebar's target when
    // null: from the open bag when it has the topic, else live.  The outcome
    // goes to the status line.
    void plot_topic(const std::string& topic,
                    const std::string& field,
                    const std::string& type_hint,
                    Axes*              axes);
    // The window's figures: on screen, and all of them.
    std::vector<Figure*> all_figures();

    RosPlugin&                    plugin_;
    WindowHost&                   host_;
    std::unique_ptr<RosLivePlots> plots_;
    std::unique_ptr<RosBagPlots>  bag_plots_;   // null without bag support
    std::unique_ptr<RosPanels>    panels_;
    RosTopicProvider*             provider_{nullptr};   // owned by the Data sidebar
    std::vector<std::string>      panel_ids_;
    std::vector<std::string>      command_ids_;
    std::set<std::string>         favorites_;

    uint64_t scene_callback_{0};
    uint64_t tick_{0};
    uint64_t drop_target_{0};

    bool   scene_on_screen_{false};
    bool   tf_tree_visible_{false};
    double last_poll_s_{0.0};
};

}   // namespace spectra::adapters::ros2
