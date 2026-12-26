#pragma once

// RosPanels — the ROS panels of one window, as views over a RosCore.
//
// Each window that shows ROS has one: its own Topic Monitor, Echo, Stats,
// TF Tree, 3D Scene viewport and camera, Displays, Inspector, Node Graph,
// Parameters, Service Caller, Diagnostics, Log Viewer and bag panels, with
// their own layout state.  What the panels share (node, subscriptions, TF,
// the scene, the bag player) stays in the core: two windows echoing one topic
// share its subscription, and closing a window leaves ROS running.
//
// Requests a panel cannot answer itself (select a topic, plot a field, open a
// bag, show another panel) go to the window through RosPanelActions.
//
// Threading: app thread, except what the core's arrival listener feeds the
// Topic Monitor and Stats (they lock their own state).

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ros_core.hpp"
#include "scene/scene_gpu_cache.hpp"
#include "topic_monitor_policy.hpp"
#include "topic_subscription_hub.hpp"
#include "ui/bag_info_panel.hpp"
#include "ui/bag_playback_panel.hpp"
#include "ui/diagnostics_panel.hpp"
#include "ui/displays_panel.hpp"
#include "ui/field_drag_drop.hpp"
#include "ui/inspector_panel.hpp"
#include "ui/log_viewer_panel.hpp"
#include "ui/node_graph_panel.hpp"
#include "ui/param_editor_panel.hpp"
#include "ui/scene_viewport.hpp"
#include "ui/service_caller_panel.hpp"
#include "ui/tf_tree_panel.hpp"
#include "ui/topic_echo_panel.hpp"
#include "ui/topic_list_panel.hpp"
#include "ui/topic_stats_overlay.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/panel.hpp"
#endif

namespace spectra
{
class Backend;
class Renderer;
}   // namespace spectra

namespace spectra::adapters::ros2
{

class SceneRenderer;
struct BagFeedTopic;
struct BagMessage;

// What a window does when its ROS panels ask for something.  App thread.
class RosPanelActions
{
   public:
    virtual ~RosPanelActions() = default;

    // Make `topic` the window's selected topic.  `type_hint` may be empty.
    virtual void request_select_topic(const std::string& topic, const std::string& type_hint) = 0;
    // Plot "topic" (its default numeric field) or "topic:field".
    virtual void request_plot(const std::string& topic_field, const std::string& type_hint) = 0;
    // Plot one field of a topic chosen in the Topic Monitor.
    virtual void request_plot_field(const std::string& topic,
                                    const std::string& field,
                                    const std::string& type) = 0;
    // A field dragged out of a panel and dropped, or plotted from its context menu.
    virtual void request_plot_drop(const FieldDragPayload& payload, PlotTarget target) = 0;
    virtual void request_show_panel(const char* id)                                    = 0;
    // Show the time of a log message (seconds of the plots, bag playhead).
    virtual void request_show_log_time(int64_t stamp_ns)           = 0;
    virtual bool request_open_bag(const std::string& path)         = 0;
    virtual void request_close_bag()                               = 0;
    virtual bool is_favorite_topic(const std::string& topic) const = 0;
    virtual void toggle_favorite_topic(const std::string& topic)   = 0;
    // Draw the scene in `frame`; empty = automatic.
    virtual void request_fixed_frame(const std::string& frame) = 0;
};

class RosPanels
{
   public:
    // `core` must be init()ed and outlive the panels, as must `actions`.
    RosPanels(RosCore& core, RosPanelActions& actions);
    ~RosPanels();   // stop(), then the panels go

    RosPanels(const RosPanels&)            = delete;
    RosPanels& operator=(const RosPanels&) = delete;
    RosPanels(RosPanels&&)                 = delete;
    RosPanels& operator=(RosPanels&&)      = delete;

    // Release everything the executor could call into: the arrival and topic
    // listeners, the monitor subscriptions, the echo panel, diagnostics.  Call
    // while the core still spins.  Idempotent.
    void stop();

    // Once per main-loop pass: subscribe the topics the Topic Monitor and
    // Stats show (and drop the ones gone), keep the echoed topic subscribed
    // while it is on screen, tick the node graph and diagnostics.
    void poll(double now_s, float dt);

    // Changes when a panel has something new that RosCore::activity() does not know of.
    uint64_t activity() const;

    // Echo (unless pinned) and Stats follow `topic`.
    void show_topic(const std::string& topic, const std::string& type);

    // Echo follows the bag (playhead in seconds from the bag start).
    void set_bag_mode(bool on);
    void set_bag_playhead(double sec);
    // Whether Topic Echo is open, also behind another tab.  While a bag plays, an open one
    // gets every message of its topic.
    void set_echo_open(bool open) { echo_open_ = open; }
#ifdef SPECTRA_ROS2_BAG
    void ingest_bag_message(const BagMessage& msg, int64_t bag_start_ns);
    // The topics whose messages ingest_bag_message() shows now.
    std::vector<BagFeedTopic> bag_topics_wanted() const;
#endif

    // How the Topic Monitor measures `topic` in this window.
    TopicRateState topic_rate_state(const std::string& topic, const std::string& type) const;

