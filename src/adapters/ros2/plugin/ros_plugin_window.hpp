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
#include <spectra/axes.hpp>
#include <string>
#include <vector>

#include "ros_live_plots.hpp"
#include "ros_bag_transport.hpp"
#include "ros_panels.hpp"
#include "ros_recording.hpp"
#include "ros_saved_state.hpp"
#include "ros_start_config.hpp"
#include "ros_status_text.hpp"
#include "ui/workspace/addon_settings.hpp"
#include "ui/workspace/binding_resolver.hpp"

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
class RosVideoRecording;

class RosPluginWindow final : public RosPanelActions
{
   public:
    // `before`: the panels and settings it had when the add-on was switched off.
    RosPluginWindow(RosPlugin& plugin, WindowHost& host, const RosSavedState* before = nullptr);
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
    // Runs `fn` once no bag is being opened, at once when none is: what it plots then
    // shows the recording.  Not when the window is gone by then.
    void when_bag_opened(std::function<void()> fn);

    // Whether the bag of a session or a workspace takes the place of another open one.
    enum class OpenBag
    {
        Stays,   // it was asked for on the command line
        Replaced,
    };

    // The panels and plots of a session file, in figures of their own.  False
    // when it cannot be read (a notification says why).
    bool open_session(const std::string& path, OpenBag open_bag = OpenBag::Replaced);

    // Shows the panels of a ros_layout_names() layout and hides the others.
    void show_layout(const std::string& name);

    // What this window showed in its last frame (for the process tick).
    bool scene_on_screen() const { return scene_on_screen_; }
    bool tf_tree_visible() const { return tf_tree_visible_; }

    // What the last session keeps of this window (ros_plugin_window_state.cpp):
    // panels and settings without plots, and the figures with ROS plots.
    RosSavedState           capture_session() const;
    std::vector<RosSession> capture_figures();
    bool                    has_figures() { return !all_figures().empty(); }
    // The panels and settings of a session, not its plots.
    void apply_panels(const RosSavedState& state, OpenBag open_bag);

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
    // The progress over the plots that wait for their data from the bag.
    // Why a plot is empty, over it.
    void draw_plot_notes();
    void apply_start(const RosStartArgs& start);
    void apply_start_config(const RosStartConfig& cfg);

    // What a file stores of ROS (ros_plugin_window_state.cpp).  Settings:
    // clocks, history, displays, the 3D view, the bag.  A session has the
    // panels and plots too, as spectra-ros files do.
    RosSavedState capture_settings() const;
    void          apply_settings(const RosSavedState& state, OpenBag open_bag);
    void          open_saved_bag(const std::string& path, OpenBag open_bag);
    void          apply_session(const RosSavedState& state, OpenBag open_bag);
    void          add_session_figures(const std::vector<RosSession>& figures);
    // The last session of the ROS application, in the user's config folder.
    bool restore_last_session();
    // For Spectra files; "" when nothing of ROS is in this window.
    std::string file_settings(AddonSettings::Target target);
    void        restore_file_settings(const std::string& text);
    // The lines of this window with a ROS binding.
    std::vector<RosSavedState::Line> saved_lines();
    // Lines that show the samples a file was saved with go live, or show the
    // open bag.  One step to undo, which brings the samples back.
    void reconnect_saved_plots();
    // What such a line showed.
    struct RecordedLine
    {
        uint64_t                  instance{0};   // Series::instance_id()
        RosPlotSpec               spec{};
        std::vector<double>       x{};
        std::vector<double>       y{};
        std::optional<AxisLimits> xlim{};
    };
    // Empties `line` and feeds it.  False when it cannot be plotted.
    bool go_live(LineSeries& line, Axes& ax, const RosPlotSpec& spec);
    // Live lines that came with a figure of another window go on.
    void resume_lost_lines();
    // The settings whose change is an edit of the file.  The displays are one
    // list for the process: only the window that shows them watches them.
    std::string watched_settings() const;
    void        state_tick(double now_s);
    // A layout's line gets its ROS data (again).
    BindingResult      resolve_binding(const std::string& uri, Series& series, FigureId figure);
    BindingResult      bind_line(LineSeries& line, Axes& ax, const RosPlotSpec& spec);
    const RosPlotSpec* spec_of(const LineSeries& line) const;
    // The plots over time of `fig` pan and zoom together.
    void link_time_axes(Figure& fig);
    // link_time_axes() when `fig` has just two plots, both of topics.  More plots follow the
    // link that the others have or have not.
    void link_second_plot(Figure& fig);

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
    // Returns why it did not start; empty when it did.
    std::string start_recording(const RosRecordingOptions& options);
    void        recording_finished(const RosRecording& recording);
    void        stop_recording();
    // While a bag is open, the keys that play and pan drive it.
    void update_own_keys();
    void undo_parameters();
    void run_bag_action(RosBagTransport::Action action);

