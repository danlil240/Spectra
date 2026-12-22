#include "ros_plugin_window.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string_view>

#include "bag_player.hpp"
#include "plugin_guard.hpp"
#include "ros2_bridge.hpp"
#include "ros_bag_plots.hpp"
#include "ros_plots_panel.hpp"
#include "ros_plugin.hpp"
#include "ros_session.hpp"
#include "ros_topic_provider.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/dialog_env_guard.hpp"
#include "ui/native_dialog_policy.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/workspace/native_plugin.hpp"
#include "../../../../third_party/tinyfiledialogs.h"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{

constexpr const char* kSceneId          = "ros.scene_viewport";
constexpr const char* kTfTreeId         = "ros.tf_tree";
constexpr const char* kDisplayWindowsId = "ros.display_windows";
constexpr const char* kPlotsId          = "ros.live_plots";
constexpr const char* kPlotsTitle       = "Live Plots";
constexpr const char* kMenu             = "ROS";

// The ROS menu: panel toggles by section, in this order.
struct MenuSection
{
    const char*              heading;
    std::vector<const char*> panel_ids;
};
const std::vector<MenuSection>& menu_sections()
{
    static const std::vector<MenuSection> sections{
        {"Topics", {"ros.topic_list", "ros.topic_echo", "ros.topic_stats"}},
        {"Plots", {kPlotsId}},
        {"3D", {kSceneId, "ros.displays", "ros.inspector", kTfTreeId}},
        {"Tools",
         {"ros.node_graph",
          "ros.param_editor",
          "ros.service_caller",
          "ros.diagnostics",
          "ros.log_viewer"}},
        {"Bag", {"ros.bag_info", "ros.bag_playback"}},
    };
    return sections;
}

std::string panel_command_id(std::string_view panel_id)
{
    // "ros.tf_tree" -> "ros.panel.tf_tree"
    return "ros.panel." + std::string(panel_id.substr(4));
}

const RosPanels::PanelSpec* find_spec(std::string_view id)
{
#ifdef SPECTRA_USE_IMGUI
    for (const auto& spec : RosPanels::panel_specs())
    {
        if (id == spec.id)
            return &spec;
    }
#else
    (void)id;
#endif
    return nullptr;
}

std::string node_name(const RosCore& core)
{
    const Ros2Bridge* bridge = core.bridge();
    return bridge && bridge->node() ? bridge->node()->get_fully_qualified_name() : std::string();
}

std::string node_info_label(const RosCore& core)
{
    const char* domain = std::getenv("ROS_DOMAIN_ID");
    return "Node " + node_name(core) + " (domain " + (domain && *domain ? domain : "0") + ")";
}

// The last part of a path, also of a folder given as "dir/".
std::string file_name_of(const std::string& path)
{
    std::filesystem::path p(path);
    if (!p.has_filename())
        p = p.parent_path();
    const std::string name = p.filename().string();
    return name.empty() ? path : name;
}

std::string layout_command_id(const std::string& layout)
{
    return "ros.layout." + layout;
}

// "bag-review" -> "Bag Review"
std::string layout_title(std::string name)
{
    if (name == "rviz")
        return "RViz";
    if (name == "rviz-plot")
        return "RViz and Plots";
    bool start = true;
    for (char& c : name)
    {
        if (c == '-')
            c = ' ';
        else if (start)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        start = c == ' ';
    }
    return name;
}

double steady_seconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

#ifdef SPECTRA_USE_IMGUI
// Draws through `fn` inside the exception boundary.  An exception thrown
// between ImGui::Begin and End would leave ImGui's stacks unbalanced, so they
// are put back as they were before the call.
template <class Fn>
void draw_guarded(PluginErrors& errors, const char* where, Fn&& fn)
{
    ImGuiErrorRecoveryState state;
    ImGui::ErrorRecoveryStoreState(&state);
    if (!guarded(errors, where, fn))
    {
        ImGuiIO&   io                      = ImGui::GetIO();
        const bool assert_was              = io.ConfigErrorRecoveryEnableAssert;
        io.ConfigErrorRecoveryEnableAssert = false;
        ImGui::ErrorRecoveryTryToRecoverState(&state);
        io.ConfigErrorRecoveryEnableAssert = assert_was;
    }
}
#endif

}   // namespace

