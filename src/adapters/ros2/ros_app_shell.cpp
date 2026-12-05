#include "ros_app_shell.hpp"

#include "core/label_layout.hpp"
#include "default_plot_field.hpp"
#include "plot_area_visibility.hpp"
#include "plot_loading_state.hpp"
#include "plot_slot_layout.hpp"
#include "plot_wheel_rule.hpp"
#include "plot_y_autofit_rule.hpp"
#include "ui/topic_header_stamp.hpp"
#include "series_value_at.hpp"

#include <spectra/logger.hpp>

#include "ros_app_shell_drop_targets.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <string_view>
#include "display/grid_display.hpp"
#include "display/image_display.hpp"
#include "display/laserscan_display.hpp"
#include "display/marker_display.hpp"
#include "display/occupancy_grid_display.hpp"
#include "display/odometry_display.hpp"
#include "display/path_display.hpp"
#include "display/polygon_display.hpp"
#include "display/pose_array_display.hpp"
#include "display/pose_covariance_display.hpp"
#include "display/pointcloud_display.hpp"
#include "display/range_display.hpp"
#include "display/pose_display.hpp"
#include "display/robot_model_display.hpp"
#include "display/tf_display.hpp"
#include "display/vector_display.hpp"
#include "ui/docking/split_view.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/floating_window_placement.hpp"
#include "ui/plot_toolbar.hpp"
#include "ui/theme/icons.hpp"

// AxisLinkManager — needed for wiring InputHandler to subplot link manager.
#include "ui/data/axis_link.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/imgui/widgets.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/shell/app_shell.hpp"
    #include "ui/shell/canvas_host.hpp"
    #include "ui/theme/glass_draw.hpp"
    #include "ui/theme/theme.hpp"
    #ifdef IMGUI_HAS_DOCK
        #include <imgui_internal.h>
    #endif
#endif

namespace spectra::adapters::ros2
{

namespace
{
const char* session_line_style_name(spectra::LineStyle style)
{
    switch (style)
    {
        case spectra::LineStyle::None:
            return "none";
        case spectra::LineStyle::Solid:
            return "solid";
        case spectra::LineStyle::Dashed:
            return "dashed";
        case spectra::LineStyle::Dotted:
            return "dotted";
        case spectra::LineStyle::DashDot:
            return "dashdot";
        case spectra::LineStyle::DashDotDot:
            return "dashdotdot";
    }
    return "solid";
}

bool parse_line_style(const std::string& name, spectra::LineStyle& out)
{
    static constexpr std::array<spectra::LineStyle, 6> ALL = {spectra::LineStyle::None,
                                                              spectra::LineStyle::Solid,
                                                              spectra::LineStyle::Dashed,
                                                              spectra::LineStyle::Dotted,
                                                              spectra::LineStyle::DashDot,
                                                              spectra::LineStyle::DashDotDot};
    for (const spectra::LineStyle style : ALL)
    {
        if (name == session_line_style_name(style))
        {
            out = style;
            return true;
        }
    }
    return false;
}

// The label without the " x s + o" suffix the plot manager appends to it.
std::string strip_label_suffix(const std::string& label, const std::string& suffix)
{
    if (!suffix.empty() && label.size() >= suffix.size()
        && label.compare(label.size() - suffix.size(), suffix.size(), suffix) == 0)
        return label.substr(0, label.size() - suffix.size());
    return label;
}

bool axis_limits_changed(const spectra::AxisLimits& a,
                         const spectra::AxisLimits& b,
                         double                     eps = 1e-6)
{
    return std::abs(a.min - b.min) > eps || std::abs(a.max - b.max) > eps;
}

bool env_flag_is_truthy(const char* value)
{
    if (!value || value[0] == '\0')
        return false;

    const std::string_view text(value);
    return text == "1" || text == "true" || text == "TRUE" || text == "yes" || text == "YES"
           || text == "on" || text == "ON";
}

constexpr float kPlotAreaMinWindowWidth     = 900.0f;
constexpr float kPlotAreaMinWindowHeight    = 200.0f;
constexpr float kPlotAreaTimeSliderMinWidth = 120.0f;
constexpr float kPlotAreaTimeSliderMaxWidth = 220.0f;
constexpr float kPlotAreaMinViewportHeight  = 96.0f;
constexpr float kPlotAreaButtonSpacing      = 4.0f;

#ifdef SPECTRA_USE_IMGUI
ImVec4 theme_to_imvec4(const spectra::ui::Color& c)
{
    return ImVec4(c.r, c.g, c.b, c.a);
}

// "Loading ... N%" centred in [min, max], with a thin progress bar under it when the loaded
// fraction (0..1) is known.
void draw_centered_loading(ImDrawList*        dl,
                           const ImVec2&      min,
                           const ImVec2&      max,
                           const std::string& text,
                           double             fraction)
{
    if (!dl || max.x <= min.x || max.y <= min.y)
        return;
    const auto&  th   = spectra::ui::theme();
    const ImVec2 size = ImGui::CalcTextSize(text.c_str());
    const ImVec2 mid((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
    const ImVec2 at(std::max(min.x, mid.x - size.x * 0.5f), mid.y - size.y * 0.5f);
    dl->AddText(at,
                ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(th.text_secondary)),
                text.c_str());
    if (fraction >= 0.0 && fraction <= 1.0)
    {
        const float bar_w = std::min(std::max(size.x, 120.0f), max.x - min.x);
        const float bar_h = 3.0f;
        const float x0    = mid.x - bar_w * 0.5f;
        const float y0    = at.y + size.y + 6.0f;
        dl->AddRectFilled(ImVec2(x0, y0),
                          ImVec2(x0 + bar_w, y0 + bar_h),
                          ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(th.bg_tertiary)),
                          bar_h * 0.5f);
        dl->AddRectFilled(ImVec2(x0, y0),
                          ImVec2(x0 + bar_w * static_cast<float>(fraction), y0 + bar_h),
                          ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(th.accent)),
                          bar_h * 0.5f);
    }
}

constexpr const char* kRosPanelIds[] = {
    "ros.topic_list",
    "ros.topic_echo",
    "ros.topic_stats",
    "ros.plot_area",
    "ros.expression_editor",
    "ros.bag_info",
    "ros.bag_playback",
    "ros.log_viewer",
    "ros.diagnostics",
    "ros.node_graph",
    "ros.displays",
    "ros.scene_viewport",
    "ros.inspector",
    "ros.tf_tree",
    "ros.param_editor",
    "ros.service_caller",
};

std::map<std::string, bool> layout_preset_visibility_map(
    RosAppShell::LayoutPreset preset,
    const std::map<std::string, bool>* /*existing*/)
{
    std::map<std::string, bool> vis;
    for (const char* id : kRosPanelIds)
        vis[id] = false;

    auto show = [&](const char* id) { vis[id] = true; };

    switch (preset)
    {
        case RosAppShell::LayoutPreset::Default:
            show("ros.topic_list");
            show("ros.topic_echo");
            show("ros.topic_stats");
            show("ros.plot_area");
            break;
        case RosAppShell::LayoutPreset::Debug:
            show("ros.topic_list");
            show("ros.topic_echo");
            show("ros.log_viewer");
            show("ros.topic_stats");
            break;
        case RosAppShell::LayoutPreset::Monitor:
            show("ros.plot_area");
            show("ros.diagnostics");
            show("ros.topic_stats");
            show("ros.topic_list");
            break;
        case RosAppShell::LayoutPreset::BagReview:
            show("ros.bag_playback");
            show("ros.bag_info");
            show("ros.plot_area");
            break;
        case RosAppShell::LayoutPreset::RViz:
            show("ros.displays");
            show("ros.scene_viewport");
            show("ros.inspector");
            show("ros.tf_tree");
            show("ros.topic_list");
            break;
        case RosAppShell::LayoutPreset::RVizPlot:
            show("ros.displays");
            show("ros.scene_viewport");
            show("ros.inspector");
            show("ros.tf_tree");
            show("ros.plot_area");
            show("ros.topic_list");
            show("ros.topic_stats");
            break;
    }

    return vis;
}

namespace
{
class RosCanvasHost : public spectra::ui::shell::CanvasHost
{
   public:
    explicit RosCanvasHost(spectra::LayoutManager* lm) : CanvasHost(lm) {}

    void set_plot_canvas_rect(const spectra::Rect& rect, bool valid)
    {
        plot_rect_       = rect;
        plot_rect_valid_ = valid;
    }

    void draw() override {}

   private:
    spectra::Rect plot_rect_{};
    bool          plot_rect_valid_ = false;
};
}   // namespace
#endif
}   // namespace

LayoutMode parse_layout_mode(const std::string& s)
{
    if (s == "plot-only")
        return LayoutMode::PlotOnly;
    if (s == "monitor")
        return LayoutMode::Monitor;
    if (s == "rviz")
        return LayoutMode::RViz;
    if (s == "rviz-plot")
        return LayoutMode::RVizPlot;
    return LayoutMode::Default;
}

const char* layout_mode_name(LayoutMode m)
{
    switch (m)
    {
        case LayoutMode::Default:
            return "default";
        case LayoutMode::PlotOnly:
            return "plot-only";
        case LayoutMode::Monitor:
            return "monitor";
        case LayoutMode::RViz:
            return "rviz";
        case LayoutMode::RVizPlot:
            return "rviz-plot";
    }
    return "default";
}

bool should_skip_debug_validation_for_ros_app(const char* no_validation_env,
                                              const char* enable_validation_env)
{
    if (no_validation_env != nullptr)
        return env_flag_is_truthy(no_validation_env);

    if (enable_validation_env != nullptr)
        return !env_flag_is_truthy(enable_validation_env);

    return true;
}

bool should_trim_vulkan_loader_environment_for_ros_app(const char* preserve_loader_env)
{
    return !env_flag_is_truthy(preserve_loader_env);
}

bool is_rviz_layout(LayoutMode layout)
{
    return layout == LayoutMode::RViz || layout == LayoutMode::RVizPlot;
}

RosAppConfig parse_args(int argc, char** argv, std::string& error_out)
{
    RosAppConfig cfg;
    error_out.clear();

    // A bag given without a flag (`spectra-ros my.mcap`); --bag takes precedence.
    std::string positional_bag;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg(argv[i]);

        if (arg == "--help" || arg == "-h")
        {
            error_out =
                "Usage: spectra-ros [BAG_PATH] [--topics TOPIC[:FIELD] ...] [--bag BAG_FILE] "
                "[--session FILE.spectra-ros-session] [--no-restore] "
                "[--layout default|plot-only|monitor|rviz|rviz-plot] [--window-s SECONDS] "
                "[--rate R] [--loop true|false] [--sim-time] "
                "[--node-name NAME] [--rows N] [--cols N]\n";
            return cfg;
        }

        if (arg == "--topics" || arg == "-t")
        {
            while (i + 1 < argc && argv[i + 1][0] != '-' && !BagInfoPanel::is_bag_path(argv[i + 1]))
            {
                ++i;
                cfg.initial_topics.emplace_back(argv[i]);
            }
            continue;
        }

        if ((arg == "--bag" || arg == "-b") && i + 1 < argc)
        {
            cfg.bag_file = argv[++i];
            continue;
        }

        if (arg == "--rate" && i + 1 < argc)
        {
            try
            {
                cfg.bag_rate = std::stod(argv[++i]);
            }
            catch (...)
            {
                error_out = "Invalid --rate value";
                return cfg;
            }
            continue;
        }

        if (arg == "--loop" && i + 1 < argc)
        {
            const std::string v = argv[++i];
            cfg.bag_loop        = (v == "1" || v == "true" || v == "TRUE" || v == "yes");
            continue;
        }

        if (arg == "--sim-time")
        {
            cfg.use_sim_time = true;
            continue;
        }

        if ((arg == "--session" || arg == "-s") && i + 1 < argc)
        {
            cfg.session_file = argv[++i];
            continue;
        }

        if (arg == "--no-restore")
        {
            cfg.no_restore = true;
            continue;
        }

        if ((arg == "--layout" || arg == "-l") && i + 1 < argc)
        {
            cfg.layout = parse_layout_mode(argv[++i]);
            continue;
        }

        if (!arg.empty() && arg.front() != '-' && positional_bag.empty()
            && BagInfoPanel::is_bag_path(arg))
        {
            positional_bag = arg;
            continue;
        }

        if ((arg == "--window-s" || arg == "-w") && i + 1 < argc)
        {
            try
            {
                cfg.time_window_s = std::stod(argv[++i]);
            }
            catch (...)
            {
                error_out = "Invalid --window-s value";
                return cfg;
            }
            continue;
        }

        if ((arg == "--node-name" || arg == "-n") && i + 1 < argc)
        {
            cfg.node_name = argv[++i];
            continue;
        }

        if (arg == "--rows" && i + 1 < argc)
        {
            try
            {
                cfg.subplot_rows = std::stoi(argv[++i]);
            }
            catch (...)
            {
                error_out = "Invalid --rows value";
                return cfg;
            }
            continue;
        }

        if (arg == "--cols" && i + 1 < argc)
        {
            try
            {
                cfg.subplot_cols = std::stoi(argv[++i]);
            }
            catch (...)
            {
                error_out = "Invalid --cols value";
                return cfg;
            }
            continue;
        }
    }

    if (cfg.bag_file.empty())
        cfg.bag_file = positional_bag;

    if (cfg.subplot_rows < 1)
        cfg.subplot_rows = 1;
    if (cfg.subplot_cols < 1)
        cfg.subplot_cols = 1;
    if (cfg.time_window_s < RosPlotManager::MIN_WINDOW_S)
        cfg.time_window_s = RosPlotManager::MIN_WINDOW_S;
    if (cfg.time_window_s > RosPlotManager::MAX_WINDOW_S)
        cfg.time_window_s = RosPlotManager::MAX_WINDOW_S;

    return cfg;
}

RosAppShell::RosAppShell(const RosAppConfig& cfg)
#ifdef SPECTRA_USE_IMGUI
    : spectra::ui::shell::AppShell(
          spectra::ui::shell::AppShellConfig{.nav_rail = true, .app_name = "Spectra ROS"}),
      cfg_(cfg)
#else
    : cfg_(cfg)
#endif
{
    screenshot_export_     = std::make_unique<RosScreenshotExport>();
    session_mgr_           = std::make_unique<RosSessionManager>();
    session_save_path_buf_ = RosSessionManager::default_session_path(cfg_.node_name);
    autosave_path_         = cfg_.autosave_file.empty() ? RosSessionManager::default_autosave_path()
                                                        : cfg_.autosave_file;
    for (const auto& topic : session_mgr_->load_favorites())
        favorite_topics_.insert(topic);
}

RosAppShell::~RosAppShell()
{
    shutdown();
}

void RosAppShell::set_nav_rail_width(float px)
{
    nav_rail_width_ = std::clamp(px, 180.0f, 360.0f);
    sync_layout_chrome();
}

#ifdef SPECTRA_USE_IMGUI
bool RosAppShell::panel_visible(const char* id) const
{
    if (!is_initialized())
    {
        const auto it = pending_panel_visibility_.find(id);
        if (it != pending_panel_visibility_.end())
            return it->second;
        return false;
    }
    const auto* panel = panels().find(id);
    return panel && panel->visible();
}

void RosAppShell::set_panel_visible(const char* id, bool v)
{
    if (!is_initialized())
    {
        pending_panel_visibility_[id] = v;
        return;
    }
    panels().set_visible(id, v);
}

bool RosAppShell::nav_rail_visible() const
{
    return config_.nav_rail;
}

bool RosAppShell::nav_rail_expanded() const
{
    return nav_rail().expanded();
}

float RosAppShell::nav_rail_width() const
{
    return nav_rail_width_;
}

void RosAppShell::set_nav_rail_visible(bool v)
{
    config_.nav_rail = v;
    sync_layout_chrome();
}

void RosAppShell::set_nav_rail_expanded(bool v)
{
    nav_rail().set_expanded(v);
    sync_layout_chrome();
}

void RosAppShell::set_layout_manager(spectra::LayoutManager* lm)
{
    AppShell::set_layout_manager(lm);
    sync_layout_chrome();
}

void RosAppShell::bind_imgui(spectra::ImGuiIntegration* imgui)
{
    imgui_ = imgui;
    set_chrome_integration(imgui);
}

void RosAppShell::sync_layout_chrome()
{
    if (spectra::LayoutManager* lm = layout_manager())
    {
        lm->set_nav_rail_visible(config_.nav_rail);
        lm->set_nav_rail_expanded(nav_rail().expanded());
        lm->set_nav_rail_width(nav_rail_width_);
    }
    // Keep ImGuiIntegration::show_nav_rail_ aligned so window_runtime reserves rail width.
    if (imgui_)
        imgui_->set_nav_rail_visible(config_.nav_rail);
}

std::unique_ptr<spectra::ui::shell::CanvasHost> RosAppShell::create_canvas_host()
{
    auto host        = std::make_unique<RosCanvasHost>(layout_manager());
    ros_canvas_host_ = host.get();
    return host;
}
#else
bool RosAppShell::panel_visible(const char*) const
{
    return false;
}

void RosAppShell::set_panel_visible(const char*, bool) {}

bool RosAppShell::nav_rail_visible() const
{
    return false;
}
bool RosAppShell::nav_rail_expanded() const
{
    return false;
}
float RosAppShell::nav_rail_width() const
{
    return 220.0f;
}
void RosAppShell::set_nav_rail_visible(bool) {}
void RosAppShell::set_nav_rail_expanded(bool) {}
void RosAppShell::set_layout_manager(spectra::LayoutManager*) {}
void RosAppShell::sync_layout_chrome() {}
#endif

bool RosAppShell::init(int argc, char** argv)
{
    bridge_ = std::make_unique<Ros2Bridge>();
    intr_   = std::make_unique<MessageIntrospector>();

    bridge_->set_use_sim_time(cfg_.use_sim_time);
    if (!bridge_->init(cfg_.node_name, cfg_.node_ns, argc, argv))
        return false;

    discovery_ = std::make_unique<TopicDiscovery>(bridge_->node());
    discovery_->set_self_node_name(bridge_->node()->get_fully_qualified_name());

    plot_mgr_    = std::make_unique<RosPlotManager>(*bridge_, *intr_);
    subplot_mgr_ = std::make_unique<SubplotManager>(*bridge_,
                                                    *intr_,
                                                    cfg_.subplot_rows,
                                                    cfg_.subplot_cols,
                                                    canvas_figure_);
    subplot_mgr_->set_time_window(cfg_.time_window_s);
    plot_mgr_->set_time_window(cfg_.time_window_s);

    plot_mgr_->set_topic_discovery(discovery_.get());
    subplot_mgr_->set_topic_discovery(discovery_.get());

    // CSV / TSV export and bag recording work on the plots on screen.
    export_ctl_->bind(subplot_mgr_.get(), bridge_->node(), discovery_.get());
    export_ctl_->set_target_slots_provider([this]() { return target_slots(); });
    export_ctl_->set_status_sink(
        [this](const std::string& msg, bool error) {
            set_status(msg,
                       error ? 5.0f : 4.0f,
                       error ? StatusSeverity::Error : StatusSeverity::Success);
        });
    export_ctl_->set_bag_open_probe([this]() { return bag_player_ && bag_player_->is_open(); });

    // Wire the core InputHandler to the SubplotManager's figure so all
    // pan/zoom/scroll interactions use the existing, well-tested code path
    // (with animations, inertia, undo, axis linking, etc.) instead of the
    // manual reimplementations that were here before.
    input_handler_.set_figure(&subplot_mgr_->figure());
    input_handler_.set_axis_link_manager(&subplot_mgr_->link_manager());

    topic_list_  = std::make_unique<TopicListPanel>();
    topic_stats_ = std::make_unique<TopicStatsOverlay>();
    topic_echo_  = std::make_unique<TopicEchoPanel>(bridge_->node(), *intr_, bridge_->hub());

    topic_list_->set_title("Topic Monitor");
    topic_stats_->set_title("Topic Statistics");
    topic_stats_->set_subplot_manager(subplot_mgr_.get());
    topic_echo_->set_title("Topic Echo");
    topic_echo_->set_ask_before_large(true);

    bag_info_ = std::make_unique<BagInfoPanel>();
    bag_info_->set_title("Bag Info");

    bag_player_         = std::make_unique<BagPlayer>(*plot_mgr_, *intr_);
    bag_display_sync_   = std::make_unique<BagDisplaySync>();
    bag_playback_panel_ = std::make_unique<BagPlaybackPanel>(bag_player_.get());
    bag_playback_panel_->set_title("Bag Playback");

    log_viewer_ = std::make_unique<RosLogViewer>(bridge_->node());
    log_viewer_->subscribe();
    log_viewer_panel_ = std::make_unique<LogViewerPanel>(*log_viewer_);
    log_viewer_panel_->set_title("ROS2 Log");

    diag_panel_ = std::make_unique<DiagnosticsPanel>();
    diag_panel_->set_title("Diagnostics");
    diag_panel_->set_node(bridge_->node().get());
    diag_panel_->start();

    displays_panel_ = std::make_unique<DisplaysPanel>();
    displays_panel_->set_title("Displays");

    node_graph_panel_ = std::make_unique<NodeGraphPanel>();
    node_graph_panel_->set_title("Node Graph");
    node_graph_panel_->set_topic_discovery(discovery_.get());

    scene_viewport_ = std::make_unique<SceneViewport>();
    scene_viewport_->set_title("Scene Viewport");
    inspector_panel_ = std::make_unique<InspectorPanel>();
    inspector_panel_->set_title("Inspector");

    tf_tree_panel_ = std::make_unique<TfTreePanel>();
    tf_tree_panel_->set_title("TF Tree");
    tf_tree_panel_->set_node(bridge_->node());
    tf_tree_panel_->start();

    param_editor_ = std::make_unique<ParamEditorPanel>(bridge_->node());
    param_editor_->set_title("Parameter Editor");
    param_editor_->set_live_edit(true);

    service_caller_ =
        std::make_unique<ServiceCaller>(bridge_->node(), intr_.get(), discovery_.get());
    service_caller_panel_ = std::make_unique<ServiceCallerPanel>(service_caller_.get());
    service_caller_panel_->set_title("Service Caller");

    expression_editor_ = std::make_unique<ExpressionEditor>();
    wire_expression_editor();

    register_builtin_displays();

    bag_info_->set_topic_select_callback(
        [this](const std::string& topic, const std::string& type)
        {
            // Pass the bag-provided type directly so discovery is not needed.
            on_topic_selected(topic, type);
        });
    bag_info_->set_topic_plot_callback([this](const std::string& topic, const std::string& type)
                                       { add_topic_plot(topic, type); });
    // Every way of opening a bag, a drop on this panel included, goes through
    // open_bag(); the panel only loads metadata when open_bag() asks it to.
    bag_info_->set_bag_open_request_callback([this](const std::string& path)
                                             { return open_bag(path); });
    bag_info_->set_bag_close_callback([this]() { close_bag(); });

    topic_list_->set_topic_discovery(discovery_.get());

    discovery_->set_topic_callback(
        [this](const TopicInfo& info, bool added)
        {
            std::lock_guard<std::mutex> lk(pending_topic_events_mutex_);
            pending_topic_events_.emplace_back(info, added);
        });
    // A publisher that appears later, or restarts, may offer another QoS.
    discovery_->set_refresh_done_callback([hub = bridge_->hub()]() { hub->update_qos(); });

    wire_topic_statistics();
    wire_panel_callbacks();
    wire_bag_time_clock();

#ifdef SPECTRA_USE_IMGUI
    initialize();
    nav_rail().set_search_enabled(true);
#endif

    setup_layout_visibility();
    seed_default_rviz_displays_if_needed();

    bridge_->start_spin();
    discovery_->start();

    subscribe_initial_topics();

    if (!cfg_.bag_file.empty())
        open_bag(cfg_.bag_file);

    restore_startup_session();
    autosave_enabled_ = true;

    return true;
}

