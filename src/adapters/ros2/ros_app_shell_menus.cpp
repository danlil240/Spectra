#include "ros_app_shell.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <unordered_set>
#include <vector>

#include "bag_status_text.hpp"
#include "scene/scene_manager.hpp"
#include "ui/bag_info_panel.hpp"
#include "ui/tf_tree_panel.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <cinttypes>
    #ifdef IMGUI_HAS_DOCK
        #include <imgui_internal.h>
    #endif
    #include "../../../third_party/tinyfiledialogs.h"
    #include "../../ui/dialog_env_guard.hpp"
    #include "../../ui/native_dialog_policy.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/shell/app_menu_skeleton.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/nav_rail.hpp"
    #include "ui/shell/status_bar.hpp"
    #include "ui/theme/icons.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{

std::string normalize_frame_label(const std::string& frame)
{
    if (!frame.empty() && frame.front() == '/')
        return frame.substr(1);
    return frame;
}

spectra::ui::shell::MenuAction make_menu_action(std::string           label,
                                                std::function<void()> on_click,
                                                std::string           shortcut = {},
                                                std::function<bool()> enabled  = {},
                                                std::function<bool()> checked  = {})
{
    spectra::ui::shell::MenuAction action;
    action.label    = std::move(label);
    action.shortcut = std::move(shortcut);
    action.on_click = std::move(on_click);
    if (enabled)
        action.enabled = std::move(enabled);
    if (checked)
        action.checked = std::move(checked);
    return action;
}

std::vector<std::string> collect_known_fixed_frames(const TfTreePanel*  tf_tree_panel,
                                                    const SceneManager& scene_manager,
                                                    const std::string&  current_fixed_frame)
{
    std::unordered_set<std::string> seen;
    std::vector<std::string>        frames;

    auto add_frame = [&](const std::string& frame)
    {
        const std::string normalized = normalize_frame_label(frame);
        if (normalized.empty())
            return;
        if (seen.insert(normalized).second)
            frames.push_back(normalized);
    };

    if (tf_tree_panel)
    {
        for (const auto& frame : tf_tree_panel->buffer().all_frames())
            add_frame(frame);
    }

    for (const auto& entity : scene_manager.entities())
        add_frame(entity.frame_id);

    add_frame(current_fixed_frame);

    std::sort(frames.begin(), frames.end());
    return frames;
}

}   // namespace

#ifdef SPECTRA_USE_IMGUI
void RosAppShell::open_bag_with_dialog(bool folder)
{
    if (!spectra::native_dialogs_enabled())
    {
        set_status("Native file dialogs are disabled; pass a bag path instead",
                   3.0f,
                   StatusSeverity::Warning);
        return;
    }

    spectra::DialogEnvGuard env_guard;
    const char*             home         = std::getenv("HOME");
    const std::string       default_path = home ? std::string(home) + "/" : "/";
    const char*             chosen       = nullptr;
    if (folder)
    {
        chosen = tinyfd_selectFolderDialog("Open ROS 2 bag folder", default_path.c_str());
    }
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
        open_bag(chosen);
}

void RosAppShell::sync_recent_bags_menu()
{
    if (!menu_bar_.has_menu("File"))
        return;

    std::vector<spectra::ui::shell::MenuAction> items;
    const std::vector<std::string>              bags =
        session_mgr_ ? session_mgr_->load_recent_bags() : std::vector<std::string>{};
    if (bags.empty())
    {
        items.push_back({.label = "No Recent Bags", .enabled = []() { return false; }});
    }
    else
    {
        for (const std::string& path : bags)
        {
            const std::filesystem::path p(path);
            std::string                 label = p.filename().string();
            if (label.empty())
                label = path;
            items.push_back({.label    = label,
                             .shortcut = p.parent_path().filename().string(),
                             .on_click = [this, path]() { open_bag(path); },
                             // A bag that was moved or deleted stays listed but greyed out.
                             .enabled =
                                 [path]()
                             {
                                 std::error_code ec;
                                 return std::filesystem::exists(path, ec);
                             }});
        }
        items.push_back({.separator = true});
        items.push_back({.label    = "Clear Recent Bags",
                         .on_click = [this]()
                         {
                             if (session_mgr_)
                                 session_mgr_->clear_recent_bags();
                             sync_recent_bags_menu();
                         }});
    }

    for (auto& action : menu_bar_.menu("File").items_mut())
    {
        if (action.label == "Recent Bags")
        {
            action.submenu = std::move(items);
            break;
        }
    }
}