RosPluginWindow::RosPluginWindow(RosPlugin& plugin, WindowHost& host) : plugin_(plugin), host_(host)
{
    plots_ = std::make_unique<RosLivePlots>(plugin_.core(), plugin_.origin_ns());
    if (RosPluginBag* bag = plugin_.bag())
        bag_plots_ = std::make_unique<RosBagPlots>(plugin_.core(), *bag);
    plots_panel_ = std::make_unique<RosPlotsPanel>(*plots_, [this] { return all_figures(); });
    panels_      = std::make_unique<RosPanels>(plugin_.core(), *this);
    try
    {
        provider_ = static_cast<RosTopicProvider*>(host_.data_sidebar().add_provider(
            std::make_unique<RosTopicProvider>(plugin_.core(), *plots_, bag_plots_.get())));
        if (RosPluginBag* bag = plugin_.bag())
            bag->add_window(*panels_);
        register_panels();
        register_commands_and_menu();
        PluginErrors& errors = plugin_.errors();
        scene_callback_      = host_.add_scene_render_callback(
            [this, &errors](Renderer& renderer)
            { guarded(errors, "ROS 3D scene", [&] { render_scene(renderer); }); });
        tick_ = host_.add_background_tick(
            [this, &errors] {
                return guarded_value(errors,
                                     "ROS panels",
                                     false,
                                     [&] { return background_tick(); });
            });
        auto drop = [this, &errors](const void* data, size_t size, Axes* axes)
        {
            guarded(
                errors,
                "ROS field drop",
                [&]
                {
                    FieldDragPayload payload;
                    if (FieldDragDrop::parse_payload_bytes(data, size, payload))
                        plot_topic(payload.topic_name, payload.field_path, payload.type_name, axes);
                });
        };
        drop_target_         = host_.add_canvas_drop_target(FieldDragDrop::DRAG_TYPE, drop);
        welcome_drop_target_ = host_.add_welcome_drop_target(FieldDragDrop::DRAG_TYPE,
                                                             [drop](const void* data, size_t size)
                                                             { drop(data, size, nullptr); });
        if (plugin_.is_app())
        {
            host_.set_app_identity("Spectra ROS",
                                   [this, &errors]
                                   {
                                       return guarded_value(errors,
                                                            "ROS window title",
                                                            std::string(),
                                                            [&] { return document_name(); });
                                   });
            start_ = plugin_.take_start();
        }
        if (const RosPluginBag* bag = plugin_.bag())
            bag_generation_ = bag->generation();
        update_status_segment();
    }
    catch (...)
    {
        unregister_all();
        throw;
    }
}

RosPluginWindow::~RosPluginWindow()
{
    PluginErrors& errors = plugin_.errors();
    // Nothing of this window is drawn or ticked after this.
    guarded(errors, "ROS detach window", [&] { unregister_all(); });
    // The GPU is idle: the backend frees these once no frame uses them.
    guarded(errors, "ROS detach window", [&] { panels_->release_gpu(host_.backend()); });
    // Subscriptions and listeners go while the executor still runs.
    guarded(errors, "ROS detach window", [&] { panels_->stop(); });
    guarded(errors, "ROS detach window", [&] { panels_.reset(); });
    guarded(errors, "ROS detach window", [&] { bag_plots_.reset(); });
    plots_panel_.reset();
    guarded(errors, "ROS detach window", [&] { plots_.reset(); });
}

std::vector<std::string> RosPluginWindow::command_ids()
{
    std::vector<std::string> ids;
    for (const MenuSection& section : menu_sections())
    {
        for (const char* id : section.panel_ids)
            ids.push_back(panel_command_id(id));
    }
    for (const std::string& layout : ros_layout_names())
        ids.push_back(layout_command_id(layout));
    ids.push_back("ros.open_bag");
    ids.push_back("ros.open_bag_folder");
    ids.push_back("ros.close_bag");
    return ids;
}