void RosAppShell::restore_startup_session()
{
    std::error_code ec;
    const bool      autosave_exists =
        !autosave_path_.empty() && std::filesystem::is_regular_file(autosave_path_, ec);

    // A topic list on the command line is the plot set the user asked for.
    const bool no_restore = cfg_.no_restore || !cfg_.initial_topics.empty();

    const std::optional<std::string> choice =
        choose_startup_session(cfg_.session_file, no_restore, autosave_path_, autosave_exists);
    if (!choice)
        return;

    if (!cfg_.session_file.empty())
    {
        const LoadResult lr = load_session(*choice);
        if (!lr.ok)
        {
            SPECTRA_LOG_WARN("ros", "failed to load session '{}': {}", *choice, lr.error);
        }
        return;
    }

    // The autosave is read without touching the recent list.
    const LoadResult lr = session_mgr_->read_session(*choice);
    if (!lr.ok)
    {
        SPECTRA_LOG_WARN("ros", "failed to restore autosave '{}': {}", *choice, lr.error);
        return;
    }
    apply_session(lr.session);
}

bool RosAppShell::write_autosave()
{
    if (!session_mgr_ || autosave_path_.empty())
        return false;

    autosave_signature_ = plot_layout_signature();

    RosSession session = capture_session();
    session.saved_at   = RosSessionManager::current_iso8601();

    const SaveResult result = session_mgr_->write_session(session, autosave_path_);
    if (!result.ok)
    {
        SPECTRA_LOG_WARN("ros", "autosave failed: {}", result.error);
        return false;
    }
    return true;
}

void RosAppShell::autosave_tick(double dt_s)
{
    if (!autosave_enabled_)
        return;

    autosave_elapsed_s_ += dt_s;
    if (autosave_elapsed_s_ < AUTOSAVE_INTERVAL_S)
        return;
    autosave_elapsed_s_ = 0.0;

    if (plot_layout_signature() != autosave_signature_)
        write_autosave();
}

std::string RosAppShell::plot_layout_signature() const
{
    RosSession session = capture_session();
    session.imgui_ini_data.clear();
    session.saved_at.clear();
    return RosSessionManager::serialize(session);
}

void RosAppShell::detach_canvas_figure()
{
    // The window is closing: save the plots now, while they still exist.  After
    // the detach there is nothing left to capture, so no later write may replace it.
    if (autosave_enabled_)
    {
        write_autosave();
        autosave_enabled_ = false;
    }

    if (subplot_mgr_)
        subplot_mgr_->detach_external_figure();
    canvas_figure_ = nullptr;
}

void RosAppShell::shutdown()
{
    if (!bridge_)
        return;

    // Only the autosave is written on exit, never a loaded or saved session file.
    if (autosave_enabled_)
        write_autosave();

    if (discovery_)
    {
        discovery_->set_topic_callback(nullptr);
        discovery_->set_refresh_done_callback(nullptr);
        discovery_->stop();
    }

    // Stop a running bag recording (flushes its write queue) while the node is alive.
    if (export_ctl_)
        export_ctl_->unbind();

    // Tear down ROS subscriptions while the executor is still running.
    if (bridge_->hub())
        bridge_->hub()->set_arrival_observer(nullptr);
    topic_monitors_.clear();
    if (diag_panel_)
        diag_panel_->stop();
    if (tf_tree_panel_)
        tf_tree_panel_->stop();
    if (log_viewer_)
        log_viewer_->unsubscribe();
    for (auto& display : displays_)
    {
        if (display)
            display->on_destroy();
    }
    display_activation_state_.clear();
    displays_.clear();
    scene_manager_.clear();
    bag_loader_.reset();   // joins the worker before the plots go
    subplot_mgr_.reset();
    plot_mgr_.reset();
    topic_echo_.reset();

    bridge_->stop_spin();

    bag_playback_panel_.reset();
    bag_player_.reset();
    service_caller_panel_.reset();
    service_caller_.reset();
    param_editor_.reset();
    expression_editor_.reset();
    tf_tree_panel_.reset();
    inspector_panel_.reset();
    node_graph_panel_.reset();
    diag_panel_.reset();
    log_viewer_panel_.reset();
    log_viewer_.reset();
    bag_info_.reset();
    scene_viewport_.reset();
    displays_panel_.reset();

    topic_stats_.reset();
    topic_list_.reset();
    drag_drop_.reset();

    discovery_.reset();

    bridge_->shutdown();
    bridge_.reset();
    intr_.reset();
}

void RosAppShell::drain_pending_topic_events()
{
    std::vector<std::pair<TopicInfo, bool>> pending;
    {
        std::lock_guard<std::mutex> lk(pending_topic_events_mutex_);
        pending.swap(pending_topic_events_);
    }

    for (const auto& [info, added] : pending)
    {
        if (!added)
        {
            monitor_policy_.forget(info.name);
            topic_monitors_.erase(info.name);
        }
        else if (!info.types.empty())
            retry_pending_plots(info.name, info.types.front());
    }
    if (!pending.empty() && !pending_expression_entries_.empty())
        retry_pending_expressions();
}

void RosAppShell::queue_pending_plot(PendingPlotRequest request)
{
    const int slot = request.session_entry ? request.session_entry->subplot_slot : -1;
    for (const auto& p : pending_plot_requests_)
    {
        const int other = p.session_entry ? p.session_entry->subplot_slot : -1;
        if (p.topic == request.topic && p.field_path == request.field_path && other == slot)
            return;   // already waiting
    }
    set_status("Waiting for " + request.topic, 3.0f);
    pending_plot_requests_.push_back(std::move(request));
}

void RosAppShell::retry_pending_plots(const std::string& topic, const std::string& type_name)
{
    // Move the matches out first: replaying a request may touch the list.
    std::vector<PendingPlotRequest> ready;
    std::vector<PendingPlotRequest> waiting;
    for (auto& p : pending_plot_requests_)
        (p.topic == topic ? ready : waiting).push_back(std::move(p));
    pending_plot_requests_ = std::move(waiting);

    // The type is now known, so any further failure is reported, not retried.
    for (auto& p : ready)
    {
        if (p.session_entry)
        {
            p.session_entry->type_name = type_name;
            apply_subscription_entry(*p.session_entry);
        }
        else
        {
            add_topic_plot(p.field_path.empty() ? p.topic : p.topic + ':' + p.field_path,
                           type_name);
        }
    }
}

void RosAppShell::draw_pending_plot_notes() const
{
#ifdef SPECTRA_USE_IMGUI
    for (const auto& p : pending_plot_requests_)
        ImGui::TextDisabled("waiting for %s", p.topic.c_str());
#endif
}

void RosAppShell::wire_topic_statistics()
{
    // Runs on the hub thread.
    bridge_->hub()->set_arrival_observer(
        [this, stamped_types = std::unordered_map<std::string, bool>{}](
            const TopicArrival& arrival) mutable
        {
            const size_t bytes = arrival.message.size();
            ++total_messages_;
            topic_list_->notify_message(arrival.topic, bytes);

            // A stamped type (it starts with a std_msgs/Header) gets its latency from the
            // stamp.
            auto it = stamped_types.find(arrival.type);
            if (it == stamped_types.end())
            {
                const auto schema  = intr_->introspect(arrival.type);
                const bool stamped = schema && schema_starts_with_header_stamp(*schema);
                it                 = stamped_types.emplace(arrival.type, stamped).first;
            }
            int64_t latency_us = -1;
            if (it->second)
            {
                const auto& rcl      = arrival.message.get_rcl_serialized_message();
                const auto  stamp_ns = cdr_leading_header_stamp_ns(
                    std::span<const uint8_t>(rcl.buffer, rcl.buffer_length));
                if (stamp_ns)
                {
                    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::system_clock::now().time_since_epoch())
                                               .count();
                    latency_us = header_latency_us(now_ns, *stamp_ns);
                }
            }
            topic_stats_->notify_message(arrival.topic, bytes, latency_us);
        });

    topic_list_->set_rate_state_callback(
        [this](const TopicInfo& info) {
            return topic_rate_state(info.name,
                                    info.types.empty() ? std::string{} : info.types.front());
        });
    topic_list_->set_measure_callback([this](const std::string& topic, bool measure)
                                      { monitor_policy_.set_requested(topic, measure); });
    topic_stats_->set_rate_state_callback(
        [this](const std::string& topic)
        { return topic_rate_state(topic, detect_topic_type(topic)); });
    topic_stats_->set_measure_callback([this](const std::string& topic)
                                       { monitor_policy_.set_requested(topic, true); });
}

TopicRateState RosAppShell::topic_rate_state(const std::string& topic,
                                             const std::string& type) const
{
    const TopicSubscriptionHub* hub = bridge_ ? bridge_->hub() : nullptr;
    return monitor_policy_.state(topic, type, hub && hub->has_subscription(topic));
}

void RosAppShell::update_topic_monitors(double now_s)
{
    std::vector<MonitoredTopic> shown = topic_list_->take_shown_topics();
    if (topic_stats_->take_shown())
    {
        // The selected topic is the one being looked at most closely.
        const std::string topic = topic_stats_->topic();
        const TopicInfo   info  = topic.empty() ? TopicInfo{} : discovery_->topic(topic);
        if (!info.types.empty())
            shown.insert(shown.begin(), MonitoredTopic{topic, info.types.front()});
    }

    const TopicMonitorPolicy::Changes changes = monitor_policy_.update(now_s, shown);
    for (const std::string& topic : changes.stop)
        topic_monitors_.erase(topic);
    for (const MonitoredTopic& t : changes.start)
    {
        // The handle only keeps the subscription alive: the arrival observer does the counting.
        TopicConsumer monitor = bridge_->hub()->attach(t.topic, t.type, {.decode = false}, {});
        if (monitor.valid())
            topic_monitors_[t.topic] = std::move(monitor);
        else
            monitor_policy_.start_failed(t.topic);
    }
}

void RosAppShell::update_echo_subscription(double now_s)
{
    constexpr double GRACE_S = 3.0;   // switching tabs back and forth keeps the subscription
    if (topic_echo_->take_shown())
        echo_last_shown_s_ = now_s;
    topic_echo_->set_wanted(echo_last_shown_s_ >= 0.0 && now_s - echo_last_shown_s_ <= GRACE_S);
}

void RosAppShell::poll()
{
    if (!bridge_)
        return;

    if (!rclcpp::ok())
    {
        request_shutdown();
        return;
    }

    drain_pending_topic_events();

    const double now_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();

    // "Now" for the scroll controllers: the node clock, the same clock the
    // subscribers stamp received samples with.  Follows /clock under use_sim_time.
    const double wall_now_s = bridge_->now_seconds();

    double dt = 1.0 / 60.0;
    if (last_poll_time_s_ > 0.0)
        dt = std::clamp(now_s - last_poll_time_s_, 1.0 / 300.0, 0.25);
    last_poll_time_s_ = now_s;

    if (topic_list_ && topic_stats_)
        update_topic_monitors(now_s);
    if (topic_echo_)
        update_echo_subscription(now_s);

    if (subplot_mgr_)
    {
        if (bag_player_ && bag_player_->is_open())
        {
            if (!workspace_state_.clock.is_bag_mode())
                on_bag_opened(bag_player_->bag_path());

            const double ph = bag_player_->playhead_sec();
            workspace_state_.clock.update_bag_transport(ph,
                                                        bag_player_->is_playing(),
                                                        bag_player_->rate());
            subplot_mgr_->set_now(ph);
            if (topic_echo_)
                topic_echo_->set_bag_playhead(ph);
        }
        else
        {
            if (!subplot_mgr_->has_shared_time_origin())
                subplot_mgr_->set_shared_time_origin(wall_now_s);
            subplot_mgr_->set_now(wall_now_s);
        }
    }

    if (plot_mgr_)
        plot_mgr_->poll();

    poll_bag_series();

    if (subplot_mgr_)
        subplot_mgr_->poll();

    if (bag_player_)
        bag_player_->advance(dt);

    if (node_graph_panel_)
        node_graph_panel_->tick(static_cast<float>(dt));

    if (diag_panel_)
        diag_panel_->poll();

    if (screenshot_export_)
        screenshot_export_->tick(static_cast<float>(dt));

    refresh_scene_displays(static_cast<float>(dt));

    // Advance InputHandler animations (inertial pan, animated zoom, etc.).
    input_handler_.update(static_cast<float>(dt));

    autosave_tick(dt);

    if (session_status_timer_ > 0.0f)
        session_status_timer_ = std::max(0.0f, session_status_timer_ - static_cast<float>(dt));
}

void RosAppShell::draw()
{
#ifdef SPECTRA_USE_IMGUI
    plot_area_focused_   = false;   // set again by draw_plot_area()
    plot_area_on_screen_ = false;   // set again by draw_plot_area()
    plot_pointer_.reset();          // set again by bridge_imgui_to_input_handler()

    if (shutdown_requested())
        return;

    if (scene_viewport_)
        scene_viewport_->invalidate_canvas_rect();

    // Reset per-frame workspace events so panels see a clean state.
    workspace_state_.reset_events();

    #ifdef IMGUI_HAS_DOCK
    // Cache ImGui layout whenever ImGui requests a settings save.
    // This lets capture_session() include layout data without calling
    // SaveIniSettingsToMemory at shutdown (when ImGui may already be torn down).
    if (ImGui::GetIO().WantSaveIniSettings)
    {
        size_t      ini_sz  = 0;
        const char* ini_ptr = ImGui::SaveIniSettingsToMemory(&ini_sz);
        if (ini_ptr && ini_sz > 0)
            cached_imgui_ini_.assign(ini_ptr, ini_sz);
        if (layout_change_tracking_enabled_)
            layout_unsaved_ = true;
        ImGui::GetIO().WantSaveIniSettings = false;
    }

    if (dock_layout_initialized() && !layout_change_tracking_enabled_)
    {
        if (++layout_settle_frames_ >= 3)
            layout_change_tracking_enabled_ = true;
    }
    #endif

    #ifdef IMGUI_HAS_DOCK
    if (!pending_imgui_ini_.empty())
    {
        ImGui::LoadIniSettingsFromMemory(pending_imgui_ini_.c_str(), pending_imgui_ini_.size());
        pending_imgui_ini_.clear();
    }
    #endif

    sync_layout_chrome();
    if (imgui_)
    {
        ImGuiIO& io = ImGui::GetIO();
        imgui_->update_layout(io.DisplaySize.x, io.DisplaySize.y, io.DeltaTime);
    }
    draw_frame();

    const bool plot_visible = panel_visible("ros.plot_area");
    if (plot_area_was_visible_ && !plot_visible)
    {
        // Plots and subscriptions survive hide/show; only the canvas rect resets.
        if (ros_canvas_host_)
            static_cast<RosCanvasHost*>(ros_canvas_host_)->set_plot_canvas_rect({}, false);
    }
    plot_area_was_visible_ = plot_visible;

    if (drag_drop_)
    {
        FieldDragPayload p;
        PlotTarget       t = PlotTarget::CurrentAxes;
        if (drag_drop_->consume_pending_request(p, t) && p.valid())
            handle_plot_request(p, t);
    }

    // Handle "Add to Plot" requests raised from the Plot Area or menu.
    if (workspace_state_.plot_requested && !workspace_state_.selected_topic.empty())
    {
        std::string topic_field = workspace_state_.selected_topic;
        if (!workspace_state_.selected_field.empty())
            topic_field += ':' + workspace_state_.selected_field;
        add_topic_plot(topic_field);
    }

    draw_display_auxiliary_windows();

    draw_ros_shell_popups();

    if (show_record_dialog_ && screenshot_export_)
        screenshot_export_->draw_record_dialog(&show_record_dialog_);

    draw_session_save_dialog();
    draw_session_load_dialog();
    draw_session_merge_dialog();
    if (export_ctl_)
        export_ctl_->draw_dialogs();

    if (session_status_timer_ > 0.0f && !session_status_msg_.empty())
    {
        ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(
            ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12.0f, vp->WorkPos.y + vp->WorkSize.y - 52.0f),
            ImGuiCond_Always,
            ImVec2(1.0f, 1.0f));
        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration |
    #ifdef IMGUI_HAS_DOCK
            ImGuiWindowFlags_NoDocking |
    #endif
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
            | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize;
        if (ImGui::Begin("##ros_session_toast", nullptr, flags))
        {
            const auto& th  = spectra::ui::theme();
            const auto& col = session_status_severity_ == StatusSeverity::Error     ? th.error
                              : session_status_severity_ == StatusSeverity::Warning ? th.warning
                              : session_status_severity_ == StatusSeverity::Success ? th.success
                                                                                    : th.info;
            ImGui::TextColored(theme_to_imvec4(col), "%s", session_status_msg_.c_str());
        }
        ImGui::End();
    }

    if (screenshot_export_ && screenshot_export_->screenshot_toast_active())
    {
        ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(
            ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12.0f, vp->WorkPos.y + vp->WorkSize.y - 12.0f),
            ImGuiCond_Always,
            ImVec2(1.0f, 1.0f));
        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration |
    #ifdef IMGUI_HAS_DOCK
            ImGuiWindowFlags_NoDocking |
    #endif
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
            | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize;
        if (ImGui::Begin("##ros_ss_toast", nullptr, flags))
        {
            const auto& th = spectra::ui::theme();
            ImGui::TextColored(theme_to_imvec4(th.success), "Screenshot saved");
            const auto& p = screenshot_export_->last_screenshot_path();
            if (!p.empty())
            {
                const auto  sep  = p.rfind('/');
                const char* name = (sep != std::string::npos) ? p.c_str() + sep + 1 : p.c_str();
                ImGui::TextDisabled("%s", name);
            }
        }
        ImGui::End();
    }
#endif
}

std::vector<int> target_plots(std::optional<int> selected, int plot_count)
{
    if (selected.has_value() && *selected >= 0 && *selected < plot_count)
        return {*selected};

    std::vector<int> all;
    for (int i = 0; i < plot_count; ++i)
        all.push_back(i);
    return all;
}

double plot_seconds_behind(bool paused, double now_rel_s, double right_edge_s)
{
    if (!paused)
        return 0.0;
    const double behind = now_rel_s - right_edge_s;
    return (std::isfinite(behind) && behind > 0.0) ? behind : 0.0;
}