void RosAppShell::sync_recent_sessions_menu()
{
    if (!menu_bar_.has_menu("File"))
        return;

    std::vector<spectra::ui::shell::MenuAction> items;
    const auto sessions = session_mgr_ ? session_mgr_->load_recent() : std::vector<RecentEntry>{};
    if (sessions.empty())
    {
        items.push_back({.label = "No Recent Sessions", .enabled = []() { return false; }});
    }
    else
    {
        for (const auto& entry : sessions)
        {
            const std::filesystem::path p(entry.path);
            std::string                 label = p.filename().string();
            if (label.empty())
                label = entry.path;
            const std::string path = entry.path;
            items.push_back(
                {.label    = label,
                 .shortcut = entry.node,
                 .on_click =
                     [this, path]()
                 {
                     const LoadResult lr = load_session(path);
                     if (!lr.ok)
                         set_status("Load failed: " + lr.error, 3.0f, StatusSeverity::Error);
                     else
                         sync_recent_sessions_menu();
                 },
                 .enabled =
                     [path]()
                 {
                     std::error_code ec;
                     return std::filesystem::exists(path, ec);
                 }});
        }
        items.push_back({.separator = true});
        items.push_back({.label    = "Clear Recent Sessions",
                         .on_click = [this]()
                         {
                             if (session_mgr_)
                                 session_mgr_->clear_recent();
                             sync_recent_sessions_menu();
                         }});
    }

    for (auto& action : menu_bar_.menu("File").items_mut())
    {
        if (action.label == "Recent Sessions")
        {
            action.submenu = std::move(items);
            break;
        }
    }
}

