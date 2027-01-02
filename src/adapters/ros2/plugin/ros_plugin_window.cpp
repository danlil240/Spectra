#include "ros_plugin_window.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string_view>
#include <utility>

#include "bag_player.hpp"
#include "figure_lines.hpp"
#include "plugin_guard.hpp"
#include "ros2_bridge.hpp"
#include "ros_bag_plots.hpp"
#include "ros_expressions.hpp"
#include "ros_figure_csv.hpp"
#include "ros_plots_panel.hpp"
#include "ros_plugin.hpp"
#include "ros_session.hpp"
#include "ros_topic_provider.hpp"
#include "ros_video_recording.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/dialog_env_guard.hpp"
#include "ui/dialogs/file_dialog.hpp"
#include "ui/commands/shortcut_manager.hpp"
#include "ui/native_dialog_policy.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/workspace/native_plugin.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_docking.hpp"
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
constexpr const char* kExpressionId     = "ros.expression_editor";
constexpr const char* kExpressionTitle  = "Expression Editor";
constexpr const char* kRecordId         = "ros.bag_record";
constexpr const char* kVideoId          = "ros.record_video";
constexpr const char* kRecordTitle      = "Record Bag";
constexpr const char* kReconnectCommand = "ros.reconnect_plots";
constexpr const char* kCsvCommand       = "ros.export_csv";
constexpr const char* kFrameMenu        = "Fixed Frame";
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
        {"Plots", {kPlotsId, kExpressionId}},
        {"3D", {kSceneId, "ros.displays", "ros.inspector", kTfTreeId}},
        {"Tools",
         {"ros.node_graph",
          "ros.param_editor",
          "ros.service_caller",
          "ros.diagnostics",
          "ros.log_viewer",
          kVideoId}},
        {"Bag", {"ros.bag_info", "ros.bag_playback", kRecordId}},
    };
    return sections;
}

std::string panel_command_id(std::string_view panel_id)
{
    // "ros.tf_tree" -> "ros.panel.tf_tree"
    return "ros.panel." + std::string(panel_id.substr(4));
}

// Commands that drive the open bag, next to the keys.
struct BagCommand
{
    const char*             id;
    const char*             label;
    RosBagTransport::Action action;
};
const std::vector<BagCommand>& bag_commands()
{
    using Action = RosBagTransport::Action;
    static const std::vector<BagCommand> all{
        {"ros.bag.play_pause", "Bag: Play / Pause", Action::PlayPause},
        {"ros.bag.start", "Bag: Go to Start", Action::Start},
        {"ros.bag.end", "Bag: Go to End", Action::End},
        {"ros.bag.step_back", "Bag: Step Back", Action::StepBack},
        {"ros.bag.step_forward", "Bag: Step Forward", Action::StepForward},
    };
    return all;
}
constexpr const char* kRecordCommand = "ros.toggle_recording";
constexpr const char* kVideoCommand  = "ros.toggle_video_recording";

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