void RosPluginWindow::register_panels()
{
#ifdef SPECTRA_USE_IMGUI
    using spectra::ui::shell::CallbackPanel;
    using spectra::ui::shell::DockSlot;
    using spectra::ui::shell::PanelInfo;

    PluginErrors& errors   = plugin_.errors();
    auto&         registry = host_.panels();
    for (const RosPanels::PanelSpec& spec : RosPanels::panel_specs())
    {
        const bool scene = std::string_view(spec.id) == kSceneId;
        PanelInfo  info;
        info.id       = spec.id;
        info.title    = spec.title;
        info.category = std::string("ROS ") + spec.category;
        info.icon     = spec.icon;
        // The scene is drawn under the UI: it stays docked, on the right.
        info.slot            = scene ? DockSlot::Right : spec.slot;
        info.default_visible = false;
        auto draw            = spec.draw;
        registry.add(std::make_unique<CallbackPanel>(
            std::move(info),
            [this, &errors, draw, scene](bool* p_open)
            {
                draw_guarded(errors,
                             "ROS panel",
                             [&]
                             {
                                 if (scene)
                                 {
                                     ImGuiWindowClass docked_only;
                                     docked_only.DockNodeFlagsOverrideSet =
                                         ImGuiDockNodeFlags_NoUndocking;
                                     ImGui::SetNextWindowClass(&docked_only);
                                 }
                                 (panels_.get()->*draw)(p_open);
                             });
            }));
        panel_ids_.emplace_back(spec.id);
    }

    PanelInfo plots;
    plots.id              = kPlotsId;
    plots.title           = kPlotsTitle;
    plots.category        = "ROS Plots";
    plots.icon            = spectra::ui::Icon::ChartLine;
    plots.slot            = DockSlot::Right;
    plots.default_visible = false;
    registry.add(std::make_unique<CallbackPanel>(
        std::move(plots),
        [this, &errors](bool* p_open)
        { draw_guarded(errors, "ROS panel", [&] { plots_panel_->draw(p_open); }); }));
    panel_ids_.emplace_back(kPlotsId);

    // The displays' own windows (image panels): always drawn, by the window
    // whose images the displays use.
    PanelInfo windows;
    windows.id              = kDisplayWindowsId;
    windows.title           = "ROS Display Windows";
    windows.category        = "ROS 3D / RViz";
    windows.slot            = DockSlot::Floating;
    windows.closable        = false;
    windows.default_visible = true;
    registry.add(std::make_unique<CallbackPanel>(
        std::move(windows),
        [this, &errors](bool*)
        {
            if (plugin_.scene_owner() != this)
                return;
            draw_guarded(errors, "ROS display windows", [&] { panels_->draw_display_windows(); });
        }));
    panel_ids_.emplace_back(kDisplayWindowsId);
#endif
}

void RosPluginWindow::register_commands_and_menu()
{
    PluginErrors&    errors   = plugin_.errors();
    CommandRegistry& commands = host_.commands();

    auto add_command = [&](const std::string& id, const std::string& label, auto fn)
    {
        commands.register_command(
            id,
            label,
            [&errors, fn, where = "ROS command " + id] { guarded(errors, where.c_str(), fn); },
            "",
            "ROS");
        command_ids_.push_back(id);
    };

    for (const MenuSection& section : menu_sections())
    {
        for (const char* panel_id : section.panel_ids)
        {
            const RosPanels::PanelSpec* spec = find_spec(panel_id);
            const std::string label = std::string("Toggle ") + (spec ? spec->title : kPlotsTitle);
            add_command(panel_command_id(panel_id),
                        label,
                        [this, id = std::string(panel_id)]
                        {
#ifdef SPECTRA_USE_IMGUI
                            host_.panels().toggle(id);
#endif
                        });
        }
    }
    for (const std::string& layout : ros_layout_names())
        add_command(layout_command_id(layout),
                    "Panel Layout: " + layout_title(layout),
                    [this, layout] { show_layout(layout); });
    add_command("ros.open_bag", "Open ROS Bag...", [this] { open_bag_dialog(false); });
    add_command("ros.open_bag_folder", "Open ROS Bag Folder...", [this] { open_bag_dialog(true); });
    add_command("ros.close_bag", "Close ROS Bag", [this] { request_close_bag(); });

#ifdef SPECTRA_USE_IMGUI
    using spectra::ui::shell::MenuAction;
    spectra::ui::shell::Menu& menu = host_.menu_bar().menu(kMenu);
    auto                      run  = [this](const std::string& id)
    { return [this, id] { host_.commands().execute(id); }; };

    for (const MenuSection& section : menu_sections())
    {
        MenuAction group;
        group.label           = section.heading;
        group.section_heading = true;
        for (const char* panel_id : section.panel_ids)
        {
            const RosPanels::PanelSpec* spec = find_spec(panel_id);
            MenuAction                  item;
            item.label      = spec ? spec->title : kPlotsTitle;
            item.command_id = panel_command_id(panel_id);
            item.icon       = spec ? static_cast<uint16_t>(spec->icon) : 0;
            item.on_click   = run(item.command_id);
            item.checked    = [this, id = std::string(panel_id)]
            {
                return guarded_value(plugin_.errors(),
                                     "ROS menu",
                                     false,
                                     [&] { return panel_visible(id.c_str()); });
            };
            group.submenu.push_back(std::move(item));
        }
        menu.add(std::move(group));
    }
    MenuAction layouts;
    layouts.label = "Panel Layout";
    for (const std::string& layout : ros_layout_names())
    {
        MenuAction item;
        item.label      = layout_title(layout);
        item.command_id = layout_command_id(layout);
        item.on_click   = run(item.command_id);
        layouts.submenu.push_back(std::move(item));
    }
    menu.add(std::move(layouts));
    menu.add_separator();

    MenuAction open_bag;
    open_bag.label      = "Open Bag...";
    open_bag.command_id = "ros.open_bag";
    open_bag.on_click   = run(open_bag.command_id);
    menu.add(std::move(open_bag));

    MenuAction open_folder;
    open_folder.label      = "Open Bag Folder...";
    open_folder.command_id = "ros.open_bag_folder";
    open_folder.on_click   = run(open_folder.command_id);
    menu.add(std::move(open_folder));

    MenuAction close_bag;
    close_bag.label      = "Close Bag";
    close_bag.command_id = "ros.close_bag";
    close_bag.on_click   = run(close_bag.command_id);
    close_bag.enabled    = [this]
    {
        const RosPluginBag* bag = plugin_.bag();
        return bag && bag->is_open();
    };
    menu.add(std::move(close_bag));
    menu.add_separator();

    MenuAction info;
    info.label   = node_info_label(plugin_.core());
    info.enabled = [] { return false; };
    menu.add(std::move(info));
#endif
}