void RosAppShell::on_populate_menus(spectra::ui::shell::MenuBar& bar)
{
    using spectra::ui::shell::MenuAction;

    // Same skeleton as Spectra and spectra-px4: File, Edit, View, Plot, Tools,
    // Help (app_menu_skeleton.hpp).  The session items are File's (the session
    // is this app's document) and the layout presets View's.
    spectra::ui::shell::add_menu_skeleton(bar);

    // Shortcut text comes from the live bindings (register_commands()).
    bar.set_shortcut_resolver(
        [this](const std::string& command_id) -> std::string
        {
            if (!cmd_registry_)
                return {};
            return spectra::menu_shortcut_text(shortcut_mgr_, cmd_registry_, command_id);
        });

    const spectra::ui::shell::RegistrySource registry = [this]() { return cmd_registry_; };
    // A registry command, also greyed out while `when` says no.
    auto command = [&registry](const char* label, const char* id, std::function<bool()> when = {})
    {
        MenuAction action = spectra::ui::shell::command_menu_item(label, id, registry);
        if (when)
            action.enabled = [has = action.enabled, when]() { return has() && when(); };
        return action;
    };
    auto has_plots = [this]() { return subplot_mgr_ != nullptr; };

    auto& file = bar.menu("File");
    {
        MenuAction open_bag = command("Open Bag...", "ros.bag.open");
        open_bag.icon       = static_cast<uint16_t>(spectra::ui::Icon::Database);
        file.add(std::move(open_bag));
    }
    file.add({.label = "Open Bag Folder...", .on_click = [this]() { open_bag_with_dialog(true); }});
    {
        MenuAction recent;
        recent.label   = "Recent Bags";
        recent.cascade = true;
        file.add(std::move(recent));
    }
    file.add(command("Close Bag",
                     "ros.bag.close",
                     [this]() { return core_->bag_player() && core_->bag_player()->is_open(); }));
    file.add_separator();
    file.add(command("Open Session...", "ros.session.load"));
    {
        MenuAction recent_sessions;
        recent_sessions.label   = "Recent Sessions";
        recent_sessions.cascade = true;
        file.add(std::move(recent_sessions));
    }
    file.add(command("Import Session...", "ros.session.merge"));
    file.add_separator();
    file.add(command("Save Session", "ros.session.save"));
    file.add(command("Save Session As...", "ros.session.save_as"));
    file.add_separator();
    {
        // As Spectra's File > Export, with this app's CSV exports.
        MenuAction exp;
        exp.label   = spectra::ui::shell::EXPORT_MENU_LABEL;
        exp.icon    = static_cast<uint16_t>(spectra::ui::Icon::Export);
        exp.cascade = true;
        exp.submenu.push_back(command("CSV Data...", "ros.export.csv", has_plots));
        exp.submenu.push_back(command("CSV Data (All Plots)...", "ros.export.csv_all", has_plots));
        file.add(std::move(exp));
    }
    file.add_separator();
    file.add(command("Exit", "app.quit"));
    sync_recent_bags_menu();
    sync_recent_sessions_menu();

    auto& edit = bar.menu("Edit");
    spectra::ui::shell::add_undo_redo_items(
        edit,
        registry,
        [this]() -> spectra::UndoManager*
        { return chrome_integration() ? chrome_integration()->undo_manager() : nullptr; });
    edit.add_separator();
    edit.add(command("Copy Plot Data as TSV", "ros.export.copy_tsv", has_plots));
    edit.add(command("Copy All Plots as TSV", "ros.export.copy_tsv_all", has_plots));

    auto& view = bar.menu("View");
    view.add(make_menu_action(
        "Navigation Rail",
        [this]()
        {
            set_nav_rail_visible(!nav_rail_visible());
            sync_layout_chrome();
        },
        {},
        {},
        [this]() { return nav_rail_visible(); }));
    view.add(make_menu_action(
        "Expand Rail",
        [this]()
        {
            set_nav_rail_expanded(!nav_rail_expanded());
            sync_layout_chrome();
        },
        {},
        [this]() { return nav_rail_visible(); },
        [this]() { return nav_rail_expanded(); }));
    view.add_separator();

    view.add(make_menu_action(
        "Fixed Frame...",
        [this]() { open_fixed_frame_popup_ = true; },
        {},
        [this]()
        {
            return panel_visible("ros.scene_viewport") || panel_visible("ros.displays")
                   || panel_visible("ros.tf_tree");
        }));

    view.add_separator();
    {
        MenuAction presets;
        presets.label                        = "Layout Presets";
        presets.icon                         = static_cast<uint16_t>(spectra::ui::Icon::Layout);
        presets.cascade                      = true;
        static const LayoutPreset kPresets[] = {
            LayoutPreset::Default,
            LayoutPreset::Debug,
            LayoutPreset::Monitor,
            LayoutPreset::BagReview,
            LayoutPreset::RViz,
            LayoutPreset::RVizPlot,
        };
        for (const auto p : kPresets)
        {
            presets.submenu.push_back(make_menu_action(
                layout_preset_name(p),
                [this, p]() { apply_layout_preset(p); },
                {},
                {},
                [this, p]() { return current_preset_ == p; }));
        }
        view.add(std::move(presets));
    }
    view.add({.label = "Reset Dock Layout", .on_click = [this]() { request_dock_layout_reset(); }});

    auto& plot = bar.menu("Plot");
    plot.add(make_menu_action(
        "Add Selected Field to Plot",
        [this]() { workspace_state_.request_plot(); },
        {},
        [this]() { return !workspace_state_.selected_field.empty(); }));
    plot.add_separator();
    plot.add(command("Add Subplot Row", "ros.plot.add_subplot"));
    plot.add(make_menu_action(
        "Remove Last Row",
        [this]()
        {
            if (subplot_mgr_)
                subplot_mgr_->remove_last_row();
        },
        {},
        [this]() { return subplot_mgr_ && subplot_mgr_->rows() > 1; }));
    plot.add_separator();
    plot.add(command("Clear Selected Plot", "ros.plot.clear_active"));
    plot.add({.label = "Clear All Plots", .on_click = [this]() { clear_plots(); }});
    plot.add_separator();
    plot.add(command("Reset Basic Display", "ros.plot.reset"));
    plot.add(command("Auto-Fit Y", "ros.plot.autofit", has_plots));
    plot.add_separator();
    plot.add(command("Toggle Pause/Live", "ros.live_pause", has_plots));
    plot.add(command("Resume All Scroll", "ros.plot.resume_all"));
    plot.add({.label    = "Pause All Scroll",
              .on_click = [this]()
              {
                  if (subplot_mgr_)
                      subplot_mgr_->pause_all_scroll();
              }});
    plot.add_separator();
    plot.add(command("Toggle Grid", "ros.plot.toggle_grid", has_plots));

    auto& tools = bar.menu("Tools");
    tools.add(command("Screenshot",
                      "ros.screenshot",
                      [this]() { return screenshot_export_ != nullptr; }));
    tools.add(make_menu_action(
        "Record Video...",
        [this]() { show_record_dialog_ = !show_record_dialog_; },
        {},
        [this]() { return screenshot_export_ != nullptr; },
        [this]() { return show_record_dialog_; }));
    tools.add(make_menu_action(
        "Record Bag...",
        [this]() { run_command("ros.record.toggle"); },
        {},
        [this]()
        {
            return export_ctl_ && RosExportController::recording_supported()
                   && (export_ctl_->recording()
                       || !(core_->bag_player() && core_->bag_player()->is_open()));
        },
        [this]() { return export_ctl_ && export_ctl_->recording(); }));
    tools.add_separator();
    tools.add(command("Appearance...", "panel.open_appearance"));
    tools.add(command("Command Palette", "app.command_palette"));

    // Shared Help items, plus the list of the ROS keys on their own.
    spectra::ui::shell::add_help_items(
        bar.menu("Help"),
        registry,
        {.about_label   = "About Spectra ROS",
         .about_command = "ros.app.about",
         .app_items     = {command("ROS Keyboard Shortcuts", "ros.app.shortcuts")}});
}