// The title of a panel in the ROS menu.
std::string panel_title(std::string_view id)
{
    if (const RosPanels::PanelSpec* spec = find_spec(id))
        return spec->title;
    if (id == kExpressionId)
        return kExpressionTitle;
    if (id == kVideoId)
        return "Record Video";
    return id == kRecordId ? kRecordTitle : kPlotsTitle;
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

RosPluginWindow::RosPluginWindow(RosPlugin& plugin, WindowHost& host, const RosSavedState* before)
    : plugin_(plugin), host_(host)
{
    plots_ = std::make_unique<RosLivePlots>(plugin_.core(), plugin_.origin_ns());
    plots_->set_lost_handler([&plugin](uint64_t instance, const RosPlotSpec& spec)
                             { plugin.add_lost_line(instance, spec); });
    plots_->set_wake([&app = plugin_.host()] { app.request_redraw("ROS data"); });
    if (RosPluginBag* bag = plugin_.bag())
        bag_plots_ = std::make_unique<RosBagPlots>(plugin_.core(), *bag);
    plots_panel_ = std::make_unique<RosPlotsPanel>(
        plugin_.core(),
        *plots_,
        RosPlotsPanel::Actions{.figures         = [this] { return all_figures(); },
                               .set_time_source = [this](TimeSource s) { set_time_source(s); },
                               .plot =
                                   [this](const RosPlotSpec& spec) {
                                       with_new_figure(
                                           [this, spec](Figure& fig)
                                           { add_plot(spec, {}, fig.subplot(1, 1, 1)); });
                                   },
                               .changed = [this] { host_.file_settings_changed(); }});
    expressions_ = std::make_unique<RosExpressions>(
        plugin_.core(),
        RosExpressions::Actions{
            .plot = [this](const RosPlotSpec& spec, const std::string& label, int target)
            { return plot_expression(spec, label, target); },
            .plots =
                [this]
            {
                const ui::data_sidebar::PlotTarget now = host_.data_sidebar().current_target();
                Figure* fig = now.axes ? host_.figures().get_figure(now.figure_id) : nullptr;
                return fig ? std::pair(static_cast<int>(fig->axes().size()),
                                       static_cast<int>(now.axes_index) + 1)
                           : std::pair(0, 0);
            },
            .time_source = [this] { return plots_->time_source(); }});
    if (RosRecording* recording = plugin_.recording())
        record_panel_ = std::make_unique<RosRecordPanel>(
            plugin_.core(),
            *recording,
            RosRecordPanel::Actions{[this](const RosRecordingOptions& options)
                                    { return start_recording(options); },
                                    [this] { stop_recording(); },
                                    [this](const std::string& path) { request_open_bag(path); }});
    video_     = std::make_unique<RosVideoRecording>(RosVideoRecording::Actions{
            .size =
            [this](uint32_t& width, uint32_t& height)
        {
            width  = host_.backend().swapchain_width();
            height = host_.backend().swapchain_height();
            return width > 0 && height > 0;
        },
            .grab = [this](uint8_t* rgba, uint32_t width, uint32_t height)
        { return host_.backend().read_window_copy(rgba, width, height); },
            .done =
            [this](bool ok, const std::string& text)
        {
            if (ok)
                host_.toasts().info("Video saved: " + text);
            else
                host_.toasts().error("Video recording", text);
        }});
    transport_ = std::make_unique<RosBagTransport>(
        [this](const Axes& ax) { return bag_plots_ && bag_plots_->shows_bag(ax); });
    panels_ = std::make_unique<RosPanels>(plugin_.core(), *this);
    // Remembered, and off until the user switches it on: it writes to the robot at once.
    panels_->param_editor().set_live_edit(RosSessionManager().load_param_live_edit());
    panels_->param_editor().set_on_live_edit(
        [](bool on)
        {
            if (!RosSessionManager().save_param_live_edit(on))
                SPECTRA_LOG_WARN("ros", "Could not save the choice of Live-edit");
        });
    try
    {
        provider_ = static_cast<RosTopicProvider*>(host_.data_sidebar().add_provider(
            std::make_unique<RosTopicProvider>(plugin_.core(), *plots_, bag_plots_.get())));
        provider_->set_on_first_plot(
            [this](const ui::data_sidebar::PlotTarget& target)
            {
                if (Figure* fig = host_.figures().get_figure(target.figure_id))
                    link_second_plot(*fig);
            });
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
        frame_update_        = host_.add_frame_update(
            [this, &errors](Figure&)
            {
                guarded(errors,
                        "ROS bag playhead",
                        [&]
                        {
                            BagPlayer* player = plugin_.core().bag_player();
                            if (player && player->is_open())
                                transport_->draw(*player, host_.shown_figures());
                            draw_plot_notes();
                        });
            });
        host_.set_binding_provider(
            kPlotBindingScheme,
            [this, &errors](const std::string& uri, Series& series, FigureId figure, uint32_t)
            {
                return guarded_value(errors,
                                     "ROS layout plot",
                                     BindingResult{},
                                     [&] { return resolve_binding(uri, series, figure); });
            });
        // Before those of the window's file: it may be another file by now.
        if (before)
            apply_panels(*before, OpenBag::Stays);
        host_.add_file_settings(
            RosPlugin::kName,
            [this, &errors](AddonSettings::Target target)
            {
                return guarded_value(errors,
                                     "ROS file settings",
                                     std::string(),
                                     [&] { return file_settings(target); });
            },
            [this, &errors](const std::string& text)
            { guarded(errors, "ROS file settings", [&] { restore_file_settings(text); }); });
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
    guarded(errors, "ROS video recording", [&] { video_->stop(); });
    // Nothing of this window is drawn or ticked after this.
    guarded(errors, "ROS detach window", [&] { unregister_all(); });
    // The GPU is idle: the backend frees these once no frame uses them.
    guarded(errors, "ROS detach window", [&] { panels_->release_gpu(host_.backend()); });
    // Subscriptions and listeners go while the executor still runs.
    guarded(errors, "ROS detach window", [&] { panels_->stop(); });
    guarded(errors, "ROS detach window", [&] { panels_.reset(); });
    guarded(errors, "ROS detach window", [&] { bag_plots_.reset(); });
    plots_panel_.reset();
    expressions_.reset();
    record_panel_.reset();
    video_.reset();
    transport_.reset();
    guarded(errors, "ROS detach window", [&] { plots_.reset(); });
}

void RosPluginWindow::register_panels()
{
#ifdef SPECTRA_USE_IMGUI
    using spectra::ui::shell::CallbackPanel;
    using spectra::ui::shell::DockSlot;
    using spectra::ui::shell::PanelInfo;

    PluginErrors& errors   = plugin_.errors();
    auto&         registry = host_.panels();
    // In the ROS application they come before Spectra's own.
    const auto add = [&](std::unique_ptr<spectra::ui::shell::Panel> panel)
    {
        if (plugin_.is_app())
            registry.add_before(std::move(panel), "core.data");
        else
            registry.add(std::move(panel));
    };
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
        info.share           = scene ? 0.5f : spec.share;
        info.rail_label      = spec.rail_label;
        info.default_visible = false;
        auto draw            = spec.draw;
        add(std::make_unique<CallbackPanel>(
            std::move(info),
            [this, &errors, draw, scene](bool* p_open)
            {
                draw_guarded(errors,
                             "ROS panel",
                             [&]
                             {
                                 if (scene)
                                 {
                                     ImGuiWindowClass docked_only =
                                         spectra::ui::shell::PanelDocking::window_class();
                                     docked_only.DockNodeFlagsOverrideSet =
                                         ImGuiDockNodeFlags_NoUndocking;
                                     ImGui::SetNextWindowClass(&docked_only);
                                     // In front of the panels that share its side.
                                     if (raise_scene_frames_ > 0 && --raise_scene_frames_ == 0)
                                         ImGui::SetNextWindowFocus();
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
    add(std::make_unique<CallbackPanel>(
        std::move(plots),
        [this, &errors](bool* p_open)
        { draw_guarded(errors, "ROS panel", [&] { plots_panel_->draw(p_open); }); }));
    panel_ids_.emplace_back(kPlotsId);

    PanelInfo expression;
    expression.id              = kExpressionId;
    expression.title           = kExpressionTitle;
    expression.rail_label      = "Expression";
    expression.category        = "ROS Plots";
    expression.icon            = spectra::ui::Icon::Edit;
    expression.slot            = DockSlot::Bottom;
    expression.default_visible = false;
    add(std::make_unique<CallbackPanel>(
        std::move(expression),
        [this, &errors](bool* p_open)
        { draw_guarded(errors, "ROS panel", [&] { expressions_->draw(p_open); }); }));
    panel_ids_.emplace_back(kExpressionId);

    PanelInfo record;
    record.id              = kRecordId;
    record.title           = kRecordTitle;
    record.category        = "ROS Bag";
    record.icon            = spectra::ui::Icon::Circle;
    record.slot            = DockSlot::Right;
    record.default_visible = false;
    add(std::make_unique<CallbackPanel>(std::move(record),
                                        [this, &errors](bool* p_open)
                                        {
                                            draw_guarded(errors,
                                                         "ROS panel",
                                                         [&]
                                                         {
                                                             if (record_panel_)
                                                                 record_panel_->draw(p_open);
                                                         });
                                        }));
    panel_ids_.emplace_back(kRecordId);

    PanelInfo video;
    video.id              = kVideoId;
    video.title           = "Record Video";
    video.rail_label      = "Video";
    video.category        = "ROS Tools";
    video.icon            = spectra::ui::Icon::Play;
    video.slot            = DockSlot::Right;
    video.default_visible = false;
    add(std::make_unique<CallbackPanel>(
        std::move(video),
        [this, &errors](bool* p_open)
        { draw_guarded(errors, "ROS panel", [&] { video_->draw(p_open); }); }));
    panel_ids_.emplace_back(kVideoId);

    // The displays' own windows (image panels): always drawn, by the window
    // whose images the displays use.
    PanelInfo windows;
    windows.id              = kDisplayWindowsId;
    windows.title           = "ROS Display Windows";
    windows.category        = "ROS 3D / RViz";
    windows.slot            = DockSlot::Floating;
    windows.closable        = false;
    windows.default_visible = true;
    add(std::make_unique<CallbackPanel>(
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
            const std::string label = "Toggle " + panel_title(panel_id);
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
    for (const BagCommand& cmd : bag_commands())
        add_command(cmd.id, cmd.label, [this, action = cmd.action] { run_bag_action(action); });
    add_command(kRecordCommand,
                "Start or Stop Recording a ROS Bag",
                [this]
                {
                    if (const RosRecording* rec = plugin_.recording(); rec && rec->active())
                        stop_recording();
                    else if (const std::string error = start_recording({}); !error.empty())
                        host_.toasts().error("Could not start recording", error);
                });
    add_command(kVideoCommand,
                "Start or Stop Recording a Video of the Window",
                [this] { video_->toggle(); });
    add_command(kReconnectCommand,
                "Reconnect Saved ROS Plots",
                [this] { reconnect_saved_plots(); });
    add_command(kCsvCommand,
                "Export ROS Plots as CSV with ROS Time...",
                [this] { export_csv_dialog(); });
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
            item.label      = panel_title(panel_id);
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
    layouts.label           = "Panel Layout";
    layouts.section_heading = true;
    for (const std::string& layout : ros_layout_names())
    {
        MenuAction item;
        item.label      = layout_title(layout);
        item.command_id = layout_command_id(layout);
        item.on_click   = run(item.command_id);
        layouts.submenu.push_back(std::move(item));
    }
    menu.add(std::move(layouts));
    MenuAction reconnect;
    reconnect.label      = "Reconnect Saved Plots";
    reconnect.command_id = kReconnectCommand;
    reconnect.on_click   = run(reconnect.command_id);
    menu.add(std::move(reconnect));
    MenuAction csv;
    csv.label      = "Export CSV with ROS Time...";
    csv.command_id = kCsvCommand;
    csv.on_click   = run(csv.command_id);
    menu.add(std::move(csv));
    MenuAction frames;
    frames.label   = kFrameMenu;
    frames.cascade = true;
    menu.add(std::move(frames));   // update_frame_menu() fills it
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
        return bag && (bag->is_open() || bag->is_opening());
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
    host_.remove_file_settings(RosPlugin::kName);   // asks for the settings once more
    host_.undo().remove_owned(this);
    host_.set_binding_provider(kPlotBindingScheme, {});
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
    if (frame_update_ != 0)
        host_.remove_frame_update(frame_update_);
    frame_update_ = 0;
    if (own_keys_)
        host_.shortcuts().set_key_gate({});
    own_keys_ = false;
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
    show_bag_opening();
    update_status_segment();
    update_own_keys();
    if (panel_visible(kSceneId))
        plugin_.add_default_display();
    RosRecording* recording = plugin_.recording();
    if (recording)
    {
        const bool finished = recording->take_finished();
        if (const std::string error = recording->take_error(); !error.empty())
            host_.toasts().error("Bag recording", error);
        else if (finished)
            recording_finished(*recording);
    }

    const double now_s = steady_seconds();
    const float  dt    = last_poll_s_ > 0.0
                             ? static_cast<float>(std::clamp(now_s - last_poll_s_, 1.0 / 300.0, 0.25))
                             : 1.0f / 60.0f;
    if (last_poll_s_ > 0.0)
        video_->tick(now_s - last_poll_s_);
    last_poll_s_ = now_s;
    panels_->set_echo_open(panel_visible("ros.topic_echo"));
    panels_->poll(now_s, dt);
    state_tick(now_s);
    update_frame_menu(now_s);
    if (now_s - last_clock_look_s_ > 1.0)
    {
        last_clock_look_s_ = now_s;
        clock_published_   = plugin_.core().bridge()->node()->count_publishers("/clock") > 0;
    }

    resume_lost_lines();
    const std::vector<Figure*> shown = host_.shown_figures();
    const std::vector<Figure*> all   = all_figures();
    if (plots_->origin_ns() == 0)
        plots_->set_origin_ns(plugin_.origin_ns());
    bool fed = plots_->tick(shown, all);
    if (const std::string error = plots_->take_error(); !error.empty())
        set_status(error, true);
    if (bag_plots_)
    {
        std::string error;
        fed = bag_plots_->tick(all, &error) || fed;
        if (!error.empty())
            set_status(error, true);
    }
    if (RosPluginBag* bag = plugin_.bag())
    {
        if (std::string warning = bag->take_warning(); !warning.empty())
        {
            // A sentence, and shown just once: longer than a short note.
            spectra::ui::ToastQueue& toasts = host_.toasts();
            toasts.set_lifetime(toasts.warning("ROS bag", std::move(warning)),
                                spectra::ui::ToastQueue::ERROR_LIFETIME);
        }
    }

    // What this frame showed, for the next process tick.
    // The inspector shows the scene's objects, also from a tab that covers it.
    scene_on_screen_ = panel_visible(kSceneId)
                       && (panels_->scene_canvas_valid() || panel_visible("ros.inspector"));
    tf_tree_visible_ = panel_visible(kTfTreeId);

    const BagPlayer* player = plugin_.core().bag_player();
    if (fed || (player && player->is_open() && player->is_playing())
        || (bag_plots_ && bag_plots_->busy())
        || (plugin_.bag() && (plugin_.bag()->is_opening() || plugin_.bag()->reading_log()))
        || plugin_.core().bag_feed_behind() || (player && player->behind())
        || (recording && (recording->active() || recording->saving())) || video_->active())
        return true;
    return panels_need_frame(now_s);
}

bool RosPluginWindow::panels_need_frame(double now_s)
{
    const bool shown =
        std::ranges::any_of(panel_ids_,
                            [this](const std::string& id)
                            { return id != kDisplayWindowsId && panel_visible(id.c_str()); })
        || (panel_visible(kDisplayWindowsId)
            && std::ranges::any_of(plugin_.core().displays(),
                                   [](const auto& display)
                                   { return display && display->shows_window(); }));
    const bool opened = shown && !panels_shown_;
    panels_shown_     = shown;
    if (!shown)
        return false;

    // At the full rate while something arrives.  Ages, rates and what a worker found also
    // change without, and get a slower one.
    constexpr double kActiveS = 0.5;
    constexpr double kQuietS  = 0.2;
    const uint64_t   activity = plugin_.core().activity() + panels_->activity();
    if (activity != seen_activity_ || opened)
    {
        seen_activity_  = activity;
        active_until_s_ = now_s + kActiveS;
    }
    if (now_s >= active_until_s_ && now_s - last_panel_frame_s_ < kQuietS)
        return false;
    last_panel_frame_s_ = now_s;
    return true;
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
                        Figure* fig = host_.figures().get_figure(id);
                        if (!fig)
                            return;
                        // Live data comes in on the right.
                        if (!plugin_.bag() || !plugin_.bag()->is_open())
                            fig->legend().position = LegendPosition::TopLeft;
                        fn(*fig);
                    });
        });
}

void RosPluginWindow::show_layout(const std::string& name)
{
#ifdef SPECTRA_USE_IMGUI
    std::vector<std::string> shown = ros_layout_panels(name);
    // An open bag keeps its buttons on screen.
    if (plugin_.bag() && plugin_.bag()->is_open()
        && std::find(shown.begin(), shown.end(), "ros.bag_playback") == shown.end())
        shown.push_back("ros.bag_playback");
    // Once the panels of the layout have been docked.
    raise_scene_frames_ = std::find(shown.begin(), shown.end(), kSceneId) != shown.end() ? 3 : 0;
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

    // First, so that the plots show the recording.
    if (RosPluginBag* bag = plugin_.bag(); bag && !cfg.bag.empty())
    {
        bag->start_open(
            cfg.bag,
            [this, alive = std::weak_ptr<int>(alive_)](bool ok, const std::string& error)
            {
                if (!ok && !alive.expired())
                    host_.toasts().error("Could not open the bag", error);
            });
    }
    when_bag_opened([this, cfg] { apply_start_config(cfg); });
}

void RosPluginWindow::apply_start_config(const RosStartConfig& cfg)
{
    const RosPluginBag* bag      = plugin_.bag();
    const bool          bag_open = !cfg.bag.empty() && bag && bag->path() == cfg.bag;

    // A list of topics is the set of plots the user wants; otherwise the last
    // session comes back.
    const bool session =
        !cfg.session.empty()
        && open_session(cfg.session, cfg.bag.empty() ? OpenBag::Replaced : OpenBag::Stays);
    const bool restored = !session && cfg.session.empty() && !cfg.no_restore && cfg.topics.empty()
                          && restore_last_session();
    // Not before the plots of the last session are back.
    when_bag_opened([this] { plugin_.keep_last_session(); });
    if (!session && !cfg.layout.empty())
        show_layout(cfg.layout);
    else if (!session && !restored)
        show_layout(cfg.bag.empty() ? "default" : "bag-review");
    if (cfg.window_s)
        plots_->set_view_seconds(*cfg.window_s, all_figures());
    if (bag_open)
    {
        if (restored)
            bag_opened(cfg.bag);   // the last session may have no bag panel
        else
            set_status("Opened ROS bag " + cfg.bag, false);
        BagPlayer* player = plugin_.core().bag_player();
        if (cfg.bag_rate)
            player->set_rate(*cfg.bag_rate);
        if (cfg.bag_loop)
            player->set_loop(*cfg.bag_loop);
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
            link_time_axes(fig);
        });
}

void RosPluginWindow::plot_or_wait(const std::string& topic, const std::string& field, Axes& ax)
{
    add_plot({.topic = topic, .field = field, .time = plots_->time_source()}, {}, ax);
}

LineSeries* RosPluginWindow::add_plot(const RosPlotSpec& spec,
                                      const std::string& label,
                                      Axes&              ax,
                                      std::string*       error_out)
{
    std::string error;
    LineSeries* line = bag_plots_ && bag_plots_->has(spec)
                           ? bag_plots_->plot(spec, ax, error)
                           : plots_->plot_when_ready(spec, ax, error);
    if (!line && error_out)
        *error_out = error;
    else if (!line)
        host_.toasts().error("Could not plot " + plot_label(spec), error);
    else if (!label.empty())
        line->label(label);
    return line;
}

std::string RosPluginWindow::plot_expression(const RosPlotSpec& spec,
                                             const std::string& label,
                                             int                target)
{
    const ui::data_sidebar::PlotTarget now = host_.data_sidebar().current_target();
    Axes*                              ax  = now.axes;
    if (target >= 1)
    {
        Figure* fig = now.axes ? host_.figures().get_figure(now.figure_id) : nullptr;
        if (!fig || static_cast<size_t>(target) > fig->axes().size())
            return "No such plot.";
        ax = fig->axes_mut()[static_cast<size_t>(target) - 1].get();
    }
    if (target != ExpressionEditor::TARGET_NEW_PLOT && ax)
    {
        std::string error;
        add_plot(spec, label, *ax, &error);
        return error;
    }
    with_new_figure([this, spec, label](Figure& fig)
                    { add_plot(spec, label, fig.subplot(1, 1, 1)); });
    return {};
}

void RosPluginWindow::set_time_source(TimeSource source)
{
    plots_->set_time_source(source, all_figures());
    if (bag_plots_)
        bag_plots_->set_time_source(source, all_figures());
}

void RosPluginWindow::fill_waiting_from_bag()
{
    if (!bag_plots_)
        return;
    for (const RosLivePlots::Waiting& w : plots_->waiting())
    {
        if (!bag_plots_->has(w.spec))
            continue;
        for_each_line(all_figures(),
                      [&](LineSeries& line, Axes& ax)
                      {
                          if (line.instance_id() != w.instance)
                              return;
                          std::string error;
                          if (bag_plots_->fill(line, ax, w.spec, error))
                              plots_->release(w.instance);
                          else
                              set_status(error, true);
                      });
    }
}

RosStatus RosPluginWindow::status() const
{
    const RosCore&    core   = plugin_.core();
    const Ros2Bridge* bridge = core.bridge();
    RosStatus         out;
    out.running = bridge && bridge->state() == BridgeState::Spinning;
    out.node    = node_name(core);
    if (bridge && bridge->node())
        out.domain = bridge->node()->get_node_base_interface()->get_context()->get_domain_id();
    out.sim_time            = bridge && bridge->use_sim_time();
    out.clock_stands        = plots_->clock_stands();
    out.clock_unused        = clock_published_ && !out.sim_time;
    out.waiting             = plots_->waiting().size();
    const auto losses       = plots_->losses();
    out.dropped_samples     = losses.dropped;
    out.late_samples        = losses.late;
    const BagPlayer* player = core.bag_player();
    if (player && player->is_open())
    {
        out.bag         = file_name_of(player->bag_path());
        out.bag_playing = player->is_playing();
        out.playhead_s  = player->playhead_sec();
        out.duration_s  = player->duration_sec();
    }
    if (const RosPluginBag* bag = plugin_.bag(); bag && bag->is_opening())
    {
        out.opening   = file_name_of(bag->opening_path());
        out.opening_s = bag->opening_seconds();
    }
    if (const RosRecording* rec = plugin_.recording(); rec && rec->active())
    {
        out.recording         = true;
        out.recorded_s        = rec->seconds();
        out.recorded_messages = static_cast<size_t>(rec->messages());
        out.recording_dropped = static_cast<size_t>(rec->dropped());
    }
    return out;
}

void RosPluginWindow::update_frame_menu(double now_s)
{
#ifdef SPECTRA_USE_IMGUI
    if (now_s - last_frame_menu_s_ < 0.5)
        return;
    last_frame_menu_s_              = now_s;
    std::vector<std::string> frames = plugin_.core().known_frames();
    frames.insert(frames.begin(), std::string());   // the first root of TF
    if (frames == menu_frames_)
        return;
    menu_frames_ = std::move(frames);
    for (spectra::ui::shell::MenuAction& item : host_.menu_bar().menu(kMenu).items_mut())
    {
        if (item.label != kFrameMenu)
            continue;
        item.submenu.clear();
        for (const std::string& frame : menu_frames_)
        {
            spectra::ui::shell::MenuAction choice;
            choice.label   = frame.empty() ? "Automatic" : frame;
            choice.checked = [this, frame] { return plugin_.core().chosen_fixed_frame() == frame; };
            choice.on_click = [this, frame]
            { guarded(plugin_.errors(), "ROS fixed frame", [&] { set_fixed_frame(frame); }); };
            item.submenu.push_back(std::move(choice));
        }
    }
#else
    (void)now_s;
#endif
}

void RosPluginWindow::set_fixed_frame(const std::string& frame)
{
    plugin_.core().set_fixed_frame(frame);
    host_.file_settings_changed();
}

void RosPluginWindow::export_csv_dialog()
{
    if (!spectra::native_dialogs_enabled())
    {
        set_status("Native file dialogs are disabled", true);
        return;
    }
    const char* home = std::getenv("HOME");
    spectra::ask_save_path_async(
        "Export ROS plots",
        "ros_plots.csv",
        {"*.csv"},
        "CSV files",
        home ? home : "/",
        [this, alive = std::weak_ptr<int>(alive_)](const std::string& path)
        {
            if (!alive.expired() && !path.empty())
                guarded(plugin_.errors(), "ROS CSV export", [&] { export_csv(path); });
        });
}

void RosPluginWindow::export_csv(const std::string& path)
{
    std::vector<RosCsvLine> lines;
    const BagPlayer*        player   = plugin_.core().bag_player();
    Figure*                 active[] = {host_.figures().active_figure()};
    for_each_line(
        active,
        [&](const LineSeries& line, const Axes&)
        {
            const RosPlotSpec* spec = spec_of(line);
            if (!spec || spec->is_xy())
                return;
            const bool from_bag = !plots_->spec_of(line) && player;
            lines.push_back({&line,
                             line.label(),
                             from_bag ? player->metadata().start_time_ns : plugin_.origin_ns()});
        });
    const CsvExportResult csv = ros_lines_csv(lines);
    if (!csv.ok)
        host_.toasts().error("CSV export", csv.error);
    else if (!csv.save_to_file(path))
        host_.toasts().error("CSV export", "Cannot write " + path);
    else
        host_.toasts().success("Exported " + std::to_string(csv.row_count) + " rows", path);
}

void RosPluginWindow::update_status_segment()
{
#ifdef SPECTRA_USE_IMGUI
    const RosPluginBag* bag  = plugin_.bag();
    const RosRecording* rec  = plugin_.recording();
    const bool          want = plugin_.is_app() || (bag && (bag->is_open() || bag->is_opening()))
                      || (rec && rec->active());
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
                             const auto&     t = spectra::ui::theme();
                             const auto&     c = !s.running       ? t.error
                                                 : s.clock_stands ? t.warning
                                                                  : t.text_secondary;
                             ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(c));
                             ImGui::TextUnformatted(ros_status_text(s).c_str());
                             ImGui::PopStyleColor();
                             if (const std::string why = ros_losses_text(s);
                                 !why.empty() && ImGui::IsItemHovered())
                                 ImGui::SetTooltip("%s", why.c_str());
                             if (s.opening.empty())
                                 return;
                             ImGui::SameLine();
                             if (ImGui::SmallButton("Cancel##ros_open_bag"))
                                 request_close_bag();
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

void RosPluginWindow::request_plot_drop(const FieldDragPayload& payload, PlotTarget target)
{
    ui::data_sidebar::DataSidebarModel& sidebar = host_.data_sidebar();
    if (target == PlotTarget::NewSubplot && provider_ && sidebar.has_placer()
        && host_.figures().count() > 0)
    {
        const ui::data_sidebar::PlotResult res =
            sidebar.plot_in(ui::data_sidebar::DataSidebarModel::PlotPlace::NewSubplot,
                            [&](const ui::data_sidebar::PlotTarget& place)
                            {
                                return provider_->plot_topic(payload.topic_name,
                                                             payload.field_path,
                                                             payload.type_name,
                                                             place);
                            });
        set_status(res.message, !res.ok);
        return;
    }
    // Anything else lands in the Data sidebar's target.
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

void RosPluginWindow::request_show_log_time(int64_t stamp_ns)
{
    if (stamp_ns <= 0)
        return;
    double t = 0.0;
    if (BagPlayer* player = plugin_.core().bag_player(); player && player->is_open())
    {
        t = static_cast<double>(stamp_ns - player->metadata().start_time_ns) * 1e-9;
        if (t < 0.0 || t > player->duration_sec())
        {
            set_status("This log message is outside the open bag", false);
            return;
        }
        player->seek(t);
    }
    else
    {
        t = static_cast<double>(stamp_ns - plugin_.origin_ns()) * 1e-9;
    }
    // Plots of the bag, or live ones, that do not show the time move to it.
    bool on_plot = false;
    for (Figure* fig : host_.shown_figures())
    {
        if (!fig)
            continue;
        for (auto& ax : fig->axes_mut())
        {
            if (!ax || !((bag_plots_ && bag_plots_->shows_bag(*ax)) || plots_->has_time(*ax, t)))
                continue;
            on_plot               = true;
            const AxisLimits xl   = ax->x_limits();
            const double     half = 0.5 * (static_cast<double>(xl.max) - xl.min);
            if (t < xl.min || t > xl.max)
                ax->xlim(t - half, t + half);
        }
    }
    if (!on_plot)
        set_status("No plotted data at the time of this log message", false);
}

std::string RosPluginWindow::start_recording(const RosRecordingOptions& options)
{
    RosRecording* recording = plugin_.recording();
    std::string   error;
    if (!recording)
        return "ROS is not running";
    if (!recording->start(options, error))
        return error.empty() ? "unknown error" : error;
    host_.toasts().info("Recording to " + recording->path());
    std::string skipped;
    size_t      count = 0;
    for (const RecordedTopic& topic : recording->topics())
    {
        if (!topic.skipped.empty() && ++count <= 5)
            skipped += topic.name + ": " + topic.skipped + "\n";
    }
    if (count > 0)
        host_.toasts().warning(
            std::to_string(count) + (count == 1 ? " topic is" : " topics are") + " not recorded",
            skipped);
    return {};
}

void RosPluginWindow::recording_finished(const RosRecording& recording)
{
    host_.toasts().success("Recorded " + std::to_string(recording.messages()) + " messages",
                           recording.path());
    if (const std::string silent = silent_topics_text(recording.topics()); !silent.empty())
        host_.toasts().warning("Some topics are empty in the bag", silent);
}

void RosPluginWindow::stop_recording()
{
    RosRecording* recording = plugin_.recording();
    if (recording)
        recording->stop();   // poll() reports the finished bag
}

void RosPluginWindow::run_bag_action(RosBagTransport::Action action)
{
    BagPlayer* player = plugin_.core().bag_player();
    if (!player || !player->is_open())
    {
        set_status("No ROS bag is open", false);
        return;
    }
    transport_->run(action, *player, host_.shown_figures());
}

void RosPluginWindow::update_own_keys()
{
    const RosPluginBag* bag  = plugin_.bag();
    const bool          want = (bag && bag->is_open()) || panels_->param_editor().has_focus();
    if (want == own_keys_)
        return;
    own_keys_ = want;
    if (!want)
    {
        host_.shortcuts().set_key_gate({});
        return;
    }
    // The gate sees the key before its command: no binding changes, so the
    // user's own bindings and the saved ones stay as they are.
    host_.shortcuts().set_key_gate(
        [this](const Shortcut& shortcut, const std::string& command_id)
        {
            if (command_id == "edit.undo" && panels_->param_editor().has_focus())
            {
                guarded(plugin_.errors(), "ROS parameter undo", [&] { undo_parameters(); });
                return false;
            }
            const RosBagTransport::Action action = shortcut.mods == KeyMod::None
                                                       ? RosBagTransport::action_for(command_id)
                                                       : RosBagTransport::Action::None;
            const RosPluginBag*           open   = plugin_.bag();
            if (action == RosBagTransport::Action::None || !open || !open->is_open()
                || !transport_->takes_keys(host_.figures().active_figure()))
                return true;
            guarded(plugin_.errors(), "ROS bag key", [&] { run_bag_action(action); });
            return false;
        });
}

void RosPluginWindow::undo_parameters()
{
    ParamEditorPanel& editor = panels_->param_editor();
    const std::string what   = editor.undo_description();
    if (editor.undo_last())
        host_.toasts().info("Undid on " + editor.target_node(), what);
    else
        host_.toasts().info("No parameter change to undo");
}

bool RosPluginWindow::request_open_bag(const std::string& path)
{
    host_.open_path(path);
    const RosPluginBag* bag = plugin_.bag();
    return bag && (bag->opening_path() == path || bag->path() == path);
}

void RosPluginWindow::request_close_bag()
{
    RosPluginBag* bag = plugin_.bag();
    if (bag && bag->is_opening())
    {
        set_status("Stopped opening " + bag->opening_path(), false);
        bag->cancel_open();
    }
    else if (bag && bag->is_open())
    {
        bag->close();
        set_status("Closed the ROS bag", false);
    }
}

void RosPluginWindow::show_bag_opening()
{
    // Most bags open within a moment: a panel only for the others.
    constexpr double    kSlowS = 0.5;
    const RosPluginBag* bag    = plugin_.bag();
    const bool          slow   = bag && bag->is_opening() && bag->opening_seconds() >= kSlowS;
    if (slow && !std::exchange(bag_opening_shown_, true))
        request_show_panel("ros.bag_playback");
    if (!slow)
        bag_opening_shown_ = false;
    std::string text;
    if (slow)
        text = std::format("Opening {} ({:.0f} s)",
                           file_name_of(bag->opening_path()),
                           std::floor(bag->opening_seconds()));
    panels_->bag_playback().set_opening(std::move(text), [this] { request_close_bag(); });
}

void RosPluginWindow::bag_opened(const std::string& path)
{
    request_show_panel("ros.bag_playback");
    set_status("Opened ROS bag " + path, false);
}

void RosPluginWindow::draw_plot_notes()
{
#ifdef SPECTRA_USE_IMGUI
    for (Figure* fig : host_.shown_figures())
    {
        for (size_t i = 0; fig && i < fig->axes().size(); ++i)
        {
            const Axes* ax   = fig->axes()[i].get();
            std::string text = ax && bag_plots_ ? bag_plots_->loading_text(*ax) : std::string();
            if (text.empty() && ax)
                text = plots_->note(*ax);
            if (text.empty())
                continue;
            const Rect&  vp   = ax->viewport();
            const ImVec2 size = ImGui::CalcTextSize(text.c_str());
            spectra::ui::canvas_overlay_draw_list()->AddText(
                ImVec2(vp.x + (vp.w - size.x) * 0.5f, vp.y + (vp.h - size.y) * 0.5f),
                spectra::ui::to_imu32(spectra::ui::theme().text_secondary),
                text.c_str());
        }
    }
#endif
}

void RosPluginWindow::when_bag_opened(std::function<void()> fn)
{
    RosPluginBag* bag = plugin_.bag();
    if (!bag)
    {
        fn();
        return;
    }
    bag->when_opened(
        [this, alive = std::weak_ptr<int>(alive_), fn = std::move(fn)]
        {
            if (!alive.expired())
                guarded(plugin_.errors(), "ROS bag", fn);
        });
}

void RosPluginWindow::open_bag_dialog(bool folder)
{
    if (!spectra::native_dialogs_enabled())
    {
        host_.toasts().error("Open ROS bag",
                             "File dialogs are switched off here (SPECTRA_NO_NATIVE_DIALOGS). "
                             "Start Spectra with the bag's path instead.");
        return;
    }
    const char*       home  = std::getenv("HOME");
    const std::string start = home ? home : "/";
    auto              open  = [this, alive = std::weak_ptr<int>(alive_)](const std::string& path)
    {
        if (!alive.expired() && !path.empty())
            guarded(plugin_.errors(), "ROS open bag", [&] { request_open_bag(path); });
    };
    if (folder)
        spectra::ask_open_folder_async("Open ROS 2 bag folder", start, std::move(open));
    else
        spectra::ask_open_path_async("Open ROS 2 bag",
                                     {"*.mcap", "*.db3", "*.mcap.zstd", "*.db3.zstd"},
                                     "ROS 2 bag",
                                     start,
                                     std::move(open));
}

bool RosPluginWindow::is_favorite_topic(const std::string& topic) const
{
    return plugin_.favorites().count(topic) != 0;
}

void RosPluginWindow::toggle_favorite_topic(const std::string& topic)
{
    plugin_.toggle_favorite(topic);
}

}   // namespace spectra::adapters::ros2