void RosPluginWindow::unregister_all()
{
#ifdef SPECTRA_USE_IMGUI
    host_.menu_bar().remove_menu(kMenu);
    for (const std::string& id : panel_ids_)
        host_.panels().remove(id);
#endif
    panel_ids_.clear();
    if (RosPluginBag* bag = plugin_.bag(); bag && panels_)
        bag->remove_window(*panels_);
    if (provider_)
        host_.data_sidebar().remove_provider(provider_);
    provider_ = nullptr;
    for (const std::string& id : command_ids_)
        host_.commands().unregister_command(id);
    command_ids_.clear();
    if (scene_callback_ != 0)
        host_.remove_scene_render_callback(scene_callback_);
    if (tick_ != 0)
        host_.remove_background_tick(tick_);
    if (drop_target_ != 0)
        host_.remove_canvas_drop_target(drop_target_);
    if (welcome_drop_target_ != 0)
        host_.remove_welcome_drop_target(welcome_drop_target_);
    if (status_segment_ != 0)
        host_.remove_status_segment(status_segment_);
    if (plugin_.is_app())
        host_.set_app_identity({}, {});
    scene_callback_ = tick_ = drop_target_ = welcome_drop_target_ = status_segment_ = 0;
}

bool RosPluginWindow::background_tick()
{
    if (!panels_)
        return false;
    plugin_.process_tick();
    if (start_)
    {
        const RosStartArgs start = std::move(*start_);
        start_.reset();
        apply_start(start);
    }
    if (const RosPluginBag* bag = plugin_.bag(); bag && bag->generation() != bag_generation_)
    {
        bag_generation_ = bag->generation();
        fill_waiting_from_bag();
    }
    update_status_segment();

    const double now_s = steady_seconds();
    const float  dt    = last_poll_s_ > 0.0
                             ? static_cast<float>(std::clamp(now_s - last_poll_s_, 1.0 / 300.0, 0.25))
                             : 1.0f / 60.0f;
    last_poll_s_       = now_s;
    panels_->poll(now_s, dt);

    const std::vector<Figure*> shown = host_.shown_figures();
    const std::vector<Figure*> all   = all_figures();
    bool                       fed   = plots_->tick(shown, all);
    if (const std::string error = plots_->take_error(); !error.empty())
        set_status(error, true);
    if (bag_plots_)
    {
        std::string error;
        fed = bag_plots_->tick(all, &error) || fed;
        if (!error.empty())
            set_status(error, true);
    }

    // What this frame showed, for the next process tick.
    scene_on_screen_ = panel_visible(kSceneId) && panels_->scene_canvas_valid();
    tf_tree_visible_ = panel_visible(kTfTreeId);

    if (fed)
        return true;
    for (const std::string& id : panel_ids_)
    {
        if (id != kDisplayWindowsId && panel_visible(id.c_str()))
            return true;
    }
    return false;
}