#ifdef SPECTRA_USE_IMGUI
bool ros_shortcut_allowed(const spectra::Shortcut& shortcut,
                          bool                     text_input_active,
                          bool                     plot_area_focused)
{
    constexpr int KEY_ESCAPE = 256;
    constexpr int KEY_C      = 'C';
    // Ctrl+C copies the plot data, but only from the Plot Area: anywhere else (and in text
    // fields) it keeps its normal copy meaning.
    if (shortcut.mods == spectra::KeyMod::Control && shortcut.key == KEY_C)
        return !text_input_active && plot_area_focused;
    if (shortcut.mods != spectra::KeyMod::None || shortcut.key == KEY_ESCAPE)
        return true;
    return !text_input_active && plot_area_focused;
}

std::vector<RosShortcutRow> ros_shortcut_rows(const spectra::CommandRegistry& registry,
                                              const spectra::ShortcutManager& shortcuts)
{
    std::vector<RosShortcutRow> rows;
    for (const auto& binding : shortcuts.all_bindings())
    {
        if (!binding.command_id.starts_with("ros.") && binding.command_id != "app.command_palette")
            continue;
        const spectra::Command* cmd = registry.find(binding.command_id);
        if (!cmd)
            continue;
        rows.push_back({cmd->category, cmd->label, binding.shortcut.to_string()});
    }
    std::sort(rows.begin(),
              rows.end(),
              [](const RosShortcutRow& a, const RosShortcutRow& b)
              { return a.category != b.category ? a.category < b.category : a.label < b.label; });
    return rows;
}
#endif

void RosAppShell::run_command(const char* id)
{
#ifdef SPECTRA_USE_IMGUI
    if (cmd_registry_)
        cmd_registry_->execute(id);
#else
    (void)id;
#endif
}

#ifdef SPECTRA_USE_IMGUI
void RosAppShell::unregister_commands()
{
    if (shortcut_mgr_)
        shortcut_mgr_->set_key_gate(nullptr);
    if (cmd_registry_)
    {
        std::vector<std::string> ids;
        for (const spectra::Command* cmd : cmd_registry_->all_commands())
        {
            if (cmd->id.starts_with("ros."))
                ids.push_back(cmd->id);
        }
        for (const auto& id : ids)
        {
            if (shortcut_mgr_)
                shortcut_mgr_->unbind_command(id);
            cmd_registry_->unregister_command(id);
        }
    }
    forget_commands();
}

// Keys the ROS shell handles, and what the core table bound to the same key.
// Binding a ROS shortcut replaces the core binding for that key.
//
//   Key           ROS command            Core binding (replaced)
//   R             ros.plot.reset         view.reset
//   A             ros.plot.autofit       view.autofit
//   G             ros.plot.toggle_grid   view.toggle_grid
//   Space         ros.live_pause         anim.toggle_play   (plays / pauses an open bag)
//   Home          ros.plot.resume_all    view.home          (bag start with a bag open)
//   Left / Right  ros.bag.step_back /    view.pan_left /    (1 % of the visible span;
//                 ros.bag.step_forward   view.pan_right      only with a bag open)
//   End           ros.bag.seek_end       view.follow_live   (bag end; only with a bag open)
//   Escape        ros.plot.cancel        app.cancel (still run by ros.plot.cancel)
//   Ctrl+Shift+S  ros.screenshot         file.save_as
//   Ctrl+C        ros.export.copy_tsv    series.copy        (plot data as TSV; Plot Area only)
//   Ctrl+Shift+W  ros.session.save       (none)
//   Ctrl+K        (core command)         app.command_palette (kept)
void RosAppShell::register_commands(spectra::CommandRegistry& registry,
                                    spectra::ShortcutManager& shortcuts)
{
    using spectra::ui::Icon;

    cmd_registry_ = &registry;
    shortcut_mgr_ = &shortcuts;

    // ── Panel toggle commands ──
    auto reg_panel =
        [this, &registry](const char* cmd_id, const char* label, const char* panel_id, Icon icon)
    {
        registry.register_command(
            cmd_id,
            label,
            [this, panel_id]() { set_panel_visible(panel_id, !panel_visible(panel_id)); },
            "",
            "Panels",
            static_cast<uint16_t>(icon));
    };

    reg_panel("ros.panel.topic_list", "Topic Monitor", "ros.topic_list", Icon::List);
    reg_panel("ros.panel.topic_echo", "Topic Echo", "ros.topic_echo", Icon::Command);
    reg_panel("ros.panel.topic_stats", "Topic Statistics", "ros.topic_stats", Icon::ChartLine);
    reg_panel("ros.panel.plot_area", "Plot Area", "ros.plot_area", Icon::ChartLine);
    reg_panel("ros.panel.bag_info", "Bag Info", "ros.bag_info", Icon::Database);
    reg_panel("ros.panel.bag_playback", "Bag Playback", "ros.bag_playback", Icon::Play);
    reg_panel("ros.panel.log_viewer", "Log Viewer", "ros.log_viewer", Icon::FileText);
    reg_panel("ros.panel.diagnostics", "Diagnostics", "ros.diagnostics", Icon::Info);
    reg_panel("ros.panel.displays", "Displays", "ros.displays", Icon::Grid);
    reg_panel("ros.panel.node_graph", "Node Graph", "ros.node_graph", Icon::Layout);
    reg_panel("ros.panel.scene_viewport", "3D Scene", "ros.scene_viewport", Icon::Grid);
    reg_panel("ros.panel.tf_tree", "TF Tree", "ros.tf_tree", Icon::Layout);
    reg_panel("ros.panel.param_editor", "Parameter Editor", "ros.param_editor", Icon::Axes);
    reg_panel("ros.panel.service_caller", "Service Caller", "ros.service_caller", Icon::Command);

    // ── Plot commands ──
    registry.register_command(
        "ros.live_pause",
        "Toggle Pause/Live",
        [this]()
        {
            // With a bag open the key plays and pauses the bag.
            if (bag_player_ && bag_player_->is_open())
            {
                if (bag_player_->is_playing())
                    bag_player_->pause();
                else
                    bag_player_->play();
                return;
            }
            toggle_target_live();
        },
        "Space",
        "Plot");
    registry.register_command(
        "ros.plot.resume_all",
        "Resume All Plots",
        [this]()
        {
            // With a bag open the key goes to the bag start.
            if (bag_player_ && bag_player_->is_open())
            {
                seek_bag(0.0);
                return;
            }
            if (subplot_mgr_)
                subplot_mgr_->resume_all_scroll();
        },
        "Home",
        "Plot");
    registry.register_command(
        "ros.bag.step_back",
        "Bag: Step Back",
        [this]() { step_bag(-1); },
        "Left",
        "Bag");
    registry.register_command(
        "ros.bag.step_forward",
        "Bag: Step Forward",
        [this]() { step_bag(1); },
        "Right",
        "Bag");
    registry.register_command(
        "ros.bag.seek_end",
        "Bag: Go to End",
        [this]()
        {
            if (bag_player_ && bag_player_->is_open())
                seek_bag(bag_player_->duration_sec());
        },
        "End",
        "Bag");
    registry.register_command(
        "ros.plot.autofit",
        "Auto-Fit Y (Selected Plot or All)",
        [this]() { autofit_target(); },
        "A",
        "Plot");
    registry.register_command(
        "ros.plot.reset",
        "Reset Plot Display",
        [this]() { reset_plot_display(); },
        "R",
        "Plot");
    registry.register_command(
        "ros.plot.toggle_grid",
        "Toggle Grid (Selected Plot or All)",
        [this]()
        {
            if (!subplot_mgr_)
                return;
            for (const int s : target_slots())
            {
                auto* se = subplot_mgr_->slot_entry_pub(s);
                if (se && se->axes)
                    se->axes->grid(!se->axes->grid_enabled());
            }
        },
        "G",
        "Plot");
    registry.register_command(
        "ros.plot.clear_active",
        "Clear Plot (Selected Plot or All)",
        [this]() { clear_target_data(); },
        "",
        "Plot");
    registry.register_command(
        "ros.plot.add_subplot",
        "Add Subplot Row",
        [this]()
        {
            if (subplot_mgr_)
                subplot_mgr_->add_row();
        },
        "",
        "Plot");

    registry.register_command(
        "ros.plot.cancel",
        "Cancel Plot Gesture",
        [this]()
        {
            clear_plot_selection();
            input_handler_.on_key(256 /* KEY_ESCAPE */, 1 /* ACTION_PRESS */, 0);
            run_command("app.cancel");   // palette / window state
        },
        "Escape",
        "Plot");

    // ── Bag commands ──
    registry.register_command(
        "ros.bag.open",
        "Open Bag...",
        [this]() { open_bag_with_dialog(false); },
        "",
        "Bag");
    registry.register_command("ros.bag.close", "Close Bag", [this]() { close_bag(); }, "", "Bag");

    // ── Session commands ──
    registry.register_command(
        "ros.session.save",
        "Save Session",
        [this]() { show_session_save_dialog_ = true; },
        "Ctrl+Shift+W",
        "Session");
    registry.register_command(
        "ros.session.load",
        "Load Session",
        [this]() { show_session_load_dialog_ = true; },
        "",
        "Session");
    registry.register_command(
        "ros.session.merge",
        "Merge Session",
        [this]() { show_session_merge_dialog_ = true; },
        "",
        "Session");

    // ── ROS action commands ──
    registry.register_command(
        "ros.echo",
        "Echo Selected Topic",
        [this]()
        {
            const auto& topic = workspace_state_.selected_topic;
            if (topic.empty())
                return;
            if (topic_echo_)
            {
                topic_echo_->set_manually_pinned(false);
                topic_echo_->set_topic(topic, workspace_state_.selected_type);
            }
            set_panel_visible("ros.topic_echo", true);
        },
        "",
        "ROS",
        static_cast<uint16_t>(Icon::Command));
    registry.register_command(
        "ros.refresh_graph",
        "Refresh Topic Graph",
        [this]()
        {
            if (discovery_)
                discovery_->refresh();
        },
        "",
        "ROS",
        static_cast<uint16_t>(Icon::Refresh));
    registry.register_command(
        "ros.time_window",
        "Cycle Time Window",
        [this]()
        {
            if (!subplot_mgr_)
                return;
            static const double kPresets[] = {5.0, 10.0, 30.0, 60.0, 300.0, 600.0};
            const double        cur        = subplot_mgr_->time_window();
            double              next       = kPresets[0];
            for (double p : kPresets)
            {
                if (cur < p - 0.5)
                {
                    next = p;
                    break;
                }
            }
            subplot_mgr_->set_time_window(next);
            if (plot_mgr_)
                plot_mgr_->set_time_window(next);
        },
        "",
        "Plot",
        static_cast<uint16_t>(Icon::Clock));

    // ── Screenshot ──
    registry.register_command(
        "ros.screenshot",
        "Screenshot",
        [this]()
        {
            if (!screenshot_export_)
                return;
            const std::string path = RosScreenshotExport::make_screenshot_path("", "spectra_ros");
            screenshot_export_->take_screenshot(path);
        },
        "Ctrl+Shift+S",
        "Tools");

    // ── Export (CSV, TSV) and bag recording ──
    if (export_ctl_)
        export_ctl_->register_commands(registry);

    // ── App commands ──
    registry.register_command(
        "ros.app.about",
        "About Spectra ROS",
        [this]() { open_about_popup_ = true; },
        "",
        "App");
    registry.register_command(
        "ros.app.shortcuts",
        "Keyboard Shortcuts",
        [this]() { open_shortcuts_popup_ = true; },
        "",
        "App");

    // ── Layout presets ──
    registry.register_command(
        "ros.layout.default",
        "Layout: Default",
        [this]() { apply_layout_preset(LayoutPreset::Default); },
        "",
        "Layout");
    registry.register_command(
        "ros.layout.debug",
        "Layout: Debug",
        [this]() { apply_layout_preset(LayoutPreset::Debug); },
        "",
        "Layout");
    registry.register_command(
        "ros.layout.monitor",
        "Layout: Monitor",
        [this]() { apply_layout_preset(LayoutPreset::Monitor); },
        "",
        "Layout");
    registry.register_command(
        "ros.layout.bag_review",
        "Layout: Bag Review",
        [this]() { apply_layout_preset(LayoutPreset::BagReview); },
        "",
        "Layout");
    registry.register_command(
        "ros.layout.rviz",
        "Layout: RViz",
        [this]() { apply_layout_preset(LayoutPreset::RViz); },
        "",
        "Layout");
    registry.register_command(
        "ros.layout.rviz_plot",
        "Layout: RViz + Plot",
        [this]() { apply_layout_preset(LayoutPreset::RVizPlot); },
        "",
        "Layout");

    // ── Quick-plot templates ──
    registry.register_command(
        "ros.template.compare_fields",
        "Template: Compare Fields",
        [this]()
        {
            const auto& topic = workspace_state_.selected_topic;
            if (topic.empty())
                return;
            std::string type_name = detect_topic_type(topic);
            if (type_name.empty() || !intr_)
                return;
            auto schema = intr_->introspect(type_name);
            if (!schema)
                return;
            const auto paths = schema->numeric_paths();
            if (paths.empty())
                return;
            int slot = -1;
            for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
                if (!subplot_mgr_->has_plot(s))
                {
                    slot = s;
                    break;
                }
            if (slot < 0)
                slot = subplot_mgr_->add_row();
            for (const auto& p : paths)
                subplot_mgr_->add_plot(slot, topic, p, type_name);
            set_panel_visible("ros.plot_area", true);
        },
        "",
        "Templates");
    registry.register_command(
        "ros.template.multi_axis",
        "Template: Multi-Axis",
        [this]()
        {
            const auto& topic = workspace_state_.selected_topic;
            if (topic.empty())
                return;
            std::string type_name = detect_topic_type(topic);
            if (type_name.empty() || !intr_)
                return;
            auto schema = intr_->introspect(type_name);
            if (!schema)
                return;
            const auto paths = schema->numeric_paths();
            if (paths.empty())
                return;
            const size_t max_fields = std::min(paths.size(), size_t(3));
            for (size_t i = 0; i < max_fields; ++i)
            {
                int slot = -1;
                for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
                    if (!subplot_mgr_->has_plot(s))
                    {
                        slot = s;
                        break;
                    }
                if (slot < 0)
                    slot = subplot_mgr_->add_row();
                subplot_mgr_->add_plot(slot, topic, paths[i], type_name);
            }
            set_panel_visible("ros.plot_area", true);
        },
        "",
        "Templates");
    registry.register_command(
        "ros.template.diagnostics",
        "Template: Diagnostics View",
        [this]()
        {
            set_panel_visible("ros.diagnostics", true);
            set_panel_visible("ros.topic_stats", true);
            set_panel_visible("ros.plot_area", true);
        },
        "",
        "Templates");
    registry.register_command(
        "ros.template.rate_monitor",
        "Template: Topic Rate Monitor",
        [this]()
        {
            const auto& topic = workspace_state_.selected_topic;
            if (!topic.empty())
                add_topic_plot(topic);
            set_panel_visible("ros.topic_stats", true);
            set_panel_visible("ros.plot_area", true);
        },
        "",
        "Templates");

    // ── Shortcuts: each ros.* command's declared shortcut ──
    for (const spectra::Command* cmd : registry.all_commands())
    {
        if (cmd->id.starts_with("ros.") && !cmd->shortcut.empty())
            shortcuts.bind(spectra::Shortcut::from_string(cmd->shortcut), cmd->id);
    }
    shortcuts.set_key_gate(
        [this](const spectra::Shortcut& shortcut, const std::string& command_id)
        {
            if (!command_id.starts_with("ros."))
                return true;
            const bool typing = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
            return ros_shortcut_allowed(shortcut, typing, plot_area_focused_);
        });
}
#endif