void RosAppShell::on_populate_nav_rail(spectra::ui::shell::NavRail& rail)
{
    rail.set_show_registry_panels(false);

    auto add_panel_toggle = [this, &rail](const char* id, const char* label, spectra::ui::Icon icon)
    {
        spectra::ui::shell::NavItem item;
        item.id        = id;
        item.label     = label;
        item.icon      = icon;
        item.tooltip   = label;
        item.is_active = [this, id]() { return panel_visible(id); };
        item.on_click  = [this, id]() { panels().toggle(id); };
        rail.add_custom_item(std::move(item));
    };

    spectra::ui::shell::NavItem workspace_header;
    workspace_header.label             = "Workspace";
    workspace_header.is_section_header = true;
    rail.add_custom_item(std::move(workspace_header));

    add_panel_toggle("ros.topic_list", "Topics", spectra::ui::Icon::List);
    add_panel_toggle("ros.plot_area", "Plots", spectra::ui::Icon::ChartLine);
    add_panel_toggle("ros.scene_viewport", "3D Scene", spectra::ui::Icon::Maximize);
    add_panel_toggle("ros.diagnostics", "Diagnostics", spectra::ui::Icon::Warning);

    if (core_->bag_player() && core_->bag_player()->is_open())
        add_panel_toggle("ros.bag_playback", "Bag", spectra::ui::Icon::Play);

    spectra::ui::shell::NavItem tools_header;
    tools_header.label             = "Tools";
    tools_header.is_section_header = true;
    rail.add_custom_item(std::move(tools_header));

    spectra::ui::shell::NavItem layouts_item;
    layouts_item.id       = "ros.nav.layouts";
    layouts_item.label    = "Layouts";
    layouts_item.icon     = spectra::ui::Icon::Layout;
    layouts_item.tooltip  = "Layout presets";
    layouts_item.on_click = []() { ImGui::OpenPopup("##ros_nav_layouts_popup"); };
    rail.add_custom_item(std::move(layouts_item));

    // Same name as spectra-px4's button.
    spectra::ui::shell::NavItem reset_item;
    reset_item.id       = "ros.nav.reset_layout";
    reset_item.label    = "Reset Layout";
    reset_item.icon     = spectra::ui::Icon::Refresh;
    reset_item.tooltip  = "Reset Dock Layout";
    reset_item.on_click = [this]() { request_dock_layout_reset(); };
    rail.add_custom_item(std::move(reset_item));

    // Settings and Help end the rail, as in Spectra and spectra-px4.
    spectra::ui::shell::NavItem end_sep;
    end_sep.label             = "##ros_nav_end";
    end_sep.is_section_header = true;
    rail.add_custom_item(std::move(end_sep));
    rail.add_custom_item(
        spectra::ui::shell::settings_rail_item([this]() { return chrome_integration(); }));
    rail.add_custom_item(spectra::ui::shell::help_rail_item([this]() { return cmd_registry_; }));
}