std::vector<Figure*> RosPluginWindow::all_figures()
{
    std::vector<Figure*> out;
    FigureManager&       figures = host_.figures();
    for (const FigureId id : figures.figure_ids())
    {
        if (Figure* fig = figures.get_figure(id))
            out.push_back(fig);
    }
    return out;
}

void RosPluginWindow::plot_topic(const std::string& topic,
                                 const std::string& field,
                                 const std::string& type_hint,
                                 Axes*              axes)
{
    ui::data_sidebar::PlotTarget target = host_.data_sidebar().current_target();
    if (axes)
        target.axes = axes;
    if (!target.axes && host_.figures().count() == 0)
    {
        with_new_figure(
            [this, topic, field, type_hint](Figure& fig)
            {
                fig.subplot(1, 1, 1);
                plot_topic(topic, field, type_hint, &fig.subplot(1, 1, 1));
            });
        return;
    }
    const ui::data_sidebar::PlotResult res =
        provider_ ? provider_->plot_topic(topic, field, type_hint, target)
                  : ui::data_sidebar::PlotResult{false, "ROS is not running"};
    set_status(res.message, !res.ok);
}

void RosPluginWindow::with_new_figure(std::function<void(Figure&)> fn)
{
    host_.figures().queue_create(
        [this, alive = std::weak_ptr<int>(alive_), fn = std::move(fn)](FigureId id)
        {
            if (alive.expired())
                return;
            guarded(plugin_.errors(),
                    "ROS new figure",
                    [&]
                    {
                        if (Figure* fig = host_.figures().get_figure(id))
                            fn(*fig);
                    });
        });
}

void RosPluginWindow::show_layout(const std::string& name)
{
#ifdef SPECTRA_USE_IMGUI
    const std::vector<std::string> shown = ros_layout_panels(name);
    for (const std::string& id : panel_ids_)
    {
        if (id != kDisplayWindowsId)
            host_.panels().set_visible(id,
                                       std::find(shown.begin(), shown.end(), id) != shown.end());
    }
#else
    (void)name;
#endif
}

void RosPluginWindow::apply_start(const RosStartArgs& start)
{
    const RosStartConfig& cfg = start.config;
    if (!start.error.empty())
        host_.toasts().error("ROS start options", start.error);
    if (cfg.window_s)
        plots_->set_view_seconds(*cfg.window_s, all_figures());

    // A session brings its own panels.
    if (cfg.session.empty() || !open_session(cfg.session, cfg.window_s))
    {
        if (!cfg.layout.empty())
            show_layout(cfg.layout);
        else
            show_layout(cfg.bag.empty() ? "default" : "bag-review");
    }

    // Before the plots, so that they show the recording.
    if (!cfg.bag.empty())
    {
        std::string   error;
        RosPluginBag* bag = plugin_.bag();
        if (!bag || !bag->open(cfg.bag, error))
            host_.toasts().error("Could not open the bag", error);
        else
        {
            BagPlayer* player = plugin_.core().bag_player();
            if (cfg.bag_rate)
                player->set_rate(*cfg.bag_rate);
            if (cfg.bag_loop)
                player->set_loop(*cfg.bag_loop);
            set_status("Opened ROS bag " + cfg.bag, false);
        }
    }

    if (cfg.topics.empty() && cfg.rows * cfg.cols == 1)
        return;
    with_new_figure(
        [this, cfg](Figure& fig)
        {
            const int cells = cfg.rows * cfg.cols;
            for (int i = 1; i <= cells; ++i)
                fig.subplot(cfg.rows, cfg.cols, i);
            for (size_t i = 0; i < cfg.topics.size(); ++i)
            {
                const std::string& arg   = cfg.topics[i];
                const size_t       colon = arg.find(':');
                const int          cell  = static_cast<int>(i % static_cast<size_t>(cells)) + 1;
                plot_or_wait(arg.substr(0, colon),
                             colon == std::string::npos ? std::string() : arg.substr(colon + 1),
                             fig.subplot(cfg.rows, cfg.cols, cell));
            }
        });
}