void RosAppShell::draw_topic_list(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (topic_list_)
        topic_list_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_topic_echo(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (topic_echo_)
        topic_echo_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_topic_stats(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (topic_stats_)
    {
        const int slot =
            workspace_state_.active_subplot_idx >= 1 ? workspace_state_.active_subplot_idx : 1;
        topic_stats_->draw(p_open, slot);
    }
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_plot_area(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    // Transparent background so the Vulkan-rendered figure canvas shows through.
    ImGui::SetNextWindowBgAlpha(0.0f);
    // Enforce a minimum window size so toolbar buttons are always visible.
    ImGui::SetNextWindowSizeConstraints(ImVec2(kPlotAreaMinWindowWidth, kPlotAreaMinWindowHeight),
                                        ImVec2(FLT_MAX, FLT_MAX));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground;

    const RosPlotDropTargetContext drop_ctx{
        .drag_drop             = drag_drop_.get(),
        .subplot_mgr           = subplot_mgr_.get(),
        .default_numeric_field = [this](const std::string& topic, const std::string& type)
        { return default_numeric_field(topic, type); },
        .notify_rejected = [this](int slot) { notify_plot_rejected(slot); },
    };

    const bool plot_area_open = ImGui::Begin("Plot Area", p_open, flags);
    plot_area_on_screen_      = plot_figure_should_draw(true, plot_area_open);
    plot_area_focused_ =
        plot_area_open && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (plot_area_open)
    {
        float canvas_top    = ImGui::GetCursorScreenPos().y;
        float canvas_bottom = canvas_top;

        if (subplot_mgr_ && !plot_theme_applied_)
        {
            subplot_mgr_->apply_plot_theme();
            plot_theme_applied_ = true;
        }

        if (subplot_mgr_)
        {
            // Synchronize toolbar state with the active subplot view.
            PlotToolbarState tb_state;
            tb_state.time_window_s   = static_cast<float>(subplot_mgr_->time_window());
            tb_state.pruning_enabled = subplot_mgr_->pruning_enabled();
            tb_state.prune_buffer_s  = static_cast<float>(subplot_mgr_->prune_buffer());
            tb_state.x_links_enabled = subplot_mgr_->x_links_enabled();
            // The buttons act on the selected plot, or on all plots when none is.
            prune_plot_selection();
            tb_state.active_slot  = selected_slot();
            tb_state.target_label = target_label();
            tb_state.bag_mode     = subplot_mgr_->bag_mode();
            if (export_ctl_)
            {
                // Recording is live-only; a running recording keeps its button in a bag.
                const RecordStatus rs = export_ctl_->record_status();
                tb_state.recording    = rs.recording;
                tb_state.record_available =
                    rs.recording
                    || (RosExportController::recording_supported() && !tb_state.bag_mode);
                tb_state.record_dropped = rs.dropped > 0;
                tb_state.record_text    = export_ctl_->record_chip_text();
            }

            {
                const int active_slot = tb_state.active_slot;
                if (active_slot >= 1)
                {
                    const auto* se = subplot_mgr_->slot_entry_pub(active_slot);
                    if (se && se->axes)
                    {
                        auto xl     = se->axes->x_limits();
                        auto actual = static_cast<float>(xl.max - xl.min);
                        if (actual > 0.5f && actual < 86400.0f)
                            tb_state.time_window_s = actual;
                    }
                }
                tb_state.live = true;
                for (const int s : target_slots())
                {
                    if (slot_scrollable(s) && subplot_mgr_->is_scroll_paused(s))
                    {
                        tb_state.live = false;
                        break;
                    }
                }
            }

            PlotToolbarActions tb_actions;
            tb_actions.set_time_window = [this](float tw)
            {
                const auto new_tw = static_cast<double>(tw);
                subplot_mgr_->set_time_window(new_tw);
                if (plot_mgr_)
                    plot_mgr_->set_time_window(new_tw);
                for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
                {
                    if (!subplot_mgr_->is_scroll_paused(s))
                        continue;
                    auto* se = subplot_mgr_->slot_entry_pub(s);
                    if (!se || !se->axes)
                        continue;
                    auto   xl  = se->axes->x_limits();
                    double mid = (xl.min + xl.max) * 0.5;
                    se->axes->xlim(mid - new_tw * 0.5, mid + new_tw * 0.5);
                }
            };
            tb_actions.set_live               = [this](bool live) { set_target_live(live); };
            tb_actions.autofit                = [this]() { autofit_target(); };
            tb_actions.clear_plot             = [this]() { clear_target_data(); };
            tb_actions.add_subplot            = [this]() { subplot_mgr_->add_row(); };
            tb_actions.open_expression_editor = [this]()
            {
                if (expression_editor_)
                    expression_editor_->set_target(ExpressionEditor::TARGET_ACTIVE);
                set_panel_visible("ros.expression_editor", true);
            };
            tb_actions.remove_subplot = [this]()
            {
                if (subplot_mgr_)
                    subplot_mgr_->remove_last_row();
            };
            tb_actions.set_x_links = [this](bool enabled)
            { subplot_mgr_->set_x_links_enabled(enabled); };
            tb_actions.export_screenshot = [this]()
            {
                if (!screenshot_export_)
                    return;
                const std::string path =
                    RosScreenshotExport::make_screenshot_path("", "spectra_ros");
                screenshot_export_->take_screenshot(path);
            };
            tb_actions.export_video   = [this]() { show_record_dialog_ = true; };
            tb_actions.export_csv     = [this]() { run_command("ros.export.csv"); };
            tb_actions.export_csv_all = [this]() { run_command("ros.export.csv_all"); };
            tb_actions.copy_tsv       = [this]() { run_command("ros.export.copy_tsv"); };
            tb_actions.toggle_record  = [this]() { run_command("ros.record.toggle"); };
            tb_actions.set_pruning    = [this](bool enabled)
            {
                subplot_mgr_->set_pruning_enabled(enabled);
                if (plot_mgr_)
                    plot_mgr_->set_pruning_enabled(enabled);
            };
            tb_actions.set_prune_buffer = [this](float seconds)
            {
                subplot_mgr_->set_prune_buffer(static_cast<double>(seconds));
                if (plot_mgr_)
                    plot_mgr_->set_prune_buffer(static_cast<double>(seconds));
            };

            draw_plot_toolbar(tb_state, tb_actions);
        }

        canvas_top = ImGui::GetCursorScreenPos().y;

        // Per-subplot controls and targeted drop zones.
        if (subplot_mgr_)
        {
            const int total_slots = subplot_mgr_->capacity();
            // A slot never shrinks below its header plus a minimum plot; past that the panel
            // scrolls instead of squeezing the plots.
            const float min_slot_height =
                plot_slot_min_height(plot_header_target_h_, kPlotAreaMinViewportHeight);
            std::vector<float> slot_top_y(static_cast<size_t>(std::max(0, total_slots)), 0.0f);
            float              header_natural_max = 0.0f;
            const float        avail_h            = ImGui::GetContentRegionAvail().y;
            const bool         multi_slot         = total_slots > 1;
            const float        reserved_bottom =
                multi_slot ? kPlotAreaGlobalDropHeight + ImGui::GetStyle().ItemSpacing.y : 0.0f;
            const float usable_h = std::max(0.0f, avail_h - reserved_bottom);
            const float slot_h =
                (total_slots > 0)
                    ? std::max(min_slot_height, usable_h / static_cast<float>(total_slots))
                    : usable_h;

            for (int s = 1; s <= total_slots; ++s)
            {
                ImGui::PushID(s);
                const float slot_start_y               = ImGui::GetCursorPosY();
                slot_top_y[static_cast<size_t>(s - 1)] = ImGui::GetCursorScreenPos().y;

                const bool has      = subplot_mgr_->has_plot(s);
                const int  n_series = subplot_mgr_->slot_series_count(s);

                const bool show_slot_header = multi_slot || has;
                if (show_slot_header)
                    ImGui::BeginGroup();

                const std::string ylim_popup_id  = std::format("ylim_{}", s);
                const std::string style_popup_id = std::format("style_{}", s);
                const std::string slot_tools_id  = std::format("slot_tools_{}", s);

                if (has && show_slot_header)
                {
                    const auto& th       = spectra::ui::theme();
                    const bool  selected = (selected_slot() == s);
                    ImGui::TextColored(
                        selected ? theme_to_imvec4(th.success) : theme_to_imvec4(th.accent),
                        "Plot %d",
                        s);
                    if (n_series > 0)
                    {
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%d)", n_series);
                    }
                    ImGui::SameLine(0.0f, 8.0f);
                    if (ImGui::SmallButton("...##slot_tools"))
                        ImGui::OpenPopup(slot_tools_id.c_str());

                    const double stamp_skew_s = subplot_mgr_->slot_stamp_skew_s(s);
                    if (stamp_skew_s != 0.0)
                    {
                        ImGui::SameLine(0.0f, 8.0f);
                        ImGui::TextColored(theme_to_imvec4(th.warning),
                                           "stamp skew %.1f s",
                                           stamp_skew_s);
                    }

                    if (ImGui::BeginPopup(slot_tools_id.c_str()))
                    {
                        remember_active_subplot(s);
                        if (subplot_mgr_->is_scroll_paused(s))
                        {
                            if (ImGui::MenuItem("Resume Live Scroll"))
                                subplot_mgr_->resume_scroll(s);
                        }
                        else if (ImGui::MenuItem("Pause Scroll"))
                        {
                            subplot_mgr_->pause_scroll(s);
                        }

                        // Which clock places this plot's samples on the X axis.
                        {
                            static constexpr std::array<TimeSource, 3> kTimeSources = {
                                TimeSource::Receive,
                                TimeSource::HeaderStamp,
                                TimeSource::Auto};
                            static constexpr std::array<const char*, 3> kTimeSourceLabels = {
                                "Receive time",
                                "Header stamp",
                                "Auto (stamp if near clock)"};

                            const TimeSource current_source = subplot_mgr_->slot_time_source(s);
                            ImGui::SetNextItemWidth(190.0f);
                            if (ImGui::BeginCombo(
                                    "Time source",
                                    kTimeSourceLabels[static_cast<size_t>(current_source)]))
                            {
                                for (size_t ti = 0; ti < kTimeSources.size(); ++ti)
                                {
                                    if (ImGui::Selectable(kTimeSourceLabels[ti],
                                                          kTimeSources[ti] == current_source))
                                    {
                                        subplot_mgr_->set_slot_time_source(s, kTimeSources[ti]);
                                    }
                                }
                                ImGui::EndCombo();
                            }
                        }
                        if (ImGui::MenuItem("Auto-Fit Y"))
                            restore_plot_autofit(s);
                        if (ImGui::MenuItem("Y Limits..."))
                            ImGui::OpenPopup(ylim_popup_id.c_str());
                        if (ImGui::MenuItem("Style..."))
                            ImGui::OpenPopup(style_popup_id.c_str());
                        if (ImGui::MenuItem("Clear Plot"))
                            subplot_mgr_->clear_slot_data(s);
                        if (subplot_mgr_->capacity() > 1 && ImGui::MenuItem("Remove Last Row"))
                            subplot_mgr_->remove_last_row();

                        if (ImGui::BeginPopup(ylim_popup_id.c_str()))
                        {
                            ImGui::TextDisabled("Y-Axis Limits for Plot %d", s);
                            ImGui::Separator();

                            auto* slot_entry = subplot_mgr_->slot_entry_pub(s);
                            if (slot_entry && slot_entry->axes)
                            {
                                auto yl     = slot_entry->axes->y_limits();
                                auto ymin_f = static_cast<float>(yl.min);
                                auto ymax_f = static_cast<float>(yl.max);

                                ImGui::SetNextItemWidth(120.0f);
                                ImGui::DragFloat("Y Min", &ymin_f, 0.01f);
                                ImGui::SetNextItemWidth(120.0f);
                                ImGui::DragFloat("Y Max", &ymax_f, 0.01f);

                                if (ymin_f < ymax_f)
                                {
                                    subplot_mgr_->set_slot_ylim(s,
                                                                static_cast<double>(ymin_f),
                                                                static_cast<double>(ymax_f));
                                }

                                ImGui::Separator();
                                if (ImGui::Button("Reset to Auto"))
                                {
                                    subplot_mgr_->auto_fit_slot_y(s);
                                    ImGui::CloseCurrentPopup();
                                }
                            }
                            ImGui::EndPopup();
                        }

                        if (ImGui::BeginPopup(style_popup_id.c_str()))
                        {
                            auto* slot_entry = subplot_mgr_->slot_entry_pub(s);
                            if (slot_entry && slot_entry->axes)
                            {
                                auto* axes = slot_entry->axes;

                                auto show_axis_config_error = [&](const std::string& error) {
                                    set_status("Plot update failed: " + error,
                                               4.0f,
                                               StatusSeverity::Error);
                                };

                                const auto  numeric_fields = subplot_mgr_->slot_numeric_fields(s);
                                std::string custom_axes_unavailable;
                                const bool  supports_custom_axes =
                                    subplot_mgr_->slot_supports_custom_axes(
                                        s,
                                        &custom_axes_unavailable);

                                char title_buf[128];
                                std::strncpy(title_buf,
                                             axes->title().c_str(),
                                             sizeof(title_buf) - 1);
                                title_buf[sizeof(title_buf) - 1] = '\0';
                                if (ImGui::InputText("Title", title_buf, sizeof(title_buf)))
                                    axes->title(title_buf);

                                char xlabel_buf[128];
                                std::strncpy(xlabel_buf,
                                             axes->xlabel().c_str(),
                                             sizeof(xlabel_buf) - 1);
                                xlabel_buf[sizeof(xlabel_buf) - 1] = '\0';
                                if (ImGui::InputText("X Label", xlabel_buf, sizeof(xlabel_buf)))
                                    axes->xlabel(xlabel_buf);

                                char ylabel_buf[128];
                                std::strncpy(ylabel_buf,
                                             axes->ylabel().c_str(),
                                             sizeof(ylabel_buf) - 1);
                                ylabel_buf[sizeof(ylabel_buf) - 1] = '\0';
                                if (ImGui::InputText("Y Label", ylabel_buf, sizeof(ylabel_buf)))
                                    axes->ylabel(ylabel_buf);

                                bool show_grid = axes->grid_enabled();
                                if (ImGui::Checkbox("Show Grid", &show_grid))
                                    axes->grid(show_grid);

                                bool show_border = axes->border_enabled();
                                if (ImGui::Checkbox("Show Border", &show_border))
                                    axes->show_border(show_border);

                                bool live_auto_y = !slot_entry->manual_ylim.has_value();
                                if (ImGui::Checkbox("Live Auto-Fit Y", &live_auto_y))
                                {
                                    if (live_auto_y)
                                    {
                                        subplot_mgr_->auto_fit_slot_y(s);
                                    }
                                    else
                                    {
                                        auto yl = axes->y_limits();
                                        subplot_mgr_->set_slot_ylim(s, yl.min, yl.max);
                                    }
                                }

                                ImGui::Separator();

                                const char* axis_mode_preview =
                                    (slot_entry->axis_mode == AxisMode::CustomAxes) ? "Custom Axes"
                                                                                    : "Time Series";
                                if (ImGui::BeginCombo("Axis Mode", axis_mode_preview))
                                {
                                    const std::string current_y = slot_entry->y_field_path.empty()
                                                                      ? slot_entry->field_path
                                                                      : slot_entry->y_field_path;
                                    const std::string current_x =
                                        (slot_entry->axis_mode == AxisMode::CustomAxes
                                         && !slot_entry->x_field_path.empty())
                                            ? slot_entry->x_field_path
                                            : std::string(AXIS_SOURCE_TIME);

                                    if (ImGui::Selectable(
                                            "Time Series",
                                            slot_entry->axis_mode == AxisMode::TimeSeries))
                                    {
                                        std::string error;
                                        if (!subplot_mgr_->configure_slot_axes(s,
                                                                               AxisMode::TimeSeries,
                                                                               AXIS_SOURCE_TIME,
                                                                               current_y,
                                                                               &error))
                                        {
                                            show_axis_config_error(error);
                                        }
                                    }

                                    if (!supports_custom_axes)
                                        ImGui::BeginDisabled();
                                    if (ImGui::Selectable(
                                            "Custom Axes",
                                            slot_entry->axis_mode == AxisMode::CustomAxes))
                                    {
                                        std::string error;
                                        if (!subplot_mgr_->configure_slot_axes(s,
                                                                               AxisMode::CustomAxes,
                                                                               current_x,
                                                                               current_y,
                                                                               &error))
                                        {
                                            show_axis_config_error(error);
                                        }
                                    }
                                    if (!supports_custom_axes)
                                        ImGui::EndDisabled();

                                    ImGui::EndCombo();
                                }

                                if (slot_entry->axis_mode == AxisMode::CustomAxes)
                                {
                                    std::vector<std::string> x_sources;
                                    x_sources.reserve(numeric_fields.size() + 1);
                                    x_sources.emplace_back(AXIS_SOURCE_TIME);
                                    x_sources.insert(x_sources.end(),
                                                     numeric_fields.begin(),
                                                     numeric_fields.end());

                                    const std::string current_x =
                                        slot_entry->x_field_path.empty()
                                            ? std::string(AXIS_SOURCE_TIME)
                                            : slot_entry->x_field_path;
                                    const std::string current_y = slot_entry->y_field_path.empty()
                                                                      ? slot_entry->field_path
                                                                      : slot_entry->y_field_path;

                                    const char* x_preview = (current_x == AXIS_SOURCE_TIME)
                                                                ? "time (s)"
                                                                : current_x.c_str();
                                    if (ImGui::BeginCombo("X Source", x_preview))
                                    {
                                        for (const auto& option : x_sources)
                                        {
                                            const bool  selected = (option == current_x);
                                            const char* label    = (option == AXIS_SOURCE_TIME)
                                                                       ? "time (s)"
                                                                       : option.c_str();
                                            if (ImGui::Selectable(label, selected))
                                            {
                                                std::string error;
                                                if (!subplot_mgr_->configure_slot_axes(
                                                        s,
                                                        AxisMode::CustomAxes,
                                                        option,
                                                        current_y,
                                                        &error))
                                                {
                                                    show_axis_config_error(error);
                                                }
                                            }
                                        }
                                        ImGui::EndCombo();
                                    }

                                    const char* y_preview =
                                        current_y.empty() ? "<select field>" : current_y.c_str();
                                    if (ImGui::BeginCombo("Y Source", y_preview))
                                    {
                                        for (const auto& option : numeric_fields)
                                        {
                                            const bool selected = (option == current_y);
                                            if (ImGui::Selectable(option.c_str(), selected))
                                            {
                                                std::string error;
                                                if (!subplot_mgr_->configure_slot_axes(
                                                        s,
                                                        AxisMode::CustomAxes,
                                                        current_x,
                                                        option,
                                                        &error))
                                                {
                                                    show_axis_config_error(error);
                                                }
                                            }
                                        }
                                        ImGui::EndCombo();
                                    }
                                }
                                else if (!supports_custom_axes && !custom_axes_unavailable.empty())
                                {
                                    ImGui::TextDisabled("%s", custom_axes_unavailable.c_str());
                                }
                            }
                            ImGui::EndPopup();
                        }

                        ImGui::EndPopup();
                    }
                }
                else if (show_slot_header)
                {
                    ImGui::TextDisabled("Plot %d", s);
                }

                if (show_slot_header)
                    ImGui::EndGroup();

                // Right-click context menu on subplot slot.
                if (has && ImGui::BeginPopupContextItem("##slot_ctx"))
                {
                    if (ImGui::MenuItem("Auto-Fit Y"))
                        subplot_mgr_->auto_fit_slot_y(s);
                    if (ImGui::MenuItem("Reset Display"))
                        reset_plot_display(s);
                    if (ImGui::MenuItem(subplot_mgr_->is_scroll_paused(s) ? "Resume Scroll"
                                                                          : "Pause Scroll"))
                    {
                        if (subplot_mgr_->is_scroll_paused(s))
                            subplot_mgr_->resume_scroll(s);
                        else
                            subplot_mgr_->pause_scroll(s);
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Clear Plot Data"))
                        subplot_mgr_->clear_slot_data(s);
                    if (ImGui::MenuItem("Remove All Series"))
                        subplot_mgr_->remove_plot(s);
                    ImGui::Separator();
                    if (ImGui::MenuItem("Copy Topic Names"))
                    {
                        std::string topics;
                        for (int i = 0; i < n_series; ++i)
                        {
                            const SeriesEntry* se = subplot_mgr_->slot_series(s, i);
                            if (se)
                            {
                                if (!topics.empty())
                                    topics += ", ";
                                topics += se->topic;
                            }
                        }
                        ImGui::SetClipboardText(topics.c_str());
                    }
                    ImGui::EndPopup();
                }

                // Per-subplot in-plot legend: color swatch, field, value, min/max,
                // visibility toggle, remove button.
                if (has && n_series > 0)
                    draw_subplot_legend(s);

                // Every header takes the height of the tallest one, so the axes of all plots
                // start the same distance below their header (the figure reserves that space).
                header_natural_max =
                    std::max(header_natural_max, ImGui::GetCursorPosY() - slot_start_y);
                if (drag_drop_
                    && plot_header_padding(ImGui::GetCursorPosY() - slot_start_y,
                                           plot_header_target_h_)
                           > 0.0f)
                {
                    // The drop zone below is the next item, so the window grows to it.
                    ImGui::SetCursorPosY(slot_start_y + plot_header_target_h_);
                }

                // Drop zone — fills remaining slot height so subplots
                // expand to use all available vertical space.
                {
                    const float used_h    = ImGui::GetCursorPosY() - slot_start_y;
                    const float remaining = std::max(8.0f, slot_h - used_h);
                    const float drop_w    = std::max(1.0f, ImGui::GetContentRegionAvail().x);
                    const bool  dragging  = drag_drop_ && drag_drop_->is_dragging();

                    // Fields that were asked for and are still on their way: show that, not
                    // the "pick fields" / "drop here" hints.
                    const bool          loader_busy = bag_loader_ && bag_loader_->busy();
                    const PlotEmptyKind empty_kind =
                        plot_empty_kind(bag_player_ && bag_player_->is_open(),
                                        active_plot_count() > 0,
                                        loader_busy,
                                        pending_plot_requests_.size());
                    const double load_fraction = loader_busy ? bag_loader_->progress() : -1.0;
                    if (!has && total_slots == 1 && !dragging
                        && empty_kind == PlotEmptyKind::Loading)
                    {
                        std::vector<std::string> topics;
                        for (const auto& p : pending_plot_requests_)
                            topics.push_back(p.topic);
                        ImGui::BeginChild("##plot_empty_state",
                                          ImVec2(drop_w, remaining),
                                          ImGuiChildFlags_None,
                                          ImGuiWindowFlags_NoBackground);
                        const ImVec2 wp = ImGui::GetWindowPos();
                        const ImVec2 ws = ImGui::GetWindowSize();
                        draw_centered_loading(ImGui::GetWindowDrawList(),
                                              wp,
                                              ImVec2(wp.x + ws.x, wp.y + ws.y),
                                              plot_loading_text(topics, load_fraction),
                                              load_fraction);
                        ImGui::EndChild();
                    }
                    else if (!has && total_slots == 1 && !dragging)
                    {
                        ImGui::BeginChild("##plot_empty_state",
                                          ImVec2(drop_w, remaining),
                                          ImGuiChildFlags_None,
                                          ImGuiWindowFlags_NoBackground);
                        ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, remaining * 0.18f)));
                        const bool bag_prompt = empty_kind == PlotEmptyKind::PickFields;
                        const spectra::ui::widgets::EmptyStateAction actions[] = {
                            {.label   = bag_prompt ? "Browse bag topics" : "Browse topics",
                             .id      = "browse",
                             .primary = true},
                            {.label = "Load session", .id = "load", .primary = false},
                        };
                        const int action = spectra::ui::widgets::empty_state(
                            spectra::ui::Icon::ChartLine,
                            bag_prompt ? "Pick fields to plot" : "Drop numeric ROS fields here",
                            bag_prompt ? "Double-click a topic in Bag Info, or drag a numeric "
                                         "field, to plot it from the bag."
                                       : "Select a topic, drag a numeric field, or load a saved "
                                         "ROS plotting session.",
                            actions);
                        draw_pending_plot_notes();
                        if (action == 0)
                        {
                            if (bag_prompt)
                            {
                                set_panel_visible("ros.bag_info", true);
                            }
                            else
                            {
                                set_panel_visible("ros.topic_list", true);
                                if (topic_list_)
                                    topic_list_->focus_search();
                            }
                        }
                        else if (action == 1)
                        {
                            show_session_load_dialog_ = true;
                        }

                        // Recent topics quick-plot row.
                        if (!recent_topics_.empty())
                        {
                            ImGui::Spacing();
                            ImGui::TextDisabled("Recent topics");
                            for (size_t i = 0; i < recent_topics_.size() && i < 4; ++i)
                            {
                                if (i > 0)
                                    ImGui::SameLine(0.0f, 4.0f);
                                if (ImGui::SmallButton(recent_topics_[i].c_str()))
                                    add_topic_plot(recent_topics_[i]);
                            }
                        }
                        ImGui::EndChild();
                    }
                    else
                    {
                        const ImVec2 zone_min = ImGui::GetCursorScreenPos();
                        draw_subplot_slot_drop_target(drop_ctx, s, drop_w, remaining);

                        // A plot whose bag fields are still loading says so, in its middle.
                        bool no_data_yet = has && loader_busy;
                        for (int i = 0; no_data_yet && i < n_series; ++i)
                        {
                            const SeriesEntry* entry = subplot_mgr_->slot_series(s, i);
                            if (entry && entry->series && !entry->series->y_data().empty())
                                no_data_yet = false;
                        }
                        if (no_data_yet)
                        {
                            const float top = zone_min.y + kPlotMinTopMargin;
                            draw_centered_loading(
                                ImGui::GetWindowDrawList(),
                                ImVec2(zone_min.x, top),
                                ImVec2(
                                    zone_min.x + drop_w,
                                    std::max(top + 1.0f, zone_min.y + remaining - kPlotAxisLabelH)),
                                plot_loading_text({}, load_fraction),
                                load_fraction);
                        }
                    }
                }

                if (s < total_slots)
                    ImGui::Separator();

                ImGui::PopID();
            }

            // Make the figure's grid rows the slots just drawn: each row is one slot tall and
            // starts its axes below the slot header, so headers never sit on the plots and all
            // plots share one size.  Headers take the tallest one's height from the next frame.
            plot_header_target_h_ = header_natural_max;
            auto& fig             = subplot_mgr_->figure();
            if (fig.grid_cols() == 1 && total_slots >= 1)
            {
                PlotGridInputs in;
                in.rows     = total_slots;
                in.canvas_h = ImGui::GetCursorScreenPos().y - canvas_top;
                in.pitch    = total_slots > 1 ? slot_top_y[1] - slot_top_y[0] : in.canvas_h;
                in.header_h = plot_header_target_h_;
                in.scale    = std::max(0.5f, ImGui::GetStyle().FontScaleMain);
                // The figure is laid out below the (hidden) figure tab strip of its pane.
                in.canvas_inset_top    = spectra::SplitPane::PANE_TAB_HEIGHT;
                const PlotGridStyle gs = plot_grid_style(in);

                auto& style              = fig.style();
                style.constrained_layout = false;
                style.margin_top         = gs.margin_top;
                style.margin_bottom      = gs.margin_bottom;
                style.subplot_vgap       = gs.vgap;
                style.min_subplot_height = 0.0f;
            }
        }

        canvas_bottom = ImGui::GetCursorScreenPos().y;

        if (subplot_mgr_ && subplot_mgr_->capacity() > 1)
        {
            ImGui::Separator();
            const float drop_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            draw_global_plot_drop_target(drop_ctx, drop_w, kPlotAreaGlobalDropHeight);
            draw_pending_plot_notes();
        }

        plot_canvas_top_    = canvas_top;
        plot_canvas_bottom_ = canvas_bottom;
        draw_plot_selection_overlay();
        draw_bag_playhead();

        // Forward mouse/scroll events to the core InputHandler which provides
        // animated zoom, inertial pan, box zoom, undo, axis linking, and more.
        bridge_imgui_to_input_handler();

        // Canvas override for Vulkan rendering (same frame + cached for RosCanvasHost).
        if (ros_canvas_host_)
        {
            const ImVec2 wpos        = ImGui::GetWindowPos();
            const ImVec2 content_min = ImGui::GetWindowContentRegionMin();
            const ImVec2 content_max = ImGui::GetWindowContentRegionMax();
            const float  canvas_x    = wpos.x + content_min.x;
            const float  canvas_w    = std::max(0.0f, content_max.x - content_min.x);
            const float  plot_top    = canvas_top;
            const float  plot_bottom = std::max(canvas_top, canvas_bottom);
            const float  canvas_h    = plot_bottom - plot_top;
            if (canvas_w > 0.0f && canvas_h > 0.0f)
            {
                const spectra::Rect rect{canvas_x, plot_top, canvas_w, canvas_h};
                static_cast<RosCanvasHost*>(ros_canvas_host_)->set_plot_canvas_rect(rect, true);
                if (layout_manager_)
                    layout_manager_->set_canvas_override(rect);

                const auto& th = spectra::ui::theme();
                spectra::ui::glass_draw::draw_vision_canvas_frame(
                    ImGui::GetWindowDrawList(),
                    ImVec2(canvas_x, plot_top),
                    ImVec2(canvas_x + canvas_w, plot_bottom),
                    16.0f,
                    th,
                    0.45f,
                    0.65f);
            }
            else
            {
                static_cast<RosCanvasHost*>(ros_canvas_host_)->set_plot_canvas_rect({}, false);
                if (layout_manager_)
                    layout_manager_->clear_canvas_override();
            }
        }
    }
    else if (ros_canvas_host_)
    {
        // Collapsed or behind another dock tab: drop the cached canvas rect so nothing of the
        // figure is placed over the tab in front.
        static_cast<RosCanvasHost*>(ros_canvas_host_)->set_plot_canvas_rect({}, false);
        if (layout_manager_)
            layout_manager_->clear_canvas_override();
    }
    ImGui::End();
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_legend_row_menu(int                slot,
                                       int                series_idx,
                                       const SeriesEntry& entry,
                                       const std::string& base_label,
                                       bool&              restructured)
{
#ifdef SPECTRA_USE_IMGUI
    spectra::LineSeries& line = *entry.series;

    float width = line.width();
    ImGui::SetNextItemWidth(140.0f);
    if (ImGui::SliderFloat("Line width", &width, 0.5f, 8.0f, "%.1f"))
        subplot_mgr_->set_series_style(slot, series_idx, std::nullopt, width, line.line_style());

    if (ImGui::BeginMenu("Line style"))
    {
        const std::array<std::pair<const char*, spectra::LineStyle>, 3> styles = {{
            {"Solid", spectra::LineStyle::Solid},
            {"Dashed", spectra::LineStyle::Dashed},
            {"Dotted", spectra::LineStyle::Dotted},
        }};
        for (const auto& item : styles)
        {
            if (ImGui::MenuItem(item.first, nullptr, line.line_style() == item.second))
                subplot_mgr_->set_series_style(slot, series_idx, std::nullopt, 0.0f, item.second);
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Scale / offset"))
    {
        double scale  = entry.transform ? entry.transform->scale() : 1.0;
        double offset = entry.transform ? entry.transform->offset() : 0.0;
        ImGui::SetNextItemWidth(120.0f);
        const bool scale_edited = ImGui::DragScalar("Scale",
                                                    ImGuiDataType_Double,
                                                    &scale,
                                                    0.01f,
                                                    nullptr,
                                                    nullptr,
                                                    "%.6g");
        ImGui::SetNextItemWidth(120.0f);
        const bool offset_edited = ImGui::DragScalar("Offset",
                                                     ImGuiDataType_Double,
                                                     &offset,
                                                     0.1f,
                                                     nullptr,
                                                     nullptr,
                                                     "%.6g");
        if (scale_edited || offset_edited)
            subplot_mgr_->set_series_scale_offset(slot, series_idx, scale, offset);
        if (ImGui::MenuItem("Reset"))
            subplot_mgr_->set_series_scale_offset(slot, series_idx, 1.0, 0.0);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Rename"))
    {
        if (ImGui::IsWindowAppearing())
        {
            const size_t n = std::min(base_label.size(), legend_rename_buf_.size() - 1);
            std::memcpy(legend_rename_buf_.data(), base_label.data(), n);
            legend_rename_buf_[n] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        if (ImGui::InputText("##rename",
                             legend_rename_buf_.data(),
                             legend_rename_buf_.size(),
                             ImGuiInputTextFlags_EnterReturnsTrue))
        {
            subplot_mgr_->rename_series(slot, series_idx, legend_rename_buf_.data());
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndMenu();
    }

    if (subplot_mgr_->capacity() > 1 && ImGui::BeginMenu("Move to plot"))
    {
        for (int target = 1; target <= subplot_mgr_->capacity(); ++target)
        {
            if (target == slot)
                continue;
            if (!ImGui::MenuItem(std::format("Plot {}", target).c_str()))
                continue;
            if (subplot_mgr_->move_series(slot, series_idx, target))
                restructured = true;
            else
                set_status(std::format("Cannot move this series to plot {}.", target),
                           4.0f,
                           StatusSeverity::Warning);
        }
        ImGui::EndMenu();
    }
    if (restructured)
    {
        ImGui::CloseCurrentPopup();
        return;
    }

    const bool vis = line.visible();
    if (ImGui::MenuItem(vis ? "Hide" : "Show", nullptr, !vis))
        line.visible(!vis);
    if (ImGui::MenuItem("Remove"))
    {
        subplot_mgr_->remove_series_from_slot(slot, entry.topic, entry.field_path);
        restructured = true;
        return;
    }

    ImGui::Separator();
    if (ImGui::MenuItem("Auto-fit Y"))
        subplot_mgr_->auto_fit_slot_y(slot);
    if (entry.is_expression())
    {
        if (ImGui::MenuItem("Copy expression"))
            ImGui::SetClipboardText(entry.expression->series.expression().c_str());
    }
    else
    {
        if (ImGui::MenuItem("Copy field path"))
            ImGui::SetClipboardText(entry.field_path.c_str());
        if (ImGui::MenuItem("Copy topic name"))
            ImGui::SetClipboardText(entry.topic.c_str());
    }
    if (ImGui::MenuItem("Pause scroll"))
        subplot_mgr_->pause_scroll(slot);
    if (ImGui::MenuItem("Clear plot"))
        subplot_mgr_->clear_slot_data(slot);
#else
    (void)slot;
    (void)series_idx;
    (void)entry;
    (void)base_label;
    (void)restructured;
#endif
}

void RosAppShell::draw_subplot_legend(int slot)
{
#ifdef SPECTRA_USE_IMGUI
    if (!subplot_mgr_ || slot < 1 || slot > subplot_mgr_->capacity())
        return;

    const int n_series = subplot_mgr_->slot_series_count(slot);
    if (n_series <= 0)
        return;

    const auto& th = spectra::ui::theme();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Legend container: a subtle card-like strip below the slot header.
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float row_h   = spectra::ui::tokens::LEGEND_ROW_HEIGHT;
    const float total_h = row_h * static_cast<float>(n_series) + spectra::ui::tokens::SPACE_2;

    // Background strip.
    {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(pos,
                          ImVec2(pos.x + avail_w, pos.y + total_h),
                          ImGui::ColorConvertFloat4ToU32(
                              ImVec4(th.bg_tertiary.r, th.bg_tertiary.g, th.bg_tertiary.b, 0.35f)),
                          spectra::ui::tokens::RADIUS_SM);
    }

    ImGui::BeginGroup();

    // Set when a row removed or moved its series: the rows below no longer
    // match their indices, so the walk stops until the next frame.
    bool restructured = false;

    for (int i = 0; i < n_series && !restructured; ++i)
    {
        const SeriesEntry* entry = subplot_mgr_->slot_series(slot, i);
        if (!entry || !entry->series)
            continue;

        ImGui::PushID(i);
        const ImVec2 row_min = ImGui::GetCursorScreenPos();

        // Colour swatch: a click opens the colour picker.
        const spectra::Color sc     = entry->series->color();
        const float          swatch = spectra::ui::tokens::LEGEND_SWATCH_SIZE;
        if (ImGui::ColorButton("##swatch",
                               ImVec4(sc.r, sc.g, sc.b, sc.a),
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_AlphaPreviewHalf,
                               ImVec2(swatch, swatch)))
        {
            ImGui::OpenPopup("##legend_color");
        }
        if (ImGui::BeginPopup("##legend_color"))
        {
            float rgba[4] = {sc.r, sc.g, sc.b, sc.a};
            if (ImGui::ColorPicker4(
                    "##picker",
                    rgba,
                    ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_AlphaBar))
            {
                subplot_mgr_->set_series_style(slot,
                                               i,
                                               spectra::Color(rgba[0], rgba[1], rgba[2], rgba[3]),
                                               0.0f,
                                               entry->series->line_style());
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_2);

        // Field label (topic::field_path, abbreviated), or the user's own label,
        // followed by the scale / offset when the series has one.
        const std::string default_label =
            entry->is_expression() ? entry->default_label()
                                   : (entry->field_path.empty()
                                          ? entry->topic
                                          : std::format("{}::{}", entry->topic, entry->field_path));
        std::string base_label = default_label;
        std::string label      = default_label;
        if (entry->transform)
        {
            if (!entry->transform->custom_label.empty())
                base_label = entry->transform->custom_label;
            label = base_label + entry->transform->label_suffix();
        }
        // One line: a wrapped name would make the header of every plot taller.
        const float label_w = avail_w * 0.5f;
        const auto  fitted =
            spectra::fit_label_middle(label,
                                      label_w,
                                      spectra::LabelFont::Label,
                                      [](const std::string& text, spectra::LabelFont)
                                      { return ImGui::CalcTextSize(text.c_str()).x; });
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(th.text_secondary.r,
                                     th.text_secondary.g,
                                     th.text_secondary.b,
                                     th.text_secondary.a));
        ImGui::TextUnformatted(fitted.text.c_str());
        ImGui::PopStyleColor();
        if (fitted.text != label && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", label.c_str());

        // Current value + min/max
        ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_3);
        auto y_data = entry->series->y_data();
        if (!y_data.empty())
        {
            // With a bag open the number is the value at the playhead.
            float       stored     = y_data.back();
            const auto* slot_entry = subplot_mgr_->slot_entry_pub(slot);
            const bool  time_x     = slot_entry && slot_entry->axis_mode == AxisMode::TimeSeries;
            if (playhead_readout_applies(bag_player_ && bag_player_->is_open(),
                                         subplot_mgr_->bag_mode(),
                                         time_x))
            {
                // Stored x values are offsets from x_offset().
                const auto at_playhead = series_value_at(
                    entry->series->x_data(),
                    y_data,
                    workspace_state_.clock.playhead_sec - entry->series->x_offset());
                if (at_playhead)
                    stored = *at_playhead;
            }
            float vmin = stored;
            float vmax = stored;
            for (float v : y_data)
            {
                if (v < vmin)
                    vmin = v;
                if (v > vmax)
                    vmax = v;
            }
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(th.text_primary.r, th.text_primary.g, th.text_primary.b, 0.95f));
            // Stored y values are offsets from y_offset().
            const double y_off = entry->series->y_offset();
            ImGui::TextUnformatted(std::format("{:.3g}", y_off + stored).c_str());
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_2);
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(th.text_tertiary.r, th.text_tertiary.g, th.text_tertiary.b, 0.85f));
            ImGui::TextUnformatted(
                std::format("[{:.3g}, {:.3g}]", y_off + vmin, y_off + vmax).c_str());
            ImGui::PopStyleColor();
        }
        else
        {
            ImGui::TextDisabled("(no data)");
        }

        // Right-aligned: visibility toggle + remove
        {
            const float btn_w   = ImGui::GetFrameHeight();
            const float right_w = btn_w * 2.0f + spectra::ui::tokens::SPACE_2;
            ImGui::SameLine(0.0f, std::max(0.0f, ImGui::GetContentRegionAvail().x - right_w));

            // Visibility toggle (eye icon)
            bool vis = entry->series->visible();
            if (spectra::ui::widgets::icon_button_small(
                    ui::icon_str(vis ? ui::Icon::Eye : ui::Icon::EyeOff),
                    vis ? "Hide series" : "Show series",
                    !vis))
            {
                entry->series->visible(!vis);
            }
            ImGui::SameLine(0.0f, spectra::ui::tokens::SPACE_1);

            // Remove button
            if (spectra::ui::widgets::icon_button_small(ui::icon_str(ui::Icon::Trash),
                                                        "Remove series"))
            {
                subplot_mgr_->remove_series_from_slot(slot, entry->topic, entry->field_path);
                restructured = true;
            }
        }

        // Right-click menu on the row.  Skipped once the series is gone: the
        // entry may have been freed by the remove button above.
        if (!restructured)
        {
            const ImVec2 row_max(row_min.x + avail_w,
                                 std::max(ImGui::GetItemRectMax().y, row_min.y + row_h));
            if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(row_min, row_max)
                && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
            {
                ImGui::OpenPopup("##legend_ctx");
            }
            if (ImGui::BeginPopup("##legend_ctx"))
            {
                draw_legend_row_menu(slot, i, *entry, base_label, restructured);
                ImGui::EndPopup();
            }
        }

        ImGui::PopID();
        if (i + 1 < n_series)
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }

    ImGui::EndGroup();
#else
    (void)slot;
#endif
}

void RosAppShell::draw_expression_editor(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    const bool open = ImGui::Begin("Expression Editor", p_open);
    place_new_floating_window(ImVec2(520.0f, 640.0f));
    if (open)
    {
        if (expression_editor_ && subplot_mgr_)
        {
            expression_editor_->set_plot_context(subplot_mgr_->capacity(), selected_slot());

            // Rebuild the `$` completion list when the topics or the bag change.
            std::string signature =
                (bag_player_ && bag_player_->is_open()) ? bag_player_->bag_path() : std::string();
            signature += '|';
            signature += std::to_string(discovery_ ? discovery_->topics().size() : 0);
            if (signature != expression_entries_signature_)
            {
                expression_entries_signature_ = std::move(signature);
                expression_editor_->set_field_entries(build_expression_field_entries());
            }
            expression_editor_->draw();
        }
    }
    ImGui::End();
#else
    (void)p_open;
#endif
}

// ─── Expressions (computed series) ──────────────────────────────────────────

namespace
{
// Names of the topics an expression may read: the live graph and an open bag.
std::vector<std::string> expression_topic_names(const TopicDiscovery* discovery,
                                                const BagPlayer*      bag)
{
    std::vector<std::string> names;
    if (bag && bag->is_open())
    {
        for (const auto& info : bag->metadata().topics)
            names.push_back(info.name);
    }
    if (discovery)
    {
        for (const auto& info : discovery->topics())
            names.push_back(info.name);
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}
}   // namespace

void RosAppShell::wire_expression_editor()
{
    if (!expression_editor_)
        return;

    expression_editor_->set_on_apply([this](const ExpressionEditor::ApplyRequest& request)
                                     { return apply_expression(request); });

    expression_editor_->set_variable_resolver(
        [this](const std::string& variable)
        { return resolve_expression_variable_binding(variable); });

    expression_editor_->set_on_binding(
        [this](const VariableBindingRequest& request) -> std::string
        {
            std::string name = request.var_name;
            if (name.empty())
                return "Give the variable a name.";
            if (name.front() != '$')
                name.insert(name.begin(), '$');
            if (!ExpressionEngine::is_valid_variable(name))
                return "\"" + name + "\" is not a valid variable name.";

            std::string type = request.type_name;
            if (type.empty())
                type = detect_topic_type(request.topic);
            if (type.empty())
                return "Topic " + request.topic + " is not known yet (no type).";
            const auto schema = intr_ ? intr_->introspect(type) : nullptr;
            if (!schema)
                return "Cannot read the message type " + type + ".";
            if (!intr_->make_accessor(*schema, request.field_path).valid())
                return request.field_path + " is not a numeric field of " + type + ".";

            VariableBindingRequest stored = request;
            stored.var_name               = name;
            stored.type_name              = type;
            expression_aliases_[name]     = std::move(stored);
            return {};
        });
}

std::optional<VariableBindingRequest> RosAppShell::resolve_expression_variable_binding(
    const std::string& variable) const
{
    if (const auto it = expression_aliases_.find(variable); it != expression_aliases_.end())
        return it->second;
    if (!intr_)
        return std::nullopt;

    const auto topics   = expression_topic_names(discovery_.get(), bag_player_.get());
    const auto field_ok = [this](const std::string& topic, const std::string& field)
    {
        const std::string type = detect_topic_type(topic);
        if (type.empty())
            return false;
        const auto schema = intr_->introspect(type);
        return schema && intr_->make_accessor(*schema, field).valid();
    };

    const auto resolved = resolve_expression_variable(variable, topics, field_ok);
    if (!resolved)
        return std::nullopt;

    VariableBindingRequest binding;
    binding.var_name   = variable;
    binding.topic      = resolved->topic;
    binding.field_path = resolved->field_path;
    binding.type_name  = detect_topic_type(resolved->topic);
    return binding;
}

std::vector<ExpressionEditor::FieldEntry> RosAppShell::build_expression_field_entries() const
{
    std::vector<ExpressionEditor::FieldEntry> entries;
    if (!intr_)
        return entries;

    // A numeric array lists its first elements; any other index can be typed.
    constexpr size_t kCompletionElements = 8;
    constexpr size_t kMaxEntries         = 8000;

    for (const auto& topic : expression_topic_names(discovery_.get(), bag_player_.get()))
    {
        const std::string type = detect_topic_type(topic);
        if (type.empty())
            continue;
        const auto schema = intr_->introspect(type);
        if (!schema)
            continue;
        for (const auto& path : schema->numeric_paths())
        {
            const FieldDescriptor* fd = schema->find_field(path);
            if (fd && fd->is_array)
            {
                const auto plan = plan_array_elements(fd->is_dynamic_array,
                                                      fd->array_size,
                                                      std::nullopt,
                                                      kCompletionElements);
                for (size_t i = 0; i < plan.count; ++i)
                    entries.emplace_back(topic, array_element_path(path, i));
            }
            else
            {
                entries.emplace_back(topic, path);
            }
            if (entries.size() >= kMaxEntries)
                return entries;
        }
    }
    return entries;
}

std::string RosAppShell::apply_expression(const ExpressionEditor::ApplyRequest& request)
{
    if (!subplot_mgr_ || !intr_)
        return "Plots are not available.";

    ExpressionEngine    engine;
    const CompileResult compiled = engine.compile(request.expression);
    if (!compiled.ok)
        return compiled.error;
    if (engine.variables().empty())
        return "The expression needs at least one $variable, such as $/imu.linear_acceleration.x.";

    std::vector<ExpressionInput> inputs;
    for (const auto& variable : engine.variables())
    {
        const auto binding = resolve_expression_variable_binding(variable);
        if (!binding)
        {
            return "No topic and field found for " + variable
                   + ". Write it as $/topic.field, or add a binding.";
        }
        inputs.push_back(
            ExpressionInput{variable, binding->topic, binding->field_path, binding->type_name});
    }

    // The plot: the one asked for, the selected one, or a new one.
    int slot = request.target_slot;
    if (slot == ExpressionEditor::TARGET_ACTIVE)
        slot = selected_slot();
    if (slot < 1)
    {
        for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
        {
            if (!subplot_mgr_->has_plot(s))
            {
                slot = s;
                break;
            }
        }
        if (slot < 1)
            slot = subplot_mgr_->add_row();
    }
    if (slot < 1 || slot > subplot_mgr_->capacity())
        return "No such plot.";

    std::string error;
    if (subplot_mgr_->add_expression_series(slot, request.expression, request.label, inputs, &error)
        < 0)
        return error.empty() ? std::string("The series could not be added.") : error;

    set_panel_visible("ros.plot_area", true);
    set_status("Added series: " + (request.label.empty() ? request.expression : request.label)
                   + " (plot " + std::to_string(slot) + ")",
               2.5f,
               StatusSeverity::Success);
    return {};
}

void RosAppShell::restore_expression_entries(const std::vector<ExpressionEntry>& entries)
{
    if (!subplot_mgr_)
        return;

    for (const auto& entry : entries)
    {
        std::vector<ExpressionInput> inputs;
        bool                         types_known = true;
        for (const auto& b : entry.bindings)
        {
            std::string type = b.type_name;
            if (type.empty())
                type = detect_topic_type(b.topic);
            if (type.empty())
                types_known = false;
            inputs.push_back(ExpressionInput{b.variable, b.topic, b.field_path, type});
        }
        if (!types_known)
        {
            // Retried when discovery reports the topics.
            pending_expression_entries_.push_back(entry);
            set_status("Waiting for the topics of " + entry.expression, 3.0f);
            continue;
        }

        int slot = entry.subplot_slot;
        if (slot < 1)
        {
            for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
            {
                if (!subplot_mgr_->has_plot(s))
                {
                    slot = s;
                    break;
                }
            }
            if (slot < 1)
                slot = subplot_mgr_->add_row();
        }
        if (slot < 1 || slot > subplot_mgr_->capacity())
            continue;

        std::string error;
        const int   index = subplot_mgr_->add_expression_series(slot,
                                                              entry.expression,
                                                              entry.label,
                                                              inputs,
                                                              &error);
        if (index < 0)
        {
            set_status("Could not restore " + entry.expression + ": " + error,
                       4.0f,
                       StatusSeverity::Warning);
            continue;
        }

        subplot_mgr_->set_slot_time_source(slot, entry.time_source);

        const SeriesEntry* added = subplot_mgr_->slot_series(slot, index);
        if (added && added->series)
        {
            const SeriesStyleEntry& style = entry.style;
            spectra::LineSeries&    line  = *added->series;
            if (style.has_color)
            {
                line.color(spectra::Color(static_cast<float>(style.color[0]),
                                          static_cast<float>(style.color[1]),
                                          static_cast<float>(style.color[2]),
                                          static_cast<float>(style.color[3])));
            }
            if (style.width > 0.0)
                line.width(static_cast<float>(style.width));
            line.visible(style.visible);

            spectra::LineStyle line_style = line.line_style();
            if (parse_line_style(style.line_style, line_style))
                line.line_style(line_style);

            if (style.scale != 1.0 || style.offset != 0.0)
                subplot_mgr_->set_series_scale_offset(slot, index, style.scale, style.offset);
            if (!style.label.empty())
                subplot_mgr_->rename_series(slot, index, style.label);
        }
    }
}

void RosAppShell::retry_pending_expressions()
{
    // An entry waits until every one of its topics has a known type.
    std::vector<ExpressionEntry> ready;
    std::vector<ExpressionEntry> waiting;
    for (auto& entry : pending_expression_entries_)
    {
        bool known = true;
        for (const auto& b : entry.bindings)
            known = known && (!b.type_name.empty() || !detect_topic_type(b.topic).empty());
        (known ? ready : waiting).push_back(std::move(entry));
    }
    pending_expression_entries_ = std::move(waiting);
    if (!ready.empty())
        restore_expression_entries(ready);
}

// ─── Input bridging ──────────────────────────────────────────────────────────
//
// Translates ImGui mouse/scroll events into core InputHandler calls.
// The InputHandler provides animated zoom, inertial pan, axis-lock detection,
// box zoom, undo, and axis linking — all features that were previously
// reimplemented (without animation or undo) in the old handle_plot_*() methods.
//
// ROS2-specific behaviours preserved:
//   - Left-click pan pauses auto-scroll on all subplots.
//   - Zoom and manual Y changes do not pause follow mode on their own.
//   - The scroll wheel in live (following) mode adjusts the global time
//     window instead of zooming the axes, keeping the "spread/compress"
//     UX that lets users see more or less history without pausing.  Shift or
//     the Y axis labels make it a Y zoom of that plot.
//   - The scroll wheel in paused mode forwards to InputHandler for normal
//     anchor-based zoom (with animation).
// ──────────────────────────────────────────────────────────────────────────────

int RosAppShell::hit_test_subplot_slot(float mx, float my, bool include_y_gutter) const
{
    if (!subplot_mgr_)
        return -1;
    const float y_gutter = include_y_gutter ? subplot_mgr_->figure().style().margin_left : 0.0f;
    const int   cap      = subplot_mgr_->capacity();
    for (int s = 1; s <= cap; ++s)
    {
        const auto* se = subplot_mgr_->slot_entry_pub(s);
        if (!se || !se->axes)
            continue;
        const auto& vp    = se->axes->viewport();
        const float min_x = std::max(0.0f, vp.x - y_gutter);
        if (mx >= min_x && mx <= vp.x + vp.w && my >= vp.y && my <= vp.y + vp.h)
            return s;
    }
    return -1;
}

void RosAppShell::remember_active_subplot(int slot)
{
    if (!subplot_mgr_ || slot < 1 || slot > subplot_mgr_->capacity())
        return;
    workspace_state_.active_subplot_idx = slot;
}

void RosAppShell::select_plot_slot(int slot)
{
    if (!subplot_mgr_ || !subplot_mgr_->has_plot(slot))
        return;
    selected_plot_ = slot - 1;
    remember_active_subplot(slot);
}

void RosAppShell::clear_plot_selection()
{
    selected_plot_.reset();
}

void RosAppShell::prune_plot_selection()
{
    if (selected_plot_.has_value()
        && (!subplot_mgr_ || !subplot_mgr_->has_plot(*selected_plot_ + 1)))
        selected_plot_.reset();
}

int RosAppShell::selected_slot()
{
    prune_plot_selection();
    return selected_plot_.has_value() ? *selected_plot_ + 1 : -1;
}

std::vector<int> RosAppShell::target_slots()
{
    std::vector<int> slots;
    if (!subplot_mgr_)
        return slots;
    prune_plot_selection();
    for (const int index : target_plots(selected_plot_, subplot_mgr_->capacity()))
        slots.push_back(index + 1);
    return slots;
}

std::string RosAppShell::target_label()
{
    const int slot = selected_slot();
    return slot >= 1 ? std::format("plot {}", slot) : std::string("all plots");
}

bool RosAppShell::slot_scrollable(int slot) const
{
    if (!subplot_mgr_ || !subplot_mgr_->has_plot(slot))
        return false;
    // Bag plots hold the whole recording: there is no live edge to follow or pause.
    if (subplot_mgr_->bag_mode())
        return false;
    const auto* se = subplot_mgr_->slot_entry_pub(slot);
    return se && se->axes && se->axis_mode == AxisMode::TimeSeries;
}

double RosAppShell::slot_seconds_behind(int slot) const
{
    if (!slot_scrollable(slot))
        return 0.0;
    const auto* se = subplot_mgr_->slot_entry_pub(slot);
    return plot_seconds_behind(subplot_mgr_->is_scroll_paused(slot),
                               subplot_mgr_->now_relative(),
                               se->axes->x_limits().max);
}

void RosAppShell::begin_plot_drag(int slot)
{
    // Only the dragged plot stops following; the others keep scrolling.
    if (subplot_mgr_ && slot_scrollable(slot))
        subplot_mgr_->pause_scroll_alone(slot);
}

void RosAppShell::set_target_live(bool live)
{
    if (!subplot_mgr_)
        return;
    const bool one_plot = selected_slot() >= 1;
    for (const int s : target_slots())
    {
        if (!slot_scrollable(s))
            continue;
        if (live)
            subplot_mgr_->resume_scroll(s);
        else if (one_plot)
            subplot_mgr_->pause_scroll_alone(s);
        else
            subplot_mgr_->pause_scroll(s);
    }
}

void RosAppShell::toggle_target_live()
{
    if (!subplot_mgr_)
        return;
    bool any_live = false;
    for (const int s : target_slots())
    {
        if (slot_scrollable(s) && !subplot_mgr_->is_scroll_paused(s))
        {
            any_live = true;
            break;
        }
    }
    set_target_live(!any_live);
}

void RosAppShell::clear_target_data()
{
    if (!subplot_mgr_)
        return;
    for (const int s : target_slots())
        subplot_mgr_->clear_slot_data(s);
}

void RosAppShell::autofit_target()
{
    if (!subplot_mgr_)
        return;
    for (const int s : target_slots())
        subplot_mgr_->auto_fit_slot_y(s);
}

void RosAppShell::begin_manual_y_tracking(int slot, bool pan_gesture)
{
    tracked_manual_y_slot_    = -1;
    tracked_manual_y_valid_   = false;
    tracked_manual_y_pan_     = pan_gesture;
    tracked_manual_y_press_y_ = press_y_;
    tracked_manual_y_moved_   = false;

    if (!subplot_mgr_ || slot < 1 || slot > subplot_mgr_->capacity())
        return;

    auto* se = subplot_mgr_->slot_entry_pub(slot);
    if (!se || !se->axes)
        return;

    tracked_manual_y_slot_   = slot;
    tracked_manual_y_limits_ = se->axes->y_limits();
    tracked_manual_y_valid_  = true;
    remember_active_subplot(slot);
}

void RosAppShell::finish_manual_y_tracking(int slot)
{
    if (!subplot_mgr_ || !tracked_manual_y_valid_)
        return;

    const int tracked_slot = (slot > 0) ? slot : tracked_manual_y_slot_;
    auto*     se           = subplot_mgr_->slot_entry_pub(tracked_slot);
    if (se && se->axes)
    {
        const auto current_y = se->axes->y_limits();
        if (gesture_holds_manual_y(tracked_manual_y_pan_,
                                   axis_limits_changed(current_y, tracked_manual_y_limits_),
                                   tracked_manual_y_moved_))
            subplot_mgr_->set_slot_ylim(tracked_slot, current_y.min, current_y.max);
    }

    tracked_manual_y_slot_  = -1;
    tracked_manual_y_valid_ = false;
    tracked_manual_y_pan_   = false;
    tracked_manual_y_moved_ = false;
}

void RosAppShell::restore_plot_autofit(int slot)
{
    if (!subplot_mgr_)
        return;

    if (slot >= 1 && slot <= subplot_mgr_->capacity())
    {
        subplot_mgr_->auto_fit_slot_y(slot);
        remember_active_subplot(slot);
        return;
    }

    for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
        subplot_mgr_->auto_fit_slot_y(s);
}

void RosAppShell::reset_plot_display(int slot)
{
    const double default_window = cfg_.time_window_s;

    if (subplot_mgr_)
    {
        if (slot >= 1 && slot <= subplot_mgr_->capacity())
        {
            subplot_mgr_->clear_slot_time_window(slot);
            subplot_mgr_->clear_slot_ylim(slot);
            subplot_mgr_->resume_scroll(slot);
            remember_active_subplot(slot);
        }
        else
        {
            subplot_mgr_->set_time_window(default_window);
            for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
            {
                subplot_mgr_->clear_slot_time_window(s);
                subplot_mgr_->clear_slot_ylim(s);
            }
            subplot_mgr_->resume_all_scroll();
        }
    }

    if (plot_mgr_)
    {
        plot_mgr_->set_time_window(default_window);
        plot_mgr_->resume_all_scroll();
    }
}

void RosAppShell::draw_plot_selection_overlay()
{
#ifdef SPECTRA_USE_IMGUI
    plot_chip_hovered_ = false;
    if (!subplot_mgr_)
        return;

    const auto&  th           = spectra::ui::theme();
    ImDrawList*  dl           = ImGui::GetWindowDrawList();
    const ImVec2 saved_cursor = ImGui::GetCursorScreenPos();
    bool         moved_cursor = false;

    // 2 px ring in the accent colour around the selected plot.
    const int selected = selected_slot();
    if (selected >= 1)
    {
        const auto* se = subplot_mgr_->slot_entry_pub(selected);
        if (se && se->axes)
        {
            const auto& vp = se->axes->viewport();
            dl->AddRect(ImVec2(vp.x, vp.y),
                        ImVec2(vp.x + vp.w, vp.y + vp.h),
                        ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(th.accent)),
                        0.0f,
                        0,
                        2.0f);
        }
    }

    // "PAUSED · N s behind" chip in the top-right corner of every paused plot.
    for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
    {
        if (!slot_scrollable(s) || !subplot_mgr_->is_scroll_paused(s))
            continue;
        const auto* se = subplot_mgr_->slot_entry_pub(s);
        const auto& vp = se->axes->viewport();

        const std::string text =
            std::format("PAUSED \xC2\xB7 {:.0f} s behind", slot_seconds_behind(s));
        const ImVec2 text_sz = ImGui::CalcTextSize(text.c_str());
        const ImVec2 size(text_sz.x + 12.0f, text_sz.y + 6.0f);
        const ImVec2 pos(std::max(vp.x, vp.x + vp.w - size.x - 8.0f), vp.y + 8.0f);

        ImGui::PushID(s);
        ImGui::SetCursorScreenPos(pos);
        moved_cursor       = true;
        const bool clicked = ImGui::InvisibleButton("##resume_chip", size);
        const bool hovered = ImGui::IsItemHovered();
        dl->AddRectFilled(
            pos,
            ImVec2(pos.x + size.x, pos.y + size.y),
            ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(hovered ? th.accent_hover : th.accent)),
            4.0f);
        dl->AddText(ImVec2(pos.x + 6.0f, pos.y + 3.0f),
                    ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(th.text_inverse)),
                    text.c_str());
        ImGui::PopID();

        if (hovered)
        {
            plot_chip_hovered_ = true;
            ImGui::SetTooltip("Click to resume live scrolling");
        }
        if (clicked)
            subplot_mgr_->resume_scroll(s);
    }

    if (moved_cursor)
    {
        // Put the cursor back, then submit an empty item: ImGui reports an error box when the
        // last thing a window does is a cursor move that no item follows.
        ImGui::SetCursorScreenPos(saved_cursor);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
#endif
}

void RosAppShell::draw_bag_playhead()
{
#ifdef SPECTRA_USE_IMGUI
    if (!subplot_mgr_ || !subplot_mgr_->bag_mode() || !bag_player_ || !bag_player_->is_open())
        return;

    const auto&    th       = spectra::ui::theme();
    const ImU32    color    = ImGui::ColorConvertFloat4ToU32(theme_to_imvec4(th.accent));
    ImDrawList*    dl       = spectra::ui::canvas_overlay_draw_list();
    const double   playhead = bag_player_->playhead_sec();
    const ImGuiIO& io       = ImGui::GetIO();

    for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
    {
        const auto* se = subplot_mgr_->slot_entry_pub(s);
        if (!se || !se->active() || se->axis_mode != AxisMode::TimeSeries
            || se->series_count() == 0)
            continue;

        const PlotXAxis axis = plot_x_axis(s);
        if (!playhead_visible(axis, playhead))
            continue;

        const auto& vp          = se->axes->viewport();
        const float x           = static_cast<float>(playhead_pixel_x(axis, playhead));
        const bool  on_plot_row = io.MousePos.y >= vp.y && io.MousePos.y <= vp.y + vp.h;
        const bool  grabbable =
            on_plot_row && playhead_hit(axis, playhead, static_cast<double>(io.MousePos.x));
        const bool active = grabbable || playhead_scrub_slot_ == s;
        if (active)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

        dl->AddLine(ImVec2(x, vp.y), ImVec2(x, vp.y + vp.h), color, active ? 2.5f : 1.5f);
    }
#endif
}

void RosAppShell::bridge_imgui_to_input_handler()
{
#ifdef SPECTRA_USE_IMGUI
    if (!subplot_mgr_)
        return;

    const ImGuiIO& io                  = ImGui::GetIO();
    const float    mx                  = io.MousePos.x;
    const float    my                  = io.MousePos.y;
    const int      hovered_slot        = hit_test_subplot_slot(mx, my);
    const int      y_drag_slot         = hit_test_subplot_slot(mx, my, true);
    const bool     plot_window_hovered = ImGui::IsWindowHovered(
        ImGuiHoveredFlags_AllowWhenBlockedByActiveItem | ImGuiHoveredFlags_AllowWhenBlockedByPopup);

    // A panel, menu or dialog on top of the plots keeps its clicks and its wheel, and so does the
    // splitter at the edge of the window (plots that scroll reach past it): no gesture starts
    // there.  One that began on a plot goes on wherever the pointer is.
    constexpr float SPLITTER_PX = 6.0f;
    const ImVec2    window_pos  = ImGui::GetWindowPos();
    const ImVec2    window_size = ImGui::GetWindowSize();
    const bool      plots_on_top =
        mx >= window_pos.x + SPLITTER_PX && mx <= window_pos.x + window_size.x - SPLITTER_PX
        && my >= window_pos.y && my <= window_pos.y + window_size.y - SPLITTER_PX
        && ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows
                                  | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem
                                  | ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    if (plots_on_top)
        plot_pointer_.emplace(mx, my);

    if (!plot_window_hovered && hovered_slot <= 0 && y_drag_slot <= 0 && !prev_mouse_left_
        && !prev_mouse_right_)
        return;

    // GLFW-compatible constants expected by InputHandler.
    constexpr int BTN_LEFT       = 0;
    constexpr int BTN_RIGHT      = 1;
    constexpr int ACTION_PRESS   = 1;
    constexpr int ACTION_RELEASE = 0;
    constexpr int MOD_CTRL       = 0x0002;
    constexpr int MOD_SHIFT      = 0x0001;

    int mods = 0;
    if (io.KeyCtrl)
        mods |= MOD_CTRL;
    if (io.KeyShift)
        mods |= MOD_SHIFT;

    // Plots of an open bag have a playhead: a click seeks, a drag on the line scrubs.
    const bool bag_open = bag_player_ && bag_player_->is_open() && subplot_mgr_->bag_mode();

    const auto sync_input_handler_slot = [&](int slot)
    {
        if (slot < 1)
            return;
        const auto* se = subplot_mgr_->slot_entry_pub(slot);
        if (!se || !se->axes)
            return;
        input_handler_.set_active_axes(se->axes);
        const auto& vp = se->axes->viewport();
        input_handler_.set_viewport(vp.x, vp.y, vp.w, vp.h);
    };
    const auto sync_tracked_manual_y = [&]()
    {
        if (!tracked_manual_y_valid_ || tracked_manual_y_slot_ < 1)
            return;
        auto* se = subplot_mgr_->slot_entry_pub(tracked_manual_y_slot_);
        if (!se || !se->axes)
            return;
        if (pointer_moved_in_y(tracked_manual_y_press_y_, my))
            tracked_manual_y_moved_ = true;
        const auto current_y = se->axes->y_limits();
        if (gesture_holds_manual_y(tracked_manual_y_pan_,
                                   axis_limits_changed(current_y, tracked_manual_y_limits_),
                                   tracked_manual_y_moved_))
            subplot_mgr_->set_slot_ylim(tracked_manual_y_slot_, current_y.min, current_y.max);
    };

    // ── Scroll wheel (see plot_wheel_rule.hpp) ───────────────────────────
    // Some platforms turn Shift + wheel into a horizontal scroll.
    const float wheel = io.MouseWheel != 0.0f ? io.MouseWheel : io.KeyShift ? io.MouseWheelH : 0.0f;
    const int   slot_under_wheel = hovered_slot > 0 ? hovered_slot : y_drag_slot;
    if (wheel != 0.0f && plots_on_top && slot_under_wheel > 0)
    {
        const int             slot   = slot_under_wheel;
        const PlotWheelAction action = plot_wheel_action(hovered_slot > 0,
                                                         y_drag_slot > 0,
                                                         io.KeyShift,
                                                         subplot_mgr_->is_scroll_paused(slot));
        remember_active_subplot(slot);
        sync_input_handler_slot(slot);

        constexpr double SCROLL_SENSITIVITY = 0.1;
        const double     factor =
            std::clamp(1.0 - static_cast<double>(wheel) * SCROLL_SENSITIVITY, 0.8, 1.25);
        const auto* se = subplot_mgr_->slot_entry_pub(slot);

        if (action == PlotWheelAction::TimeWindow)
        {
            subplot_mgr_->set_time_window(
                std::clamp(subplot_mgr_->time_window() * factor, 0.5, 86400.0));
        }
        else if (action == PlotWheelAction::ZoomY && se && se->axes)
        {
            const auto&  vp     = se->axes->viewport();
            const double up     = vp.h > 0.0f ? 1.0 - static_cast<double>((my - vp.y) / vp.h) : 0.5;
            const auto   zoomed = zoomed_limits(se->axes->y_limits(), up, factor);
            subplot_mgr_->set_slot_ylim(slot, zoomed.min, zoomed.max);
        }
        else if (action == PlotWheelAction::ZoomBoth)
        {
            // Full anchor-based animated zoom on both axes.
            const auto y_before = (se && se->axes) ? se->axes->y_limits() : spectra::AxisLimits{};
            input_handler_.on_scroll(0.0,
                                     static_cast<double>(wheel),
                                     static_cast<double>(mx),
                                     static_cast<double>(my));
            se = subplot_mgr_->slot_entry_pub(slot);
            if (se && se->axes)
            {
                const auto y_after = se->axes->y_limits();
                if (axis_limits_changed(y_after, y_before))
                    subplot_mgr_->set_slot_ylim(slot, y_after.min, y_after.max);
            }
        }
    }

    // ── Left mouse button (pan) ──────────────────────────────────────────
    const bool left_down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    if (left_down && !prev_mouse_left_)
    {
        // Press — remember where it began and forward it to InputHandler for
        // inertial pan with undo. Nothing pauses yet: the plot pauses when the
        // press turns into a drag, and a press that never moves is a click.
        // ImGui keeps the position where the button went down; the pointer may
        // already have moved on when a fast drag reaches this frame.
        const ImVec2 press_pos = io.MouseClickedPos[ImGuiMouseButton_Left];
        int          slot      = hovered_slot;
        if (bag_open)
        {
            const int grab_slot = hit_test_subplot_slot(press_pos.x, press_pos.y);
            if (grab_slot > 0)
                slot = grab_slot;
        }
        press_x_             = bag_open ? press_pos.x : mx;
        press_y_             = bag_open ? press_pos.y : my;
        press_slot_          = -1;
        press_on_background_ = false;
        press_is_drag_       = false;
        if (plot_chip_hovered_ || !plots_on_top)
        {
            // The "PAUSED" chip or a window on top owns this press.
        }
        else if (slot > 0)
        {
            press_slot_ = slot;
            if (bag_open
                && playhead_hit(plot_x_axis(slot),
                                bag_player_->playhead_sec(),
                                static_cast<double>(press_x_)))
            {
                // The press grabbed the playhead line: the drag scrubs, it does not pan.
                playhead_scrub_slot_ = slot;
            }
            else
            {
                begin_manual_y_tracking(slot, /*pan_gesture=*/true);
                sync_input_handler_slot(slot);
                input_handler_.on_mouse_button(BTN_LEFT,
                                               ACTION_PRESS,
                                               mods,
                                               static_cast<double>(mx),
                                               static_cast<double>(my));
            }
        }
        else if (y_drag_slot <= 0 && plot_window_hovered && !ImGui::IsAnyItemHovered()
                 && my >= plot_canvas_top_ && my <= plot_canvas_bottom_)
        {
            press_on_background_ = true;
        }
    }
    else if (!left_down && prev_mouse_left_)
    {
        // Release
        if (playhead_scrub_slot_ < 1)
        {
            input_handler_.on_mouse_button(BTN_LEFT,
                                           ACTION_RELEASE,
                                           mods,
                                           static_cast<double>(mx),
                                           static_cast<double>(my));
            finish_manual_y_tracking(-1);
        }

        // A click (no drag) selects the plot under it, or clears the selection
        // on the empty Plot Area.  With a bag open it also moves the playhead there.
        if (!press_is_drag_)
        {
            if (press_slot_ > 0)
            {
                if (bag_open && playhead_scrub_slot_ < 1)
                    seek_bag_to_pixel(press_slot_, press_x_);
                select_plot_slot(press_slot_);
            }
            else if (press_on_background_)
            {
                clear_plot_selection();
            }
        }
        playhead_scrub_slot_ = -1;
        press_slot_          = -1;
        press_on_background_ = false;
        press_is_drag_       = false;
    }
    prev_mouse_left_ = left_down;

    // ── Right mouse button (drag zoom) ───────────────────────────────────
    const bool right_down = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    if (right_down && !prev_mouse_right_)
    {
        // Press — allow zoom while live; only pan or explicit pause exits follow mode.
        const int slot = y_drag_slot;
        if (slot > 0 && plots_on_top)
        {
            begin_manual_y_tracking(slot);
            sync_input_handler_slot(slot);
            input_handler_.on_mouse_button(BTN_RIGHT,
                                           ACTION_PRESS,
                                           mods,
                                           static_cast<double>(mx),
                                           static_cast<double>(my));
        }
    }
    else if (!right_down && prev_mouse_right_)
    {
        // Release
        input_handler_.on_mouse_button(BTN_RIGHT,
                                       ACTION_RELEASE,
                                       mods,
                                       static_cast<double>(mx),
                                       static_cast<double>(my));
        finish_manual_y_tracking(-1);
    }
    prev_mouse_right_ = right_down;

    // ── Mouse move (always forward for cursor readout + drag updates) ────
    const int interaction_slot = (hovered_slot > 0) ? hovered_slot : y_drag_slot;
    if (interaction_slot > 0)
    {
        remember_active_subplot(interaction_slot);
        sync_input_handler_slot(interaction_slot);
    }

    // The press became a drag: pause just that plot, before the pan moves it.
    constexpr float DRAG_START_PX = 4.0f;
    if (left_down && press_slot_ > 0 && !press_is_drag_)
    {
        const float dx = mx - press_x_;
        const float dy = my - press_y_;
        if (dx * dx + dy * dy > DRAG_START_PX * DRAG_START_PX)
        {
            press_is_drag_ = true;
            begin_plot_drag(press_slot_);
        }
    }

    // Dragging the playhead line scrubs the bag.
    if (left_down && playhead_scrub_slot_ > 0 && bag_open && io.MouseDelta.x != 0.0f)
        seek_bag_to_pixel(playhead_scrub_slot_, mx);

    if (interaction_slot > 0 || prev_mouse_left_ || prev_mouse_right_)
    {
        input_handler_.on_mouse_move(static_cast<double>(mx), static_cast<double>(my));
        sync_tracked_manual_y();
    }
#endif
}

void RosAppShell::draw_bag_info(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (bag_info_)
        bag_info_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_bag_playback(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (bag_playback_panel_)
        bag_playback_panel_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_log_viewer(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (log_viewer_panel_)
        log_viewer_panel_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_diagnostics(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (diag_panel_)
        diag_panel_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_displays_panel(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (displays_panel_)
    {
        const DisplayContext context = display_context();
        displays_panel_->draw(p_open, display_registry_, context, displays_);
    }
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_node_graph(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (node_graph_panel_)
        node_graph_panel_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_scene_viewport(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (scene_viewport_)
        scene_viewport_->draw(p_open,
                              workspace_state_.fixed_frame,
                              displays_.size(),
                              scene_manager_);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_inspector_panel(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (inspector_panel_)
        inspector_panel_->draw(p_open,
                               scene_manager_,
                               workspace_state_.fixed_frame,
                               displays_.size());
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_tf_tree(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (tf_tree_panel_)
        tf_tree_panel_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_param_editor(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (param_editor_)
        param_editor_->draw(p_open);
#else
    (void)p_open;
#endif
}

void RosAppShell::draw_service_caller(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (service_caller_panel_)
        service_caller_panel_->draw(p_open);
#else
    (void)p_open;
#endif
}

std::string RosAppShell::window_title() const
{
    return "Spectra ROS2 \xe2\x80\x94 " + cfg_.node_name;
}

bool RosAppShell::add_topic_plot(const std::string& topic_field, const std::string& type_hint)
{
    if (!subplot_mgr_)
        return false;

    std::string topic;
    std::string field_path;

    const auto colon = topic_field.find(':');
    if (colon != std::string::npos)
    {
        topic      = topic_field.substr(0, colon);
        field_path = topic_field.substr(colon + 1);
    }
    else
    {
        topic = topic_field;
    }

    if (topic.empty())
        return false;

    std::string type_name = type_hint;
    if (type_name.empty())
        type_name = detect_topic_type(topic);

    if (type_name.empty())
    {
        // Discovery has not seen the topic yet; retried on its topic-added event.
        queue_pending_plot({topic, field_path, std::nullopt});
        return false;
    }

    if (field_path.empty())
        field_path = default_numeric_field(topic, type_name);

    if (field_path.empty())
    {
        set_status("No plottable numeric field found for " + topic, 3.0f, StatusSeverity::Error);
        return false;
    }

    int       slot = -1;
    const int cap  = subplot_mgr_->capacity();
    for (int s = 1; s <= cap; ++s)
    {
        if (!subplot_mgr_->has_plot(s))
        {
            slot = s;
            break;
        }
    }

    // If all slots are full, add a new row instead of replacing.
    if (slot < 0)
    {
        slot = subplot_mgr_->add_row();
    }

    const SubplotHandle h = subplot_mgr_->add_plot(slot, topic, field_path, type_name);
    if (!h.valid())
        return false;

    set_panel_visible("ros.plot_area", true);

    // Track MRU: move topic to front, dedupe, cap at MAX_RECENT_TOPICS.
    recent_topics_.erase(std::remove(recent_topics_.begin(), recent_topics_.end(), topic),
                         recent_topics_.end());
    recent_topics_.insert(recent_topics_.begin(), topic);
    if (recent_topics_.size() > MAX_RECENT_TOPICS)
        recent_topics_.resize(MAX_RECENT_TOPICS);

    set_status("Added plot: " + topic + (field_path.empty() ? "" : (":" + field_path)),
               2.5f,
               StatusSeverity::Success);
    return true;
}

void RosAppShell::clear_plots()
{
    pending_plot_requests_.clear();
    if (subplot_mgr_)
        subplot_mgr_->clear();
    if (plot_mgr_)
        plot_mgr_->clear();
    next_replace_slot_ = 1;
}

int RosAppShell::active_plot_count() const
{
    int n = 0;
    if (subplot_mgr_)
        n += subplot_mgr_->active_count();
    if (plot_mgr_)
        n += static_cast<int>(plot_mgr_->plot_count());
    return n;
}

void RosAppShell::on_topic_selected(const std::string& topic, const std::string& type_hint)
{
    // Resolve the ROS type: prefer the caller-supplied hint (e.g. from a bag
    // file), falling back to live TopicDiscovery.
    std::string type = type_hint;
    if (type.empty() && discovery_)
    {
        TopicInfo info = discovery_->topic(topic);
        if (!info.types.empty())
            type = info.types.front();
    }

    workspace_state_.select_topic(topic, type);

    // A pinned Echo panel keeps its topic.
    if (topic_echo_ && !topic_echo_->manually_pinned())
        topic_echo_->set_topic(topic, type);
    if (topic_stats_)
        topic_stats_->set_topic(topic);
}

void RosAppShell::on_topic_plot(const std::string& topic)
{
    add_topic_plot(topic);
}

void RosAppShell::subscribe_initial_topics()
{
    for (const auto& t : cfg_.initial_topics)
        add_topic_plot(t);
}

DisplayContext RosAppShell::display_context()
{
    DisplayContext context;
    context.fixed_frame     = workspace_state_.fixed_frame;
    context.tf_buffer       = tf_tree_panel_ ? &tf_tree_panel_->buffer() : nullptr;
    context.topic_discovery = discovery_.get();
    context.images          = &scene_images_;
    context.meshes          = &scene_meshes_;
#ifdef SPECTRA_USE_ROS2
    context.node = bridge_ ? bridge_->node() : nullptr;
#endif
    return context;
}

void RosAppShell::refresh_scene_displays(float dt)
{
    scene_manager_.clear();

    if (tf_tree_panel_ && workspace_state_.fixed_frame.empty())
    {
        const TfTreeSnapshot snapshot = tf_tree_panel_->snapshot();
        if (!snapshot.roots.empty())
            workspace_state_.fixed_frame = snapshot.roots.front();
        else if (!snapshot.frames.empty())
            workspace_state_.fixed_frame = snapshot.frames.front().frame_id;
    }

    // Entities are for the 3D view only, so nothing is submitted while it is hidden.
    const spectra::Rect canvas = scene_viewport_ ? scene_viewport_->canvas_rect() : spectra::Rect{};
    const bool          scene_on_screen =
        panel_visible("ros.scene_viewport") && canvas.w >= 1.0f && canvas.h >= 1.0f;

    DisplayContext context   = display_context();
    context.bag_mode         = workspace_state_.clock.is_bag_mode();
    context.bag_playhead_sec = workspace_state_.clock.playhead_sec;

    if (bag_display_sync_ && bag_display_sync_->is_open() && bag_player_ && bag_player_->is_open()
        && tf_tree_panel_)
    {
        const int64_t start_ns = bag_player_->metadata().start_time_ns;
        context.bag_lookup_time_ns =
            start_ns + static_cast<int64_t>(workspace_state_.clock.playhead_sec * 1e9);

        std::vector<DisplayPlugin*> display_ptrs;
        display_ptrs.reserve(displays_.size());
        for (auto& display : displays_)
        {
            if (display)
                display_ptrs.push_back(display.get());
        }

        bag_display_sync_->sync_to_playhead(workspace_state_.clock.playhead_sec,
                                            start_ns,
                                            tf_tree_panel_->buffer(),
                                            display_ptrs,
                                            panel_visible("ros.tf_tree"));
    }

    std::unordered_map<DisplayPlugin*, bool> next_activation_state;
    next_activation_state.reserve(displays_.size());

    for (auto& display : displays_)
    {
        if (!display)
            continue;

        auto it     = display_activation_state_.find(display.get());
        bool active = (it != display_activation_state_.end()) ? it->second : display->enabled();

        // A new fixed frame keeps the subscriptions: displays resolve their poses again.
        display->update_context(context);

        if (display->enabled() && !active)
        {
            display->on_enable(context);
            active = true;
        }
        else if (!display->enabled() && active)
        {
            display->on_disable();
            active = false;
        }

        if (display->enabled())
        {
            display->on_update(dt);
            if (scene_on_screen)
                display->submit_renderables(scene_manager_);
        }

        next_activation_state[display.get()] = active;
    }

    display_activation_state_.swap(next_activation_state);
}

void RosAppShell::draw_display_auxiliary_windows()
{
    for (auto& display : displays_)
    {
        if (display)
            display->draw_auxiliary_ui();
    }
}

void RosAppShell::setup_layout_visibility()
{
    switch (cfg_.layout)
    {
        case LayoutMode::Default:
            apply_layout_preset(LayoutPreset::Default);
            break;
        case LayoutMode::PlotOnly:
            apply_layout_preset(LayoutPreset::Default);
            set_panel_visible("ros.topic_list", false);
            set_panel_visible("ros.topic_echo", false);
            set_panel_visible("ros.topic_stats", false);
            break;
        case LayoutMode::Monitor:
            apply_layout_preset(LayoutPreset::Monitor);
            break;
        case LayoutMode::RViz:
            apply_layout_preset(LayoutPreset::RViz);
            break;
        case LayoutMode::RVizPlot:
            apply_layout_preset(LayoutPreset::RVizPlot);
            break;
    }
}

void RosAppShell::register_builtin_displays()
{
    display_registry_.register_display<GridDisplay>();
    display_registry_.register_display<TfDisplay>();
    display_registry_.register_display<MarkerDisplay>();
    display_registry_.register_display<PointCloudDisplay>();
    display_registry_.register_display<LaserScanDisplay>();
    display_registry_.register_display<ImageDisplay>();
    display_registry_.register_display<PathDisplay>();
    display_registry_.register_display<PoseDisplay>();
    display_registry_.register_display<RobotModelDisplay>();
    display_registry_.register_display<OccupancyGridDisplay>();
    display_registry_.register_display<OdometryDisplay>();
    display_registry_.register_display<PoseArrayDisplay>();
    display_registry_.register_display<PoseCovarianceDisplay>();
    display_registry_.register_display<PolygonDisplay>();
    display_registry_.register_display<TwistDisplay>();
    display_registry_.register_display<WrenchDisplay>();
    display_registry_.register_display<RangeDisplay>();
}

void RosAppShell::seed_default_rviz_displays_if_needed()
{
    if (!is_rviz_layout(cfg_.layout) || !displays_.empty())
        return;

    auto grid = display_registry_.create("grid");
    if (!grid)
        return;

    const DisplayContext context = display_context();

    if (grid->enabled())
    {
        grid->on_enable(context);
        display_activation_state_[grid.get()] = true;
    }

    displays_.push_back(std::move(grid));
}

// ---------------------------------------------------------------------------
// Layout presets
// ---------------------------------------------------------------------------

/*static*/ const char* RosAppShell::layout_preset_name(LayoutPreset p)
{
    switch (p)
    {
        case LayoutPreset::Default:
            return "Default";
        case LayoutPreset::Debug:
            return "Debug";
        case LayoutPreset::Monitor:
            return "Monitor";
        case LayoutPreset::BagReview:
            return "Bag Review";
        case LayoutPreset::RViz:
            return "RViz";
        case LayoutPreset::RVizPlot:
            return "RViz + Plot";
    }
    return "Default";
}

void RosAppShell::apply_layout_preset(LayoutPreset preset)
{
    current_preset_ = preset;

#ifdef SPECTRA_USE_IMGUI
    const std::map<std::string, bool> vis = layout_preset_visibility_map(preset, nullptr);

    if (is_initialized())
        panels().apply_visibility(vis);
    else
    {
        pending_panel_visibility_.clear();
        for (const auto& [id, visible] : vis)
            pending_panel_visibility_[id] = visible;
    }

    pending_imgui_ini_.clear();
    set_nav_rail_visible(preset != LayoutPreset::Default);
#else
    (void)preset;
#endif

    request_dock_layout_reset();
    layout_change_tracking_enabled_ = false;
    layout_settle_frames_           = 0;
    layout_unsaved_                 = false;
    sync_layout_chrome();

    session_status_msg_   = std::string("Layout: ") + layout_preset_name(preset);
    session_status_timer_ = 2.5f;
}

RosSession RosAppShell::capture_session() const
{
    RosSession s;
    s.node_name    = cfg_.node_name;
    s.node_ns      = cfg_.node_ns;
    s.layout       = layout_mode_name(cfg_.layout);
    s.subplot_rows = subplot_mgr_ ? subplot_mgr_->rows() : cfg_.subplot_rows;
    s.subplot_cols = subplot_mgr_ ? subplot_mgr_->cols() : cfg_.subplot_cols;
    s.link_x       = subplot_mgr_ ? subplot_mgr_->x_links_enabled() : true;
    if (bag_player_ && bag_player_->is_open())
        s.bag_path = bag_player_->bag_path();
    s.time_window_s   = subplot_mgr_ ? subplot_mgr_->time_window() : cfg_.time_window_s;
    s.pruning_enabled = subplot_mgr_ ? subplot_mgr_->pruning_enabled()
                                     : (plot_mgr_ ? plot_mgr_->pruning_enabled() : true);
    s.prune_buffer_s  = subplot_mgr_ ? subplot_mgr_->prune_buffer()
                                     : (plot_mgr_ ? plot_mgr_->prune_buffer() : 20.0);
    s.fixed_frame     = workspace_state_.fixed_frame;

#ifdef SPECTRA_USE_IMGUI
    s.panels.by_id = is_initialized()
                         ? panels().capture_visibility()
                         : std::map<std::string, bool>(pending_panel_visibility_.begin(),
                                                       pending_panel_visibility_.end());
#else
    s.panels.by_id = {};
#endif
    s.panels.nav_rail = nav_rail_visible();

    s.nav_rail_expanded = nav_rail_expanded();
    s.nav_rail_width    = nav_rail_width_;

    if (topic_list_)
    {
        const auto columns        = topic_list_->column_visibility();
        s.topic_monitor.show_type = columns.show_type;
        s.topic_monitor.show_hz   = columns.show_hz;
        s.topic_monitor.show_pubs = columns.show_pubs;
        s.topic_monitor.show_subs = columns.show_subs;
        s.topic_monitor.show_bw   = columns.show_bw;
    }

    if (scene_viewport_)
    {
        const auto& camera      = scene_viewport_->camera();
        s.camera_pose.azimuth   = camera.azimuth;
        s.camera_pose.elevation = camera.elevation;
        s.camera_pose.distance  = camera.distance;
        s.camera_pose.target    = {
            camera.target.x,
            camera.target.y,
            camera.target.z,
        };
        s.camera_pose.projection =
            camera.projection_mode == spectra::Camera::ProjectionMode::Orthographic ? "orthographic"
                                                                                    : "perspective";
        s.camera_pose.fov = camera.fov;

        const auto& background   = scene_viewport_->background_rgba();
        s.scene_background_color = {
            background[0],
            background[1],
            background[2],
            background[3],
        };
    }

    // Persist the most recently cached ImGui docking layout.
    // The cache is updated in draw() whenever ImGui sets WantSaveIniSettings.
    s.imgui_ini_data = cached_imgui_ini_;

    if (subplot_mgr_)
    {
        for (const auto& h : subplot_mgr_->handles())
        {
            if (!h.valid())
                continue;

            const auto* slot_entry = subplot_mgr_->slot_entry_pub(h.slot);
            const bool  is_primary = (slot_entry != nullptr) && slot_entry->series == h.series;
            const SeriesEntry* matched_extra = nullptr;
            if (slot_entry && !is_primary)
            {
                for (const auto& es : slot_entry->extra_series)
                {
                    if (es && es->series == h.series)
                    {
                        matched_extra = es.get();
                        break;
                    }
                }
            }

            SubscriptionEntry e;
            e.topic         = h.topic;
            e.field_path    = h.field_path;
            e.type_name     = is_primary ? slot_entry->type_name
                                         : (matched_extra ? matched_extra->type_name : "");
            e.subplot_slot  = h.slot;
            e.time_window_s = subplot_mgr_->time_window();
            e.scroll_paused = subplot_mgr_->is_scroll_paused(h.slot);
            e.time_source   = subplot_mgr_->slot_time_source(h.slot);
            e.axis_mode = is_primary && slot_entry ? slot_entry->axis_mode : AxisMode::TimeSeries;
            if (is_primary && slot_entry)
            {
                e.x_field_path = slot_entry->x_field_path;
                e.y_field_path = slot_entry->y_field_path;
            }
            if (slot_entry && slot_entry->manual_ylim.has_value())
            {
                e.y_manual = true;
                e.y_min    = slot_entry->manual_ylim->min;
                e.y_max    = slot_entry->manual_ylim->max;
            }
            if (h.series != nullptr)
            {
                const spectra::LineSeries& line = *h.series;
                if (!line.has_auto_color())
                {
                    const spectra::Color& c = line.color();
                    e.style.has_color       = true;
                    e.style.color           = {{c.r, c.g, c.b, c.a}};
                }
                e.style.width      = line.width();
                e.style.visible    = line.visible();
                e.style.line_style = session_line_style_name(line.line_style());
                if (h.transform)
                {
                    e.style.scale  = h.transform->scale();
                    e.style.offset = h.transform->offset();
                    e.style.label  = strip_label_suffix(line.label(), h.transform->label_suffix());
                }
                else
                {
                    e.style.label = line.label();
                }
            }
            s.subscriptions.push_back(std::move(e));
        }
    }

    // Computed series are not subscriptions of their own: they are saved with
    // their expression and the fields it reads.
    if (subplot_mgr_)
    {
        for (const auto& info : subplot_mgr_->expression_series())
        {
            ExpressionEntry e;
            e.expression   = info.expression;
            e.label        = info.label;
            e.subplot_slot = info.slot;
            e.time_source  = subplot_mgr_->slot_time_source(info.slot);
            for (const auto& in : info.inputs)
                e.bindings.push_back({in.variable, in.topic, in.field_path, in.type_name});
            if (info.line != nullptr)
            {
                const spectra::LineSeries& line = *info.line;
                if (!line.has_auto_color())
                {
                    const spectra::Color& c = line.color();
                    e.style.has_color       = true;
                    e.style.color           = {{c.r, c.g, c.b, c.a}};
                }
                e.style.width      = line.width();
                e.style.visible    = line.visible();
                e.style.line_style = session_line_style_name(line.line_style());
                if (info.transform)
                {
                    e.style.scale  = info.transform->scale();
                    e.style.offset = info.transform->offset();
                    e.style.label  = info.transform->custom_label.empty()
                                         ? std::string{}
                                         : info.transform->custom_label;
                }
            }
            s.expressions.push_back(std::move(e));
        }
    }
    // Expressions still waiting for their topics are kept too.
    for (const auto& pending : pending_expression_entries_)
        s.expressions.push_back(pending);

    if (expression_editor_)
    {
        for (const auto& preset : expression_editor_->presets())
            s.expression_presets.push_back({preset.name, preset.expression, preset.variables});
    }

    // Plots still waiting for discovery are kept, so a quit before the topic
    // appears does not lose them.
    for (const auto& pending : pending_plot_requests_)
    {
        if (pending.session_entry)
            s.subscriptions.push_back(*pending.session_entry);
    }

    if (plot_mgr_)
    {
        for (const auto& h : plot_mgr_->handles())
        {
            if (!h.valid())
                continue;
            SubscriptionEntry e;
            e.topic         = h.topic;
            e.field_path    = h.field_path;
            e.subplot_slot  = 0;
            e.time_window_s = plot_mgr_->time_window();
            e.scroll_paused = plot_mgr_->is_scroll_paused(h.id);
            s.subscriptions.push_back(std::move(e));
        }
    }

    for (const auto& display : displays_)
    {
        if (!display)
            continue;
        DisplaySessionEntry entry;
        entry.type_id     = display->type_id();
        entry.topic       = display->topic();
        entry.enabled     = display->enabled();
        entry.config_blob = display->serialize_config_blob();
        s.displays.push_back(std::move(entry));
    }

    return s;
}

void RosAppShell::apply_subscription_entry(const SubscriptionEntry& e)
{
    if (e.topic.empty())
        return;

    if (e.type_name.empty() && detect_topic_type(e.topic).empty())
    {
        queue_pending_plot({e.topic, e.field_path, e});
        return;
    }

    if (e.subplot_slot > 0 && subplot_mgr_)
    {
        const auto h = subplot_mgr_->add_plot(e.subplot_slot, e.topic, e.field_path, e.type_name);
        if (!h.valid())
            return;

        const bool has_axis_restore = (e.axis_mode != AxisMode::TimeSeries)
                                      || !e.x_field_path.empty() || !e.y_field_path.empty();
        if (has_axis_restore)
        {
            const std::string restored_x =
                (e.axis_mode == AxisMode::CustomAxes && !e.x_field_path.empty())
                    ? e.x_field_path
                    : std::string(AXIS_SOURCE_TIME);
            const std::string restored_y = e.y_field_path.empty() ? e.field_path : e.y_field_path;

            std::string error;
            if (!subplot_mgr_->configure_slot_axes(e.subplot_slot,
                                                   e.axis_mode,
                                                   restored_x,
                                                   restored_y,
                                                   &error))
            {
                set_status("Plot restore fallback for slot " + std::to_string(e.subplot_slot) + ": "
                               + error,
                           4.0f,
                           StatusSeverity::Warning);
            }
        }

        subplot_mgr_->set_slot_time_source(e.subplot_slot, e.time_source);

        if (e.scroll_paused)
            subplot_mgr_->pause_scroll(e.subplot_slot);

        if (e.y_manual && std::isfinite(e.y_min) && std::isfinite(e.y_max) && e.y_min < e.y_max)
            subplot_mgr_->set_slot_ylim(e.subplot_slot, e.y_min, e.y_max);

        // Last, so the labels set while configuring the slot do not replace it.
        if (h.series != nullptr)
        {
            const SeriesStyleEntry& style = e.style;
            if (style.has_color)
            {
                h.series->color(spectra::Color(static_cast<float>(style.color[0]),
                                               static_cast<float>(style.color[1]),
                                               static_cast<float>(style.color[2]),
                                               static_cast<float>(style.color[3])));
            }
            if (style.width > 0.0)
                h.series->width(static_cast<float>(style.width));
            h.series->visible(style.visible);

            spectra::LineStyle line_style = h.series->line_style();
            if (parse_line_style(style.line_style, line_style))
                h.series->line_style(line_style);

            // The new series is the last one of its plot.
            const int series_idx = subplot_mgr_->slot_series_count(e.subplot_slot) - 1;
            if (style.scale != 1.0 || style.offset != 0.0)
            {
                subplot_mgr_->set_series_scale_offset(e.subplot_slot,
                                                      series_idx,
                                                      style.scale,
                                                      style.offset);
            }
            if (!style.label.empty())
                subplot_mgr_->rename_series(e.subplot_slot, series_idx, style.label);
        }
    }
    else if (plot_mgr_)
    {
        const auto h = plot_mgr_->add_plot(e.topic, e.field_path, e.type_name);
        if (h.valid() && e.scroll_paused)
            plot_mgr_->pause_scroll(h.id);
    }
}

void RosAppShell::apply_session(const RosSession& session)
{
    if (!session.layout.empty())
        cfg_.layout = parse_layout_mode(session.layout);

    if (session.time_window_s > 0.0)
    {
        if (subplot_mgr_)
            subplot_mgr_->set_time_window(session.time_window_s);
        if (plot_mgr_)
            plot_mgr_->set_time_window(session.time_window_s);
    }
    if (subplot_mgr_)
    {
        subplot_mgr_->set_pruning_enabled(session.pruning_enabled);
        subplot_mgr_->set_prune_buffer(session.prune_buffer_s);
    }
    if (plot_mgr_)
    {
        plot_mgr_->set_pruning_enabled(session.pruning_enabled);
        plot_mgr_->set_prune_buffer(session.prune_buffer_s);
    }

#ifdef SPECTRA_USE_IMGUI
    if (is_initialized())
        panels().apply_visibility(session.panels.by_id);
    else
    {
        for (const auto& [id, visible] : session.panels.by_id)
            pending_panel_visibility_[id] = visible;
    }
#endif
    set_nav_rail_visible(session.panels.nav_rail);
    workspace_state_.fixed_frame = session.fixed_frame;

    set_nav_rail_expanded(session.nav_rail_expanded);
    set_nav_rail_width(static_cast<float>(session.nav_rail_width));
    sync_layout_chrome();

    if (topic_list_)
    {
        topic_list_->set_column_visibility({
            .show_type = session.topic_monitor.show_type,
            .show_hz   = session.topic_monitor.show_hz,
            .show_pubs = session.topic_monitor.show_pubs,
            .show_subs = session.topic_monitor.show_subs,
            .show_bw   = session.topic_monitor.show_bw,
        });
    }

    if (scene_viewport_)
    {
        spectra::Camera camera;
        camera.reset();
        camera.set_azimuth(static_cast<float>(session.camera_pose.azimuth));
        camera.set_elevation(static_cast<float>(session.camera_pose.elevation));
        camera.set_distance(static_cast<float>(session.camera_pose.distance));
        camera.set_target({
            session.camera_pose.target[0],
            session.camera_pose.target[1],
            session.camera_pose.target[2],
        });
        camera.set_fov(static_cast<float>(session.camera_pose.fov));
        camera.set_projection(session.camera_pose.projection == "orthographic"
                                  ? spectra::Camera::ProjectionMode::Orthographic
                                  : spectra::Camera::ProjectionMode::Perspective);
        scene_viewport_->set_camera(camera);
        scene_viewport_->set_background_rgba({
            static_cast<float>(session.scene_background_color[0]),
            static_cast<float>(session.scene_background_color[1]),
            static_cast<float>(session.scene_background_color[2]),
            static_cast<float>(session.scene_background_color[3]),
        });
    }

    // Queue the ImGui layout for restoration before the next DockSpace() call.
    // If the session was saved before layout persistence was added, this is
    // empty and apply_default_dock_layout() will run instead.
    if (!session.imgui_ini_data.empty())
    {
        pending_imgui_ini_ = session.imgui_ini_data;
        set_dock_layout_initialized(true);
    }
    else
    {
        request_dock_layout_reset();
    }

    pending_plot_requests_.clear();
    if (subplot_mgr_)
    {
        subplot_mgr_->clear();

        // Grid first; sessions saved before the grid size was tracked may hold
        // a plot below their recorded rows, so the grid grows to fit.
        const int cols = std::max(session.subplot_cols, 1);
        int       rows = std::max(session.subplot_rows, 1);
        for (const auto& e : session.subscriptions)
        {
            if (e.subplot_slot > 0)
                rows = std::max(rows, (e.subplot_slot + cols - 1) / cols);
        }
        for (const auto& e : session.expressions)
        {
            if (e.subplot_slot > 0)
                rows = std::max(rows, (e.subplot_slot + cols - 1) / cols);
        }
        subplot_mgr_->set_grid_size(rows, cols);
        subplot_mgr_->set_x_links_enabled(session.link_x);
    }
    if (plot_mgr_)
        plot_mgr_->clear();
    for (auto& display : displays_)
    {
        if (display)
            display->on_destroy();
    }
    display_activation_state_.clear();
    displays_.clear();
    scene_manager_.clear();

    for (const auto& e : session.subscriptions)
        apply_subscription_entry(e);

    // Computed series and the saved expressions.
    pending_expression_entries_.clear();
    expression_aliases_.clear();
    restore_expression_entries(session.expressions);
    if (expression_editor_ && !session.expression_presets.empty())
    {
        std::vector<ExpressionPreset> presets;
        for (const auto& p : session.expression_presets)
            presets.push_back(ExpressionPreset{p.name, p.expression, p.variables});
        expression_editor_->set_presets(presets);
    }

    // The bag is reopened only when none is open yet (an explicit --bag wins).
    std::error_code bag_ec;
    if (!session.bag_path.empty() && bag_player_ && !bag_player_->is_open()
        && std::filesystem::exists(session.bag_path, bag_ec))
    {
        // The saved layout stays as it is; only the bag comes back.
        open_bag(session.bag_path, /*switch_layout=*/false);
    }

    const DisplayContext context = display_context();
    for (const auto& e : session.displays)
    {
        auto display = display_registry_.create(e.type_id);
        if (!display)
            continue;
        display->set_topic(e.topic);
        display->deserialize_config_blob(e.config_blob);
        display->set_enabled(e.enabled);
        if (display->enabled())
        {
            display->on_enable(context);
            display_activation_state_[display.get()] = true;
        }
        displays_.push_back(std::move(display));
    }
}

SaveResult RosAppShell::save_session(const std::string& path)
{
    if (!session_mgr_)
    {
        SaveResult r;
        r.error = "session manager not initialised";
        return r;
    }
    return session_mgr_->save(capture_session(), path);
}

LoadResult RosAppShell::load_session(const std::string& path)
{
    if (!session_mgr_)
    {
        LoadResult r;
        r.error = "session manager not initialised";
        return r;
    }

    LoadResult lr = session_mgr_->load(path);
    if (lr.ok)
    {
        apply_session(lr.session);
        session_status_msg_   = "Session loaded";
        session_status_timer_ = 3.0f;
    }
    return lr;
}

LoadResult RosAppShell::merge_session(const std::string& path)
{
    if (!session_mgr_)
    {
        LoadResult r;
        r.error = "session manager not initialised";
        return r;
    }

    LoadResult lr = session_mgr_->load(path);
    if (!lr.ok)
        return lr;

    const RosSession current = capture_session();
    const RosSession merged  = merge_sessions(current, lr.session);

    size_t added_subs = 0;
    for (const auto& e : merged.subscriptions)
    {
        const bool existed = std::any_of(current.subscriptions.begin(),
                                         current.subscriptions.end(),
                                         [&](const SubscriptionEntry& existing)
                                         {
                                             return existing.topic == e.topic
                                                    && existing.field_path == e.field_path
                                                    && existing.subplot_slot == e.subplot_slot;
                                         });
        if (!existed)
        {
            apply_subscription_entry(e);
            ++added_subs;
        }
    }

    session_status_msg_   = "Imported " + std::to_string(added_subs) + " plot subscription(s)";
    session_status_timer_ = 3.0f;
    return lr;
}

void RosAppShell::draw_session_save_dialog()
{
#ifdef SPECTRA_USE_IMGUI
    if (!show_session_save_dialog_)
        return;

    ImGui::SetNextWindowSize(ImVec2(520, 130), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));

    bool open = true;
    if (ImGui::Begin("Save Session##g3",
                     &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar))
    {
        ImGui::Text("Path:");
        ImGui::SameLine();

        static char path_buf[512];
        if (ImGui::IsWindowAppearing())
        {
            session_save_path_buf_.copy(path_buf, sizeof(path_buf) - 1);
            path_buf[std::min(session_save_path_buf_.size(), sizeof(path_buf) - 1)] = '\0';
        }

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##session_path", path_buf, sizeof(path_buf));
        session_save_path_buf_ = path_buf;

        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(80, 0)))
        {
            SaveResult sr = save_session(session_save_path_buf_);
            set_status(sr.ok ? "Session saved" : ("Save failed: " + sr.error),
                       3.0f,
                       sr.ok ? StatusSeverity::Success : StatusSeverity::Error);
            if (sr.ok)
                layout_unsaved_ = false;
            show_session_save_dialog_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(80, 0)))
            show_session_save_dialog_ = false;
    }
    ImGui::End();

    if (!open)
        show_session_save_dialog_ = false;
#endif
}

void RosAppShell::draw_session_load_dialog()
{
#ifdef SPECTRA_USE_IMGUI
    if (!show_session_load_dialog_)
        return;

    ImGui::SetNextWindowSize(ImVec2(520, 130), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));

    bool open = true;
    if (ImGui::Begin("Load Session##g3",
                     &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar))
    {
        ImGui::Text("Path:");
        ImGui::SameLine();

        static char load_buf[512];
        if (ImGui::IsWindowAppearing())
        {
            session_save_path_buf_.copy(load_buf, sizeof(load_buf) - 1);
            load_buf[std::min(session_save_path_buf_.size(), sizeof(load_buf) - 1)] = '\0';
        }

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##session_load_path", load_buf, sizeof(load_buf));

        ImGui::Spacing();
        if (ImGui::Button("Load", ImVec2(80, 0)))
        {
            LoadResult lr = load_session(load_buf);
            if (!lr.ok)
            {
                set_status("Load failed: " + lr.error, 3.0f, StatusSeverity::Error);
            }
            show_session_load_dialog_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(80, 0)))
            show_session_load_dialog_ = false;
    }
    ImGui::End();

    if (!open)
        show_session_load_dialog_ = false;
#endif
}

void RosAppShell::draw_session_merge_dialog()
{
#ifdef SPECTRA_USE_IMGUI
    if (!show_session_merge_dialog_)
        return;

    ImGui::SetNextWindowSize(ImVec2(520, 150), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));

    bool open = true;
    if (ImGui::Begin("Import Session##merge",
                     &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar))
    {
        ImGui::TextWrapped(
            "Import plot subscriptions from another session without replacing the current layout.");
        ImGui::Text("Path:");
        ImGui::SameLine();

        static char merge_buf[512];
        if (ImGui::IsWindowAppearing())
        {
            session_save_path_buf_.copy(merge_buf, sizeof(merge_buf) - 1);
            merge_buf[std::min(session_save_path_buf_.size(), sizeof(merge_buf) - 1)] = '\0';
        }

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##session_merge_path", merge_buf, sizeof(merge_buf));

        ImGui::Spacing();
        if (ImGui::Button("Import", ImVec2(80, 0)))
        {
            LoadResult lr = merge_session(merge_buf);
            if (!lr.ok)
            {
                set_status("Import failed: " + lr.error, 3.0f, StatusSeverity::Error);
            }
            show_session_merge_dialog_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(80, 0)))
            show_session_merge_dialog_ = false;
    }
    ImGui::End();

    if (!open)
        show_session_merge_dialog_ = false;
#endif
}

std::string RosAppShell::detect_topic_type(const std::string& topic) const
{
    // An open bag knows the type of its own topics, whether or not they are live.
    if (bag_player_ && bag_player_->is_open())
    {
        for (const auto& info : bag_player_->metadata().topics)
        {
            if (info.name == topic && !info.type.empty())
                return info.type;
        }
    }

    if (discovery_ && discovery_->has_topic(topic))
    {
        const TopicInfo ti = discovery_->topic(topic);
        if (!ti.types.empty())
            return ti.types.front();
    }

    // Do NOT fall back to node_->get_topic_names_and_types() here — that
    // call goes through the DDS graph layer and can block the render thread
    // for hundreds of milliseconds (or indefinitely during discovery).
    // The TopicDiscovery cache is refreshed periodically and is sufficient.

    return {};
}

std::string RosAppShell::default_numeric_field(const std::string& topic,
                                               const std::string& type_hint) const
{
    std::string type_name = type_hint;
    if (type_name.empty())
        type_name = detect_topic_type(topic);

    if (type_name.empty() || !intr_)
        return {};

    auto schema = intr_->introspect(type_name);
    if (!schema)
        return {};

    const auto numeric = schema->numeric_paths();
    if (numeric.empty())
        return {};

    // Well-known message fields first, then the first float that is not
    // header/stamp/covariance bookkeeping or a quaternion.
    std::vector<PlotFieldCandidate> candidates;
    candidates.reserve(numeric.size());
    for (const auto& path : numeric)
    {
        const FieldDescriptor* fd = schema->find_field(path);
        candidates.push_back(PlotFieldCandidate{
            path,
            fd && (fd->type == FieldType::Float32 || fd->type == FieldType::Float64)});
    }
    return pick_default_plot_field(candidates);
}

}   // namespace spectra::adapters::ros2