    // ROS > Fixed Frame lists the frames known by now.
    void update_frame_menu(double now_s);
    void set_fixed_frame(const std::string& frame);
    void request_fixed_frame(const std::string& frame) override { set_fixed_frame(frame); }

    // The ROS lines over time of the active figure, with ROS timestamps.
    void export_csv_dialog();
    void export_csv(const std::string& path);

    // The status bar's ROS segment: always in a window of the ROS application,
    // otherwise while a bag is open.
    void        update_status_segment();
    void        show_bag_opening();
    RosStatus   status() const;
    std::string document_name() const;

    RosPlugin&                         plugin_;
    WindowHost&                        host_;
    std::unique_ptr<RosLivePlots>      plots_;
    std::unique_ptr<RosBagPlots>       bag_plots_;   // null without bag support
    std::unique_ptr<RosExpressions>    expressions_;
    std::unique_ptr<RosPlotsPanel>     plots_panel_;
    std::unique_ptr<RosVideoRecording> video_;
    std::unique_ptr<RosRecordPanel>    record_panel_;
    std::unique_ptr<RosBagTransport>   transport_;
    std::unique_ptr<RosPanels>         panels_;
    RosTopicProvider*                  provider_{nullptr};   // owned by the Data sidebar
    std::vector<std::string>           panel_ids_;
    std::vector<std::string>           command_ids_;

    int      raise_scene_frames_{0};   // until the 3D scene comes to the front of its side
    uint64_t scene_callback_{0};
    uint64_t tick_{0};
    uint64_t drop_target_{0};
    uint64_t welcome_drop_target_{0};
    uint64_t status_segment_{0};
    uint64_t frame_update_{0};
    bool     own_keys_{false};   // the key gate is set

    std::optional<RosStartArgs> start_;   // applied by the first tick
    std::string                 session_path_;
    std::string                 watched_settings_;
    bool                        watches_displays_{false};
    double                      last_settings_check_s_{0.0};
    std::vector<std::string>    menu_frames_;   // in the Fixed Frame menu
    double                      last_frame_menu_s_{0.0};
    double                      last_clock_look_s_{0.0};
    bool                        clock_published_{false};   // somebody publishes /clock
    uint64_t                    bag_generation_{0};
    bool                        bag_opening_shown_{false};
    // Expires with the window: callbacks the app runs later check it.
    std::shared_ptr<int> alive_{std::make_shared<int>(0)};

    bool   scene_on_screen_{false};
    bool   tf_tree_visible_{false};
    double last_poll_s_{0.0};
    // When panels are drawn again although nobody touched the window: see panels_need_frame().
    bool     panels_need_frame(double now_s);
    bool     panels_shown_{false};
    uint64_t seen_activity_{0};
    double   active_until_s_{0.0};
    double   last_panel_frame_s_{0.0};
};

}   // namespace spectra::adapters::ros2
