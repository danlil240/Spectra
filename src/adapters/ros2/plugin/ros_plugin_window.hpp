#pragma once

// RosPluginWindow — what the ROS plugin adds to one window of the main app:
// its own ROS panels (all hidden at first; the 3D Scene docked on the right
// and docked-only, because the scene is drawn under the UI), the ROS menu,
// one command per menu item, the scene render callback, the background tick
// and the drop target for ROS fields.  The destructor removes all of it.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "ros_live_plots.hpp"
#include "ros_bag_transport.hpp"
#include "ros_panels.hpp"
#include "ros_recording.hpp"
#include "ros_start_config.hpp"
#include "ros_status_text.hpp"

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
class RosExpressions;
class RosPlotsPanel;
class RosTopicProvider;
struct RosSession;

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

    // Shows the panels of a ros_layout_names() layout and hides the others.
    void show_layout(const std::string& name);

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
    // All figures of the window.
    std::vector<Figure*> all_figures();
    // Runs `fn` with a new figure once the window made it (after this frame);
    // not at all when the window is gone by then.
    void with_new_figure(std::function<void(Figure&)> fn);

    // What the command line asked for (the first window of the process).
    void apply_start(const RosStartArgs& start);
    // The session file's panels and plots.  False when it cannot be read.
    bool open_session(const std::string& path, std::optional<double> window_s);
    void apply_session(const RosSession& session);
    // Plots `field` of `topic` into `ax` from the open bag when it has the
    // topic, else live, waiting for a topic nobody publishes yet.
    void plot_or_wait(const std::string& topic, const std::string& field, Axes& ax);
    // The same for any line, named `label` when not empty.  Null when it
    // cannot be plotted: `error` says why, or a notification without it.
    LineSeries* add_plot(const RosPlotSpec& spec,
                         const std::string& label,
                         Axes&              ax,
                         std::string*       error = nullptr);
    // From the Expression Editor; returns an error, empty when it worked.
    std::string plot_expression(const RosPlotSpec& spec, const std::string& label, int target);
    void        set_time_source(TimeSource source);
    // Lines that waited for a topic the bag just opened has.
    void fill_waiting_from_bag();

    // Recording into `options.path`, and its end, with a notification.
    void start_recording(const RosRecordingOptions& options);
    void stop_recording();
    // While a bag is open, the keys that play and pan drive it.
    void update_bag_keys();
    void run_bag_action(RosBagTransport::Action action);

    // The status bar's ROS segment: always in a window of the ROS application,
    // otherwise while a bag is open.
    void        update_status_segment();
    RosStatus   status() const;
    std::string document_name() const;

    RosPlugin&                       plugin_;
    WindowHost&                      host_;
    std::unique_ptr<RosLivePlots>    plots_;
    std::unique_ptr<RosBagPlots>     bag_plots_;   // null without bag support
    std::unique_ptr<RosExpressions>  expressions_;
    std::unique_ptr<RosPlotsPanel>   plots_panel_;
    std::unique_ptr<RosRecordPanel>  record_panel_;
    std::unique_ptr<RosBagTransport> transport_;
    std::unique_ptr<RosPanels>       panels_;
    RosTopicProvider*                provider_{nullptr};   // owned by the Data sidebar
    std::vector<std::string>         panel_ids_;
    std::vector<std::string>         command_ids_;
    std::set<std::string>            favorites_;

    uint64_t scene_callback_{0};
    uint64_t tick_{0};
    uint64_t drop_target_{0};
    uint64_t welcome_drop_target_{0};
    uint64_t status_segment_{0};
    uint64_t frame_update_{0};
    bool     bag_keys_{false};

    std::optional<RosStartArgs> start_;   // applied by the first tick
    std::string                 session_path_;
    uint64_t                    bag_generation_{0};
    // Expires with the window: callbacks the app runs later check it.
    std::shared_ptr<int> alive_{std::make_shared<int>(0)};

    bool   scene_on_screen_{false};
    bool   tf_tree_visible_{false};
    double last_poll_s_{0.0};
};

}   // namespace spectra::adapters::ros2