namespace
{

void dock_ros_orphan_windows(ImGuiID fallback_node)
{
    ImGui::DockBuilderDockWindow("Node Graph###NodeGraphPanel", fallback_node);
    ImGui::DockBuilderDockWindow("Expression Editor", fallback_node);
    ImGui::DockBuilderDockWindow("Parameter Editor", fallback_node);
    ImGui::DockBuilderDockWindow("Service Caller", fallback_node);
}

void begin_ros_dock_layout(unsigned int dockspace_id, ImGuiID& out_root)
{
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, ImGui::GetWindowSize());
    out_root = dockspace_id;
}

void finish_ros_dock_layout(unsigned int dockspace_id)
{
    ImGui::DockBuilderFinish(dockspace_id);
}

void build_default_ros_dock(unsigned int dockspace_id)
{
    ImGuiID root = 0;
    begin_ros_dock_layout(dockspace_id, root);

    ImGuiID dock_left         = 0;
    ImGuiID dock_main         = 0;
    ImGuiID dock_right        = 0;
    ImGuiID dock_bottom       = 0;
    ImGuiID dock_right_bottom = 0;
    // At least 380 px at the default 1600 px window, so the Topic Monitor opens as a table.
    ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.26f, &dock_left, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.24f, &dock_right, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.30f, &dock_bottom, &dock_main);
    ImGui::DockBuilderSplitNode(dock_right, ImGuiDir_Down, 0.42f, &dock_right_bottom, &dock_right);

    ImGui::DockBuilderDockWindow("Topic Monitor", dock_left);
    ImGui::DockBuilderDockWindow("Plot Area", dock_main);
    ImGui::DockBuilderDockWindow("Topic Statistics", dock_right);
    ImGui::DockBuilderDockWindow("Node Graph###NodeGraphPanel", dock_right_bottom);
    ImGui::DockBuilderDockWindow("Topic Echo", dock_bottom);
    ImGui::DockBuilderDockWindow("Log Viewer", dock_bottom);
    // Dock remaining optional tool windows into leaf nodes (never into split parent `root`).
    ImGui::DockBuilderDockWindow("Expression Editor", dock_bottom);
    ImGui::DockBuilderDockWindow("Parameter Editor", dock_right);
    ImGui::DockBuilderDockWindow("Service Caller", dock_right);
    finish_ros_dock_layout(dockspace_id);
}

void build_debug_ros_dock(unsigned int dockspace_id)
{
    ImGuiID root = 0;
    begin_ros_dock_layout(dockspace_id, root);

    ImGuiID dock_left   = 0;
    ImGuiID dock_main   = 0;
    ImGuiID dock_right  = 0;
    ImGuiID dock_bottom = 0;
    ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.26f, &dock_left, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.35f, &dock_bottom, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.28f, &dock_right, &dock_main);

    ImGui::DockBuilderDockWindow("Topic Monitor", dock_left);
    ImGui::DockBuilderDockWindow("Topic Echo", dock_main);
    ImGui::DockBuilderDockWindow("Topic Statistics", dock_right);
    // Place the Log Viewer in the wide bottom pane so its filter bar and columns never overlap.
    ImGui::DockBuilderDockWindow("Log Viewer", dock_bottom);
    dock_ros_orphan_windows(dock_right);
    finish_ros_dock_layout(dockspace_id);
}

void build_monitor_ros_dock(unsigned int dockspace_id)
{
    ImGuiID root = 0;
    begin_ros_dock_layout(dockspace_id, root);

    ImGuiID dock_left  = 0;
    ImGuiID dock_main  = 0;
    ImGuiID dock_right = 0;
    ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.26f, &dock_left, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.28f, &dock_right, &dock_main);

    ImGui::DockBuilderDockWindow("Topic Monitor", dock_left);
    ImGui::DockBuilderDockWindow("Plot Area", dock_main);
    ImGui::DockBuilderDockWindow("Topic Statistics", dock_right);
    ImGui::DockBuilderDockWindow("Diagnostics", dock_right);
    dock_ros_orphan_windows(dock_right);
    finish_ros_dock_layout(dockspace_id);
}

