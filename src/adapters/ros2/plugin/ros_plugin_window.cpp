#include "ros_plugin_window.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string_view>

#include "default_plot_field.hpp"
#include "message_introspector.hpp"
#include "plugin_guard.hpp"
#include "ros_plugin.hpp"
#include "ros_topic_provider.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/dialog_env_guard.hpp"
#include "ui/native_dialog_policy.hpp"
#include "ui/workspace/native_plugin.hpp"
#include "../../../../third_party/tinyfiledialogs.h"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{

constexpr const char* kSceneId          = "ros.scene_viewport";
constexpr const char* kTfTreeId         = "ros.tf_tree";
constexpr const char* kDisplayWindowsId = "ros.display_windows";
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

std::string node_info_label()
{
    const char* domain = std::getenv("ROS_DOMAIN_ID");
    return std::string("Node /spectra (domain ") + (domain && *domain ? domain : "0") + ")";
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
    plots_  = std::make_unique<RosLivePlots>(plugin_.core(), plugin_.origin_ns());
    panels_ = std::make_unique<RosPanels>(plugin_.core(), *this);
    try
    {
        provider_ = static_cast<RosTopicProvider*>(host_.data_sidebar().add_provider(
            std::make_unique<RosTopicProvider>(plugin_.core(), *plots_)));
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
        drop_target_ = host_.add_canvas_drop_target(
            FieldDragDrop::DRAG_TYPE,
            [this, &errors](const void* data, size_t size, Axes* axes)
            {
                guarded(errors,
                        "ROS field drop",
                        [&]
                        {
                            FieldDragPayload payload;
                            if (FieldDragDrop::parse_payload_bytes(data, size, payload))
                                plot_topic(payload.topic_name, payload.field_path, axes);
                        });
            });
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
            const std::string label = std::string("Toggle ") + (spec ? spec->title : panel_id);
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
            item.label      = spec ? spec->title : panel_id;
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
    info.label   = node_info_label();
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
    scene_callback_ = tick_ = drop_target_ = 0;
}

bool RosPluginWindow::background_tick()
{
    if (!panels_)
        return false;
    plugin_.process_tick();

    const double now_s = steady_seconds();
    const float  dt    = last_poll_s_ > 0.0
                             ? static_cast<float>(std::clamp(now_s - last_poll_s_, 1.0 / 300.0, 0.25))
                             : 1.0f / 60.0f;
    last_poll_s_       = now_s;
    panels_->poll(now_s, dt);

    const std::vector<Figure*> shown = host_.shown_figures();
    const std::vector<Figure*> all   = all_figures();
    const bool                 fed   = plots_->tick(shown, all);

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

void RosPluginWindow::plot_topic(const std::string& topic, std::string field, Axes* axes)
{
    if (field.empty())
    {
        // The topic's most useful numeric field (Imu: linear acceleration, ...).
        std::vector<PlotFieldCandidate> candidates;
        const std::string               type = plugin_.core().topic_type(topic);
        MessageIntrospector*            intr = plugin_.core().introspector();
        if (const auto schema = (intr && !type.empty()) ? intr->introspect(type) : nullptr)
        {
            for (const std::string& path : schema->numeric_paths())
            {
                const FieldDescriptor* fd = schema->find_field(path);
                const bool             floating =
                    fd && (fd->type == FieldType::Float32 || fd->type == FieldType::Float64);
                candidates.push_back({path, floating});
            }
        }
        field = pick_default_plot_field(candidates);
        if (field.empty())
        {
            set_status("No numeric field to plot in " + topic, true);
            return;
        }
    }
    ui::data_sidebar::PlotTarget target = host_.data_sidebar().current_target();
    if (axes)
        target.axes = axes;
    const ui::data_sidebar::PlotResult res =
        provider_ ? provider_->plot_topic_field(topic, field, target)
                  : ui::data_sidebar::PlotResult{false, "ROS is not running"};
    set_status(res.message, !res.ok);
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

void RosPluginWindow::request_plot(const std::string& topic_field, const std::string&)
{
    // "topic" or "topic:field".
    const size_t colon = topic_field.find(':');
    if (colon == std::string::npos)
        plot_topic(topic_field, {}, nullptr);
    else
        plot_topic(topic_field.substr(0, colon), topic_field.substr(colon + 1), nullptr);
}

void RosPluginWindow::request_plot_field(const std::string& topic,
                                         const std::string& field,
                                         const std::string&)
{
    plot_topic(topic, field, nullptr);
}

void RosPluginWindow::request_plot_drop(const FieldDragPayload& payload, PlotTarget)
{
    // Every target lands in the Data sidebar's: the main app has no "new
    // window" or "new subplot" for one live series.
    plot_topic(payload.topic_name, payload.field_path, nullptr);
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