bool RosPluginWindow::open_session(const std::string& path, std::optional<double> window_s)
{
    LoadResult file = RosSessionManager().read_session(path);
    if (!file.ok)
    {
        host_.toasts().error("Could not open the session", file.error);
        return false;
    }
    if (window_s)
        file.session.time_window_s = *window_s;
    apply_session(file.session);
    session_path_ = path;
    return true;
}

void RosPluginWindow::apply_session(const RosSession& session)
{
#ifdef SPECTRA_USE_IMGUI
    for (const std::string& id : panel_ids_)
    {
        if (id != kDisplayWindowsId)
            host_.panels().set_visible(id, session.panels.visible(id));
    }
#endif
    plots_->set_view_seconds(session.time_window_s, all_figures());
    plots_->set_history_seconds(
        session.pruning_enabled
            ? std::max(kDefaultHistorySeconds, session.time_window_s + session.prune_buffer_s)
            : 0.0);
    if (session.subscriptions.empty())
        return;
    with_new_figure(
        [this, session](Figure& fig)
        {
            const int rows = std::clamp(session.subplot_rows, 1, kMaxGridCells);
            const int cols = std::clamp(session.subplot_cols, 1, kMaxGridCells);
            for (int i = 1; i <= rows * cols; ++i)
                fig.subplot(rows, cols, i);
            for (const SubscriptionEntry& entry : session.subscriptions)
            {
                const int cell = std::clamp(entry.subplot_slot, 1, rows * cols);
                plot_or_wait(entry.topic, entry.field_path, fig.subplot(rows, cols, cell));
            }
        });
}

void RosPluginWindow::plot_or_wait(const std::string& topic, const std::string& field, Axes& ax)
{
    std::string error;
    const bool  in_bag = bag_plots_ && !bag_plots_->topic_type(topic).empty();
    if (in_bag ? !bag_plots_->plot(topic, field, ax, error)
               : !plots_->plot_when_ready(topic, field, ax, error))
        host_.toasts().error("Could not plot " + topic, error);
}

void RosPluginWindow::fill_waiting_from_bag()
{
    if (!bag_plots_)
        return;
    for (const RosLivePlots::Waiting& w : plots_->waiting())
    {
        if (bag_plots_->topic_type(w.topic).empty())
            continue;
        for (Figure* fig : all_figures())
        {
            for (auto& ax : fig->axes_mut())
            {
                if (!ax)
                    continue;
                for (const auto& s : ax->series())
                {
                    auto* line = dynamic_cast<LineSeries*>(s.get());
                    if (!line || line->instance_id() != w.instance)
                        continue;
                    std::string error;
                    if (bag_plots_->fill(*line, *ax, w.topic, w.field, error))
                        plots_->release(w.instance);
                    else
                        set_status(error, true);
                }
            }
        }
    }
}

RosStatus RosPluginWindow::status() const
{
    const RosCore&    core   = plugin_.core();
    const Ros2Bridge* bridge = core.bridge();
    RosStatus         out;
    out.running             = bridge && bridge->state() == BridgeState::Spinning;
    out.node                = node_name(core);
    out.sim_time            = bridge && bridge->use_sim_time();
    out.waiting             = plots_->waiting().size();
    const BagPlayer* player = core.bag_player();
    if (player && player->is_open())
    {
        out.bag         = file_name_of(player->bag_path());
        out.bag_playing = player->is_playing();
        out.playhead_s  = player->playhead_sec();
        out.duration_s  = player->duration_sec();
    }
    return out;
}

void RosPluginWindow::update_status_segment()
{
#ifdef SPECTRA_USE_IMGUI
    const RosPluginBag* bag  = plugin_.bag();
    const bool          want = plugin_.is_app() || (bag && bag->is_open());
    if (want == (status_segment_ != 0))
        return;
    if (!want)
    {
        host_.remove_status_segment(status_segment_);
        status_segment_ = 0;
        return;
    }
    status_segment_ = host_.add_status_segment(
        [this]
        {
            draw_guarded(plugin_.errors(),
                         "ROS status",
                         [&]
                         {
                             const RosStatus s = status();
                             const auto&     c = s.running ? spectra::ui::theme().text_secondary
                                                           : spectra::ui::theme().error;
                             ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(c));
                             ImGui::TextUnformatted(ros_status_text(s).c_str());
                             ImGui::PopStyleColor();
                         });
        });