void build_bag_review_ros_dock(unsigned int dockspace_id)
{
    ImGuiID root = 0;
    begin_ros_dock_layout(dockspace_id, root);

    ImGuiID dock_bottom = 0;
    ImGuiID dock_top    = 0;
    ImGuiID dock_left   = 0;
    ImGuiID dock_main   = 0;
    ImGui::DockBuilderSplitNode(root, ImGuiDir_Down, 0.22f, &dock_bottom, &dock_top);
    ImGui::DockBuilderSplitNode(dock_top, ImGuiDir_Left, 0.28f, &dock_left, &dock_main);

    ImGui::DockBuilderDockWindow("Bag Playback", dock_bottom);
    ImGui::DockBuilderDockWindow("Bag Info", dock_left);
    ImGui::DockBuilderDockWindow("Plot Area", dock_main);
    dock_ros_orphan_windows(dock_bottom);
    finish_ros_dock_layout(dockspace_id);
}

void build_rviz_ros_dock(unsigned int dockspace_id)
{
    ImGuiID root = 0;
    begin_ros_dock_layout(dockspace_id, root);

    ImGuiID dock_left  = 0;
    ImGuiID dock_main  = 0;
    ImGuiID dock_right = 0;
    ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.24f, &dock_left, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.26f, &dock_right, &dock_main);

    ImGui::DockBuilderDockWindow("Displays", dock_left);
    ImGui::DockBuilderDockWindow("TF Tree", dock_left);
    ImGui::DockBuilderDockWindow("Topic Monitor", dock_left);
    ImGui::DockBuilderDockWindow("Scene Viewport", dock_main);
    ImGui::DockBuilderDockWindow("Inspector", dock_right);
    dock_ros_orphan_windows(dock_right);
    finish_ros_dock_layout(dockspace_id);
}

void build_rviz_plot_ros_dock(unsigned int dockspace_id)
{
    ImGuiID root = 0;
    begin_ros_dock_layout(dockspace_id, root);

    ImGuiID dock_left  = 0;
    ImGuiID dock_main  = 0;
    ImGuiID dock_plot  = 0;
    ImGuiID dock_right = 0;
    ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.22f, &dock_left, &dock_main);
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.24f, &dock_right, &dock_main);
    // Split center so 3D Scene Viewport and Plot Area are visible side-by-side.
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.45f, &dock_plot, &dock_main);

    ImGui::DockBuilderDockWindow("Displays", dock_left);
    ImGui::DockBuilderDockWindow("TF Tree", dock_left);
    ImGui::DockBuilderDockWindow("Topic Monitor", dock_left);
    ImGui::DockBuilderDockWindow("Scene Viewport", dock_main);
    ImGui::DockBuilderDockWindow("Plot Area", dock_plot);
    ImGui::DockBuilderDockWindow("Inspector", dock_right);
    ImGui::DockBuilderDockWindow("Topic Statistics", dock_right);
    dock_ros_orphan_windows(dock_right);
    finish_ros_dock_layout(dockspace_id);
}

}   // namespace

void RosAppShell::on_default_layout(unsigned int dockspace_id)
{
    #ifdef IMGUI_HAS_DOCK
    if (dockspace_id == 0)
        return;

    switch (current_preset_)
    {
        case LayoutPreset::Debug:
            build_debug_ros_dock(dockspace_id);
            break;
        case LayoutPreset::Monitor:
            build_monitor_ros_dock(dockspace_id);
            break;
        case LayoutPreset::BagReview:
            build_bag_review_ros_dock(dockspace_id);
            break;
        case LayoutPreset::RViz:
            build_rviz_ros_dock(dockspace_id);
            break;
        case LayoutPreset::RVizPlot:
            build_rviz_plot_ros_dock(dockspace_id);
            break;
        case LayoutPreset::Default:
        default:
            build_default_ros_dock(dockspace_id);
            break;
    }

    layout_change_tracking_enabled_ = false;
    layout_settle_frames_           = 0;
    layout_unsaved_                 = false;
    #else
    (void)dockspace_id;
    #endif
}

