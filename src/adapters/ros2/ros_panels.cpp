#include "ros_panels.hpp"

#include <algorithm>

#include "bag_player.hpp"
#include "bag_reader.hpp"
#include "render/renderer.hpp"
#include "scene/scene_renderer.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
    #include "ui/theme/icons.hpp"
#endif

namespace spectra::adapters::ros2
{

RosPanels::RosPanels(RosCore& core, RosPanelActions& actions)
    : core_(core), actions_(actions), scene_renderer_(std::make_unique<SceneRenderer>())
{
    Ros2Bridge* bridge = core_.bridge();

    topic_list_  = std::make_unique<TopicListPanel>();
    topic_stats_ = std::make_unique<TopicStatsOverlay>();
    topic_echo_ =
        std::make_unique<TopicEchoPanel>(bridge->node(), *core_.introspector(), bridge->hub());

    topic_list_->set_title("Topic Monitor");
    topic_stats_->set_title("Topic Statistics");
    topic_echo_->set_title("Topic Echo");
    topic_echo_->set_ask_before_large(true);

    bag_info_ = std::make_unique<BagInfoPanel>();
    bag_info_->set_title("Bag Info");

    bag_playback_ = std::make_unique<BagPlaybackPanel>(core_.bag_player());
    bag_playback_->set_title("Bag Playback");

    log_viewer_ = std::make_unique<LogViewerPanel>(*core_.log_viewer());
    log_viewer_->set_title("Log Viewer");

    diagnostics_ = std::make_unique<DiagnosticsPanel>();
    diagnostics_->set_title("Diagnostics");
    diagnostics_->set_node(bridge->node().get());
    diagnostics_->start();

    displays_ = std::make_unique<DisplaysPanel>();
    displays_->set_header([this] { draw_fixed_frame_choice(); });
    displays_->set_title("Displays");

    node_graph_ = std::make_unique<NodeGraphPanel>();
    node_graph_->set_title("Node Graph");
    node_graph_->set_topic_discovery(core_.discovery());

    scene_viewport_ = std::make_unique<SceneViewport>();
    scene_viewport_->set_title("Scene Viewport");
    // render_scene() draws the scene under the canvas, which must not paint over it.
    scene_viewport_->set_gpu_scene_rendering(true);
    inspector_ = std::make_unique<InspectorPanel>();
    inspector_->set_title("Inspector");

    tf_tree_ = std::make_unique<TfTreePanel>(core_.tf());
    tf_tree_->set_title("TF Tree");

    param_editor_ = std::make_unique<ParamEditorPanel>(bridge->node());
    param_editor_->set_title("Parameter Editor");
    param_editor_->set_live_edit(true);
    param_editor_->set_node_list(
        [this]
        {
            std::vector<std::string> names;
            for (const NodeInfo& node : core_.discovery()->nodes())
            {
                // Names with an underscore in front are hidden ones, such as those of ros2
                // commands.
                if (!node.name.starts_with('_'))
                    names.push_back(node.full_name);
            }
            return names;
        });

    service_caller_ = std::make_unique<ServiceCallerPanel>(core_.service_caller());
    service_caller_->set_title("Service Caller");
    {
        const std::string& ns = bridge->node_namespace();
        service_caller_->set_own_node((ns.empty() || ns == "/" ? std::string("/") : ns + "/")
                                      + bridge->node_name());
    }

    topic_list_->set_topic_discovery(core_.discovery());

    wire_callbacks();

    // Runs on the hub thread.
    arrival_listener_ = core_.add_arrival_listener(
        [list  = topic_list_.get(),
         stats = topic_stats_.get()](const std::string& topic, size_t bytes, int64_t latency_us)
        {
            list->notify_message(topic, bytes);
            stats->notify_message(topic, bytes, latency_us);
        });

    topic_listener_ = core_.add_topic_events_listener(
        [this](const std::vector<RosTopicEvent>& events)
        {
            for (const auto& ev : events)
            {
                if (!ev.added)
                {
                    monitor_policy_.forget(ev.info.name);
                    topic_monitors_.erase(ev.info.name);
                }
            }
        });
}

RosPanels::~RosPanels()
{
    stop();
}

void RosPanels::stop()
{
    if (stopped_)
        return;
    stopped_ = true;

    // The Topic Monitor and Stats go with the panels: no call may reach them after this.
    core_.remove_arrival_listener(arrival_listener_);
    core_.remove_topic_events_listener(topic_listener_);
    core_.forget_image_store(&scene_images_);
    topic_monitors_.clear();
    diagnostics_->stop();
    topic_list_->set_echo_panel(nullptr);
    topic_list_->set_echo_factory({});
    topic_echo_.reset();
}

void RosPanels::wire_callbacks()
{
    topic_list_->set_select_callback([this](const std::string& topic)
                                     { actions_.request_select_topic(topic, {}); });
    topic_list_->set_plot_callback([this](const std::string& topic)
                                   { actions_.request_plot(topic, {}); });
    topic_list_->set_field_plot_callback(
        [this](const std::string& topic, const std::string& field, const std::string& type)
        { actions_.request_plot_field(topic, field, type); });
    topic_list_->set_favorite_callbacks([this](const std::string& topic)
                                        { return actions_.is_favorite_topic(topic); },
                                        [this](const std::string& topic)
                                        {
                                            if (!topic.empty())
                                                actions_.toggle_favorite_topic(topic);
                                        });
    topic_list_->set_rate_state_callback(
        [this](const TopicInfo& info) {
            return topic_rate_state(info.name,
                                    info.types.empty() ? std::string{} : info.types.front());
        });
    topic_list_->set_measure_callback([this](const std::string& topic, bool measure)
                                      { monitor_policy_.set_requested(topic, measure); });

    drag_drop_ = std::make_unique<FieldDragDrop>();
    drag_drop_->set_plot_request_callback([this](const FieldDragPayload& payload, PlotTarget target)
                                          { actions_.request_plot_drop(payload, target); });
    topic_list_->set_drag_drop(drag_drop_.get());
    topic_echo_->set_drag_drop(drag_drop_.get());

    // The monitor shows the echo inline.
    topic_list_->set_echo_panel(topic_echo_.get());
    topic_list_->set_echo_factory(
        [this](const std::string& topic) -> std::unique_ptr<TopicEchoPanel>
        {
            Ros2Bridge* bridge = core_.bridge();
            // Nobody publishes the topics of a bag.
            if (!bridge || bag_topic_names_.contains(topic))
                return nullptr;
            return std::make_unique<TopicEchoPanel>(bridge->node(),
                                                    *core_.introspector(),
                                                    bridge->hub());
        });

    topic_stats_->set_plot_callback(
        [this](const std::string& topic)
        {
            if (!topic.empty())
                actions_.request_plot(topic, {});
        });
    topic_stats_->set_echo_callback(
        [this](const std::string& topic)
        {
            if (!topic.empty())
                actions_.request_select_topic(topic, {});
            actions_.request_show_panel("ros.topic_echo");
        });
    topic_stats_->set_favorite_callback(
        [this](const std::string& topic)
        {
            if (!topic.empty())
                actions_.toggle_favorite_topic(topic);
        });
    topic_stats_->set_rate_state_callback(
        [this](const std::string& topic)
        { return topic_rate_state(topic, core_.topic_type(topic)); });
    topic_stats_->set_measure_callback([this](const std::string& topic)
                                       { monitor_policy_.set_requested(topic, true); });

    // Pass the bag-provided type: discovery may not know the topic.
    bag_info_->set_topic_select_callback([this](const std::string& topic, const std::string& type)
                                         { actions_.request_select_topic(topic, type); });
    bag_info_->set_topic_plot_callback([this](const std::string& topic, const std::string& type)
                                       { actions_.request_plot(topic, type); });
    // Every way of opening a bag, a drop on this panel included, goes through the
    // window; the panel only loads metadata when the window asks it to.
    bag_info_->set_bag_open_request_callback([this](const std::string& path)
                                             { return actions_.request_open_bag(path); });
    bag_info_->set_bag_close_callback([this]() { actions_.request_close_bag(); });

    log_viewer_->set_seek_callback([this](int64_t stamp_ns)
                                   { actions_.request_show_log_time(stamp_ns); });

    node_graph_->set_select_callback(
        [this](const GraphNode& n)
        {
            if (n.kind == GraphNodeKind::Topic)
            {
                actions_.request_select_topic(n.id, {});
            }
            else
            {
                param_editor_->set_target_node(n.id);
                actions_.request_show_panel("ros.param_editor");
            }
        });
    node_graph_->set_activate_callback(
        [this](const GraphNode& n)
        {
            if (n.kind == GraphNodeKind::Topic)
                actions_.request_plot(n.id, {});
        });
}

TopicRateState RosPanels::topic_rate_state(const std::string& topic, const std::string& type) const
{
    if (bag_topic_names_.contains(topic))
        return TopicRateState::Measured;   // as recorded
    const Ros2Bridge*           bridge = core_.bridge();
    const TopicSubscriptionHub* hub    = bridge ? bridge->hub() : nullptr;
    return monitor_policy_.state(topic, type, hub && hub->has_subscription(topic));
}

void RosPanels::poll(double now_s, float dt)
{
    if (stopped_)
        return;
    // A plot chosen in a topic's or field's context menu.
    FieldDragPayload payload;
    PlotTarget       target = PlotTarget::CurrentAxes;
    if (drag_drop_->consume_pending_request(payload, target) && payload.valid())
        actions_.request_plot_drop(payload, target);
    update_topic_monitors(now_s);
    update_echo_subscription(now_s);
    topic_list_->release_unused_echoes(now_s);
    if (node_graph_->take_shown())
        node_graph_->tick(dt);
    diagnostics_->poll();
}

uint64_t RosPanels::activity() const
{
    return diagnostics_->activity() + node_graph_->layout_step_count();
}

void RosPanels::update_topic_monitors(double now_s)
{
    Ros2Bridge* bridge = core_.bridge();
    if (!bridge)
        return;

    std::vector<MonitoredTopic> shown = topic_list_->take_shown_topics();
    // Bag topics show the rate they were recorded with.
    std::erase_if(shown,
                  [this](const MonitoredTopic& t) { return bag_topic_names_.contains(t.topic); });
    if (topic_stats_->take_shown())
    {
        // The selected topic is the one being looked at most closely.
        const std::string     topic     = topic_stats_->topic();
        const TopicDiscovery* discovery = core_.discovery();
        const TopicInfo       info =
            (topic.empty() || !discovery) ? TopicInfo{} : discovery->topic(topic);
        if (!info.types.empty())
            shown.insert(shown.begin(), MonitoredTopic{topic, info.types.front()});
    }

    const TopicMonitorPolicy::Changes changes = monitor_policy_.update(now_s, shown);
    for (const std::string& topic : changes.stop)
        topic_monitors_.erase(topic);
    for (const MonitoredTopic& t : changes.start)
    {
        // The handle only keeps the subscription alive: the arrival listener does the counting.
        TopicConsumer monitor = bridge->hub()->attach(t.topic, t.type, {.decode = false}, {});
        if (monitor.valid())
            topic_monitors_[t.topic] = std::move(monitor);
        else
            monitor_policy_.start_failed(t.topic);
    }
}

void RosPanels::update_echo_subscription(double now_s)
{
    constexpr double GRACE_S = 3.0;   // switching tabs back and forth keeps the subscription
    if (!topic_echo_)
        return;
    if (topic_echo_->take_shown())
        echo_last_shown_s_ = now_s;
    topic_echo_->set_wanted(echo_last_shown_s_ >= 0.0 && now_s - echo_last_shown_s_ <= GRACE_S);
}

void RosPanels::show_topic(const std::string& topic, const std::string& type)
{
    // A pinned Echo panel keeps its topic.
    if (topic_echo_ && !topic_echo_->manually_pinned())
        topic_echo_->set_topic(topic, type);
    topic_stats_->set_topic(topic);
}

void RosPanels::set_bag_mode(bool on)
{
    // The Topic Monitor lists the open bag's topics beside the live ones.
    std::vector<TopicInfo>                  bag_topics;
    std::unordered_map<std::string, double> rates;
    bag_topic_names_.clear();
    const BagPlayer* player = core_.bag_player();
    if (on && player && player->is_open())
    {
        for (const BagTopicInfo& info : player->metadata().topics)
        {
            TopicInfo topic;
            topic.name  = info.name;
            topic.types = {info.type};
            bag_topics.push_back(std::move(topic));
            bag_topic_names_.insert(info.name);
            const double seconds = player->metadata().duration_sec();
            rates[info.name] =
                seconds > 0.0 ? static_cast<double>(info.message_count) / seconds : 0.0;
        }
    }
    topic_list_->set_bag_topics(bag_topics, std::move(rates));
    raise_playback_ = on ? 3 : 0;

    if (!topic_echo_)
        return;
    topic_echo_->set_bag_echo_mode(on);
    if (on)
        topic_echo_->set_bag_playhead(0.0);
}

void RosPanels::set_bag_playhead(double sec)
{
    if (topic_echo_)
        topic_echo_->set_bag_playhead(sec);
}

#ifdef SPECTRA_ROS2_BAG
void RosPanels::ingest_bag_message(const BagMessage& msg, int64_t bag_start_ns)
{
    if (topic_echo_ && core_.introspector())
        topic_echo_->ingest_bag_message(msg, *core_.introspector(), bag_start_ns);
}

std::string RosPanels::bag_topic_wanted() const
{
    return topic_echo_ && topic_echo_->bag_echo_mode() && topic_echo_->wanted()
               ? topic_echo_->topic_name()
               : std::string();
}
#endif

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void RosPanels::draw_topic_list(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    topic_list_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_topic_echo(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (topic_echo_)
        topic_echo_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_topic_stats(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    topic_stats_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_bag_info(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    bag_info_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_bag_playback(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    // It may share its dock with other panels; not before it is docked.
    if (raise_playback_ > 0 && --raise_playback_ == 0)
        ImGui::SetNextWindowFocus();
    bag_playback_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_log_viewer(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    log_viewer_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_diagnostics(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    diagnostics_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_displays(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    const DisplayContext context = core_.display_context(&scene_images_);
    displays_->draw(p_open, core_.display_registry(), context, core_.displays());
#else
    (void)p_open;
#endif
}

void RosPanels::draw_fixed_frame_choice()
{
#ifdef SPECTRA_USE_IMGUI
    const std::string& chosen    = core_.chosen_fixed_frame();
    const std::string& current   = core_.fixed_frame();
    const std::string  automatic = current.empty() || !chosen.empty()
                                       ? std::string("Automatic")
                                       : "Automatic (" + current + ")";
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Fixed frame");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##fixed_frame", chosen.empty() ? automatic.c_str() : chosen.c_str()))
    {
        if (ImGui::Selectable(automatic.c_str(), chosen.empty()))
            actions_.request_fixed_frame({});
        for (const std::string& frame : core_.known_frames())
        {
            if (ImGui::Selectable(frame.c_str(), frame == chosen))
                actions_.request_fixed_frame(frame);
        }
        ImGui::EndCombo();
    }
    ImGui::Separator();
#endif
}

void RosPanels::draw_node_graph(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    node_graph_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_scene_viewport(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    scene_viewport_->draw(p_open, core_.fixed_frame(), core_.displays().size(), core_.scene());
#else
    (void)p_open;
#endif
}

void RosPanels::draw_inspector(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    inspector_->draw(p_open, core_.scene(), core_.fixed_frame(), core_.displays().size());
#else
    (void)p_open;
#endif
}

void RosPanels::draw_tf_tree(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    tf_tree_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_param_editor(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    param_editor_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_service_caller(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    service_caller_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosPanels::draw_display_windows()
{
    for (auto& display : core_.displays())
    {
        if (display)
            display->draw_auxiliary_ui();
    }
}

bool RosPanels::scene_canvas_valid() const
{
    const spectra::Rect canvas = scene_viewport_->canvas_rect();
    return canvas.w >= 1.0f && canvas.h >= 1.0f;
}

void RosPanels::release_gpu(Backend& backend)
{
    scene_renderer_->release(backend);
    scene_images_.release_all(backend);
}

void RosPanels::render_scene(Renderer& renderer, bool scene_panel_visible)
{
    spectra::Rect rect{};
    if (scene_panel_visible)
        rect = scene_viewport_->canvas_rect();
    if (rect.w < 1.0f || rect.h < 1.0f)
    {
        // Image panels still need their textures.
        scene_images_.sync(renderer.backend());
        scene_renderer_->idle(renderer.backend());
        return;
    }
    scene_renderer_->render(renderer,
                            core_.scene(),
                            scene_viewport_->camera(),
                            rect,
                            scene_viewport_->shown_background_rgba(),
                            scene_images_);
}

// ---------------------------------------------------------------------------
// Panel registration
// ---------------------------------------------------------------------------

const std::vector<std::string>& RosPanels::topic_panel_ids()
{
    static const std::vector<std::string> ids{"ros.topic_list",
                                              "ros.topic_echo",
                                              "ros.topic_stats"};
    return ids;
}

const std::vector<std::string>& RosPanels::tool_panel_ids()
{
    static const std::vector<std::string> ids{"ros.bag_info",
                                              "ros.bag_playback",
                                              "ros.log_viewer",
                                              "ros.diagnostics",
                                              "ros.node_graph",
                                              "ros.displays",
                                              "ros.scene_viewport",
                                              "ros.inspector",
                                              "ros.tf_tree",
                                              "ros.param_editor",
                                              "ros.service_caller"};
    return ids;
}

#ifdef SPECTRA_USE_IMGUI
using spectra::ui::Icon;
using spectra::ui::shell::CallbackPanel;
using spectra::ui::shell::DockSlot;
using spectra::ui::shell::PanelInfo;
using spectra::ui::shell::PanelRegistry;

const std::vector<RosPanels::PanelSpec>& RosPanels::panel_specs()
{
    // clang-format off
    static const std::vector<PanelSpec> specs{
        {"ros.topic_list",     "Topic Monitor",  "Topics",      Icon::List,      DockSlot::Left,   true,  &RosPanels::draw_topic_list},
        {"ros.topic_echo",     "Topic Echo",     "Topics",      Icon::Command,   DockSlot::Bottom, false, &RosPanels::draw_topic_echo},
        {"ros.topic_stats",    "Topic Stats",    "Topics",      Icon::BarChart,  DockSlot::Right,  false, &RosPanels::draw_topic_stats},
        {"ros.bag_info",       "Bag Info",       "Bag",         Icon::Database,  DockSlot::Left,   false, &RosPanels::draw_bag_info},
        {"ros.bag_playback",   "Bag Playback",   "Bag",         Icon::Play,      DockSlot::Bottom, false, &RosPanels::draw_bag_playback},
        {"ros.log_viewer",     "Log Viewer",     "Diagnostics", Icon::FileText,  DockSlot::Bottom, false, &RosPanels::draw_log_viewer},
        {"ros.diagnostics",    "Diagnostics",    "Diagnostics", Icon::Warning,   DockSlot::Right,  false, &RosPanels::draw_diagnostics},
        {"ros.node_graph",     "Node Graph",     "Diagnostics", Icon::Link,      DockSlot::Right,  false, &RosPanels::draw_node_graph},
        {"ros.displays",       "Displays",       "3D / RViz",   Icon::Eye,       DockSlot::Left,   false, &RosPanels::draw_displays},
        {"ros.scene_viewport", "3D Scene",       "3D / RViz",   Icon::Maximize,  DockSlot::Center, false, &RosPanels::draw_scene_viewport},
        {"ros.inspector",      "Inspector",      "3D / RViz",   Icon::Search,    DockSlot::Right,  false, &RosPanels::draw_inspector},
        {"ros.tf_tree",        "TF Tree",        "3D / RViz",   Icon::Timeline,  DockSlot::Left,   false, &RosPanels::draw_tf_tree},
        {"ros.param_editor",   "Param Editor",   "Services",    Icon::Settings,  DockSlot::Right,  false, &RosPanels::draw_param_editor},
        {"ros.service_caller", "Service Caller", "Services",    Icon::Wrench,    DockSlot::Right,  false, &RosPanels::draw_service_caller},
    };
    // clang-format on
    return specs;
}

namespace
{
void add_panels(RosPanels& panels, PanelRegistry& registry, const std::vector<std::string>& ids)
{
    for (const RosPanels::PanelSpec& spec : RosPanels::panel_specs())
    {
        if (std::find(ids.begin(), ids.end(), spec.id) == ids.end())
            continue;
        PanelInfo info;
        info.id              = spec.id;
        info.title           = spec.title;
        info.category        = spec.category;
        info.icon            = spec.icon;
        info.slot            = spec.slot;
        info.default_visible = spec.default_visible;
        registry.add(std::make_unique<CallbackPanel>(std::move(info),
                                                     [&panels, draw = spec.draw](bool* p_open)
                                                     { (panels.*draw)(p_open); }));
    }
}
}   // namespace

void RosPanels::register_topic_panels(PanelRegistry& registry)
{
    add_panels(*this, registry, topic_panel_ids());
}

void RosPanels::register_tool_panels(PanelRegistry& registry)
{
    add_panels(*this, registry, tool_panel_ids());
}

void RosPanels::register_panels(PanelRegistry& registry)
{
    register_topic_panels(registry);
    register_tool_panels(registry);
}

void RosPanels::unregister_panels(PanelRegistry& registry)
{
    for (const auto& id : topic_panel_ids())
        registry.remove(id);
    for (const auto& id : tool_panel_ids())
        registry.remove(id);
}
#endif

}   // namespace spectra::adapters::ros2