#endif
}

std::string RosPluginWindow::document_name() const
{
    if (!session_path_.empty())
        return file_name_of(session_path_);
    const RosPluginBag* bag = plugin_.bag();
    return bag && bag->is_open() ? file_name_of(bag->path()) : std::string();
}

void RosPluginWindow::render_scene(Renderer& renderer)
{
    if (panels_)
        panels_->render_scene(renderer, panel_visible(kSceneId));
}

bool RosPluginWindow::panel_visible(const char* id) const
{
#ifdef SPECTRA_USE_IMGUI
    const auto* panel = host_.panels().find(id);
    return panel && panel->visible();
#else
    (void)id;
    return false;
#endif
}

void RosPluginWindow::set_status(const std::string& message, bool error)
{
    host_.data_sidebar().set_status(message, error);
}

void RosPluginWindow::request_select_topic(const std::string& topic, const std::string& type_hint)
{
    std::string type = type_hint;
    if (type.empty())
        type = plugin_.core().topic_type(topic);
    panels_->show_topic(topic, type);
}

void RosPluginWindow::request_plot(const std::string& topic_field, const std::string& type_hint)
{
    // "topic" or "topic:field".
    const size_t colon = topic_field.find(':');
    if (colon == std::string::npos)
        plot_topic(topic_field, {}, type_hint, nullptr);
    else
        plot_topic(topic_field.substr(0, colon), topic_field.substr(colon + 1), type_hint, nullptr);
}

void RosPluginWindow::request_plot_field(const std::string& topic,
                                         const std::string& field,
                                         const std::string& type)
{
    plot_topic(topic, field, type, nullptr);
}

void RosPluginWindow::request_plot_drop(const FieldDragPayload& payload, PlotTarget)
{
    // Every target lands in the Data sidebar's: the main app has no "new
    // window" or "new subplot" for one live series.
    plot_topic(payload.topic_name, payload.field_path, payload.type_name, nullptr);
}

void RosPluginWindow::request_show_panel(const char* id)
{
#ifdef SPECTRA_USE_IMGUI
    host_.panels().set_visible(id, true);
#else
    (void)id;
#endif
}

void RosPluginWindow::request_show_log_time(int64_t) {}

bool RosPluginWindow::request_open_bag(const std::string& path)
{
    host_.open_path(path);
    const RosPluginBag* bag = plugin_.bag();
    return bag && bag->is_open() && bag->path() == path;
}

void RosPluginWindow::request_close_bag()
{
    if (RosPluginBag* bag = plugin_.bag(); bag && bag->is_open())
    {
        bag->close();
        set_status("Closed the ROS bag", false);
    }
}

void RosPluginWindow::bag_opened(const std::string& path)
{
    request_show_panel("ros.bag_playback");
    set_status("Opened ROS bag " + path, false);
}

void RosPluginWindow::open_bag_dialog(bool folder)
{
    if (!spectra::native_dialogs_enabled())
    {
        set_status("Native file dialogs are disabled; open the bag with File > Open", true);
        return;
    }
    spectra::DialogEnvGuard env_guard;
    const char*             home         = std::getenv("HOME");
    const std::string       default_path = home ? std::string(home) + "/" : "/";
    const char*             chosen       = nullptr;
    if (folder)
        chosen = tinyfd_selectFolderDialog("Open ROS 2 bag folder", default_path.c_str());
    else
    {
        const char* patterns[] = {"*.mcap", "*.db3"};
        chosen                 = tinyfd_openFileDialog("Open ROS 2 bag",
                                       default_path.c_str(),
                                       2,
                                       patterns,
                                       "ROS 2 bag (*.mcap, *.db3)",
                                       0);
    }
    if (chosen && *chosen)
        request_open_bag(chosen);
}

bool RosPluginWindow::is_favorite_topic(const std::string& topic) const
{
    return favorites_.count(topic) != 0;
}

void RosPluginWindow::toggle_favorite_topic(const std::string& topic)
{
    if (!favorites_.erase(topic))
        favorites_.insert(topic);
}

}   // namespace spectra::adapters::ros2