void RosAppShell::on_build_status_bar(spectra::ui::shell::StatusBar& bar)
{
    bar.clear();

    bar.add_segment(
        {.align   = spectra::ui::shell::StatusAlign::Left,
         .draw_fn = [this]()
         {
             const auto&    colors    = spectra::ui::theme();
             const bool     connected = core_->bridge() && core_->bridge()->is_ok();
             const uint64_t total     = core_->total_messages();
             const int      plots     = active_plot_count();
             const bool     bag_mode  = workspace_state_.clock.is_bag_mode();
             std::vector<spectra::ui::widgets::StatusPillSpec> pills;
             if (bag_mode && core_->bag_player())
             {
                 // The data on screen is the bag's, whatever the live graph does.
                 pills.push_back({"Bag: " + bag_display_name(core_->bag_player()->bag_path()),
                                  colors.success,
                                  true});
             }
             else
             {
                 pills.push_back({connected ? "ROS connected" : "ROS idle",
                                  connected ? colors.success : colors.warning,
                                  true});
             }
             pills.push_back({std::format("{} · domain {}",
                                          cfg_.node_name,
                                          core_->bridge() ? core_->bridge()->domain_id() : 0),
                              colors.accent,
                              false});
             // In bag mode the plotted messages come from the bag, not the live
             // subscriptions: count what playback fed them, as the Playback panel does.
             uint64_t shown_msgs = total;
             if (bag_mode && core_->bag_player())
                 shown_msgs = std::min<uint64_t>(core_->bag_player()->total_injected(),
                                                 core_->bag_player()->metadata().message_count);
             pills.push_back({plot_message_count_text(plots, shown_msgs), colors.accent, false});
             if (layout_unsaved_)
                 pills.push_back({"layout unsaved", colors.warning, false});
             spectra::ui::widgets::draw_status_pills(pills);
         }});

    bar.add_segment(
        {.align   = spectra::ui::shell::StatusAlign::Center,
         .draw_fn = [this]()
         {
             const auto&                                       colors = spectra::ui::theme();
             std::vector<spectra::ui::widgets::StatusPillSpec> pills;
             const bool bag_mode = workspace_state_.clock.is_bag_mode();
             if (bag_mode && bag_info_panel())
             {
                 pills.push_back(
                     {std::format("{} bag topics", bag_info_panel()->summary().topic_count()),
                      colors.accent,
                      false});
             }
             else if (core_->discovery())
             {
                 pills.push_back({std::format("{} topics", core_->discovery()->topic_count()),
                                  colors.accent,
                                  false});
             }
             if (bag_mode && core_->bag_player())
             {
                 pills.push_back({bag_position_text(workspace_state_.clock.plot_now_sec(),
                                                    core_->bag_player()->duration_sec()),
                                  colors.accent,
                                  false});
             }
             if (!workspace_state_.selected_topic.empty())
                 pills.push_back({workspace_state_.selected_topic, colors.accent, false});
             spectra::ui::widgets::draw_status_pills(pills);
         }});

    bar.add_segment(
        {.align   = spectra::ui::shell::StatusAlign::Right,
         .draw_fn = [this]()
         {
             const auto&                                       colors = spectra::ui::theme();
             std::vector<spectra::ui::widgets::StatusPillSpec> pills;
             if (panel_visible("ros.scene_viewport") || panel_visible("ros.displays")
                 || !core_->displays().empty())
             {
                 const char* fixed_frame =
                     core_->fixed_frame().empty() ? "(auto)" : core_->fixed_frame().c_str();
                 pills.push_back({std::format("frame {}", fixed_frame), colors.accent, false});
             }
             const int plots = active_plot_count();
             if (plots > 0 && subplot_mgr_)
             {
                 const size_t mem = subplot_mgr_->total_memory_bytes();
                 if (mem > 0)
                 {
                     pills.push_back({std::format("{:.1f} KB", static_cast<double>(mem) / 1024.0),
                                      colors.accent,
                                      false});
                 }
             }
             pills.push_back(
                 {std::format("{:.0f} FPS", ImGui::GetIO().Framerate), colors.success, false});
             spectra::ui::widgets::draw_status_pills(pills);
         }});
}
#endif