    TopicListPanel&     topic_list() { return *topic_list_; }
    TopicEchoPanel*     topic_echo() const { return topic_echo_.get(); }   // null after stop()
    TopicStatsOverlay&  topic_stats() { return *topic_stats_; }
    BagInfoPanel&       bag_info() { return *bag_info_; }
    BagPlaybackPanel&   bag_playback() { return *bag_playback_; }
    LogViewerPanel&     log_viewer() { return *log_viewer_; }
    DiagnosticsPanel&   diagnostics() { return *diagnostics_; }
    DisplaysPanel&      displays() { return *displays_; }
    NodeGraphPanel&     node_graph() { return *node_graph_; }
    SceneViewport&      scene_viewport() { return *scene_viewport_; }
    InspectorPanel&     inspector() { return *inspector_; }
    TfTreePanel&        tf_tree() { return *tf_tree_; }
    ParamEditorPanel&   param_editor() { return *param_editor_; }
    ServiceCallerPanel& service_caller() { return *service_caller_; }
    FieldDragDrop&      drag_drop() { return *drag_drop_; }
    SceneImageStore&    scene_images() { return scene_images_; }

    // Drawing (inside an ImGui frame; no-ops without ImGui).
    void draw_topic_list(bool* p_open);
    void draw_topic_echo(bool* p_open);
    void draw_topic_stats(bool* p_open);
    void draw_bag_info(bool* p_open);
    void draw_bag_playback(bool* p_open);
    void draw_log_viewer(bool* p_open);
    void draw_diagnostics(bool* p_open);
    void draw_displays(bool* p_open);
    void draw_fixed_frame_choice();
    void draw_node_graph(bool* p_open);
    void draw_scene_viewport(bool* p_open);
    void draw_inspector(bool* p_open);
    void draw_tf_tree(bool* p_open);
    void draw_param_editor(bool* p_open);
    void draw_service_caller(bool* p_open);
    // The displays' own windows (image panels).
    void draw_display_windows();

    // The 3D Scene viewport has a usable canvas this frame.
    bool scene_canvas_valid() const;
    // Inside the window's render pass: draw the scene into the viewport, or
    // keep the image textures alive while it is hidden.
    void render_scene(Renderer& renderer, bool scene_panel_visible);

    // Frees this window's GPU objects of the 3D scene and the image panels:
    // the backend defers the destruction until no frame in flight uses them.
    // Call before the window's panels go while the process keeps running.
    // Safe to call twice; drawing again makes them again.
    void release_gpu(Backend& backend);

#ifdef SPECTRA_USE_IMGUI
    // How spectra-ros registers each panel, in registration order.  A host
    // with its own layout (the main app's ROS plugin) registers from this
    // table with its own visibility and dock slots.
    struct PanelSpec
    {
        const char*                  id;
        const char*                  title;   // also of its window: that is how it is docked
        const char*                  category;
        spectra::ui::Icon            icon;
        spectra::ui::shell::DockSlot slot;
        bool                         default_visible;
        void (RosPanels::*draw)(bool* p_open);
        void (RosPanels::*set_title)(const char* title);
        const char* rail_label;     // short name for the navigation rail
        float       share = 0.0f;   // of the window's height or width, PanelInfo::share
    };
    static const std::vector<PanelSpec>& panel_specs();

#endif

   private:
    template <auto Member>
    void set_title(const char* title)
    {
        (this->*Member)->set_title(title);
    }
    void wire_callbacks();
    void update_topic_monitors(double now_s);
    void update_echo_subscription(double now_s);
    void update_bag_diagnostics(double now_s);

    RosCore&         core_;
    RosPanelActions& actions_;

    std::unique_ptr<TopicListPanel>     topic_list_;
    std::unique_ptr<TopicEchoPanel>     topic_echo_;
    std::unique_ptr<TopicStatsOverlay>  topic_stats_;
    std::unique_ptr<BagInfoPanel>       bag_info_;
    std::unique_ptr<BagPlaybackPanel>   bag_playback_;
    std::unique_ptr<LogViewerPanel>     log_viewer_;
    std::unique_ptr<DiagnosticsPanel>   diagnostics_;
    std::unique_ptr<DisplaysPanel>      displays_;
    std::unique_ptr<NodeGraphPanel>     node_graph_;
    std::unique_ptr<SceneViewport>      scene_viewport_;
    std::unique_ptr<InspectorPanel>     inspector_;
    std::unique_ptr<TfTreePanel>        tf_tree_;
    std::unique_ptr<ParamEditorPanel>   param_editor_;
    std::unique_ptr<ServiceCallerPanel> service_caller_;
    std::unique_ptr<FieldDragDrop>      drag_drop_;

    SceneImageStore                scene_images_;
    std::unique_ptr<SceneRenderer> scene_renderer_;

    // Subscriptions that only measure the rate of a topic on screen.
    TopicMonitorPolicy                             monitor_policy_;
    std::unordered_map<std::string, TopicConsumer> topic_monitors_;
    double                                         echo_last_shown_s_{-1.0};
    bool                                           echo_open_{false};
    double                                         diagnostics_last_shown_s_{-1.0};
    bool                                           diagnostics_wanted_{false};

    // Topics of the open bag: the Topic Monitor counts them from playback.
    std::unordered_map<std::string, RecordedRate> recorded_;   // topics of the open bag
    // Frames until Bag Playback comes to the front, after a bag was opened.
    int raise_playback_{0};

    uint64_t arrival_listener_{0};
    uint64_t topic_listener_{0};
    bool     stopped_{false};
};

}   // namespace spectra::adapters::ros2