void RosAppShell::draw_ros_shell_popups()
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::BeginPopup("##ros_nav_layouts_popup"))
    {
        draw_layout_preset_menu();
        ImGui::EndPopup();
    }

    // Opened here so the popup ids match, whoever asked (menu or palette).
    if (open_about_popup_)
        ImGui::OpenPopup("##ros_about_popup");
    if (open_shortcuts_popup_)
        ImGui::OpenPopup("##ros_shortcuts_popup");
    if (open_fixed_frame_popup_)
        ImGui::OpenPopup("##ros_fixed_frame_menu_popup");
    open_about_popup_       = false;
    open_shortcuts_popup_   = false;
    open_fixed_frame_popup_ = false;

    if (ImGui::BeginPopup("##ros_fixed_frame_menu_popup"))
    {
        const std::vector<std::string> frames =
            collect_known_fixed_frames(tf_tree_panel(), core_->scene(), core_->fixed_frame());
        const bool is_auto = core_->fixed_frame().empty();
        if (ImGui::Selectable("(auto)", is_auto))
            core_->set_fixed_frame({});
        for (const auto& frame : frames)
        {
            const bool selected = core_->fixed_frame() == frame;
            if (ImGui::Selectable(frame.c_str(), selected))
                core_->set_fixed_frame(frame);
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowSize(ImVec2(420, 0), ImGuiCond_FirstUseEver);
    if (ImGui::BeginPopupModal("##ros_about_popup", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("Spectra ROS — GPU-accelerated rqt + RViz studio");
        ImGui::TextDisabled("Node: %s", cfg_.node_name.c_str());
        if (ImGui::Button("Close##about"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowSize(ImVec2(420, 0), ImGuiCond_FirstUseEver);
    if (ImGui::BeginPopupModal("##ros_shortcuts_popup", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        if (cmd_registry_ && shortcut_mgr_)
        {
            std::string category;
            for (const auto& row : ros_shortcut_rows(*cmd_registry_, *shortcut_mgr_))
            {
                if (row.category != category)
                {
                    category = row.category;
                    ImGui::Spacing();
                    ImGui::TextDisabled("%s", category.c_str());
                }
                ImGui::TextUnformatted(row.shortcut.c_str());
                ImGui::SameLine(140.0f);
                ImGui::TextUnformatted(row.label.c_str());
            }
        }
        ImGui::Spacing();
        ImGui::TextDisabled("Single keys act while the Plot Area is focused.");
        if (ImGui::Button("Close##shortcuts"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
#endif
}

void RosAppShell::draw_layout_preset_menu()
{
#ifdef SPECTRA_USE_IMGUI
    static const LayoutPreset kPresets[] = {
        LayoutPreset::Default,
        LayoutPreset::Debug,
        LayoutPreset::Monitor,
        LayoutPreset::BagReview,
        LayoutPreset::RViz,
        LayoutPreset::RVizPlot,
    };
    for (const auto p : kPresets)
    {
        const bool sel = (current_preset_ == p);
        if (ImGui::MenuItem(layout_preset_name(p), nullptr, sel))
            apply_layout_preset(p);
    }
#endif
}

void RosAppShell::draw_recent_sessions_menu()
{
#ifdef SPECTRA_USE_IMGUI
    if (!session_mgr_)
    {
        ImGui::TextDisabled("(no session manager)");
        return;
    }
    const auto recents = session_mgr_->load_recent();
    if (recents.empty())
    {
        ImGui::TextDisabled("(no recent sessions)");
        return;
    }
    for (size_t i = 0; i < recents.size() && i < 5; ++i)
    {
        const std::string& path  = recents[i].path;
        const auto         slash = path.rfind('/');
        const std::string  label = (slash != std::string::npos) ? path.substr(slash + 1) : path;
        if (ImGui::MenuItem(label.c_str(), recents[i].node.c_str()))
        {
            const auto result = load_session(path);
            if (result.ok)
            {
                session_status_msg_   = "Loaded: " + label;
                session_status_timer_ = 3.0f;
            }
            else
            {
                set_status("Load failed: " + result.error, 4.0f, StatusSeverity::Error);
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("%s", path.c_str());
    }
#endif
}

#ifndef SPECTRA_USE_IMGUI
void RosAppShell::open_bag_with_dialog(bool) {}
void RosAppShell::sync_recent_bags_menu() {}
void RosAppShell::sync_recent_sessions_menu() {}
#endif

}   // namespace spectra::adapters::ros2
