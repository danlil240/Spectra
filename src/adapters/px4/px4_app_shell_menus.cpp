#include "px4_app_shell.hpp"
#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/logs/px4_presets.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #ifdef IMGUI_HAS_DOCK
        #include <imgui_internal.h>
    #endif
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/shell/app_menu_skeleton.hpp"
    #include "ui/shell/canvas_host.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/nav_rail.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/status_bar.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

    #include <algorithm>
    #include <array>
    #include <cstdio>
    #include <cstdlib>
    #include <filesystem>
    #include <functional>
    #include <sstream>
    #include <string_view>
    #include <utility>
    #include <vector>
#endif

namespace spectra::adapters::px4
{

#ifdef SPECTRA_USE_IMGUI
namespace
{
using spectra::ui::Icon;
using spectra::ui::shell::CallbackPanel;
using spectra::ui::shell::DockSlot;
using spectra::ui::shell::PanelInfo;

constexpr const char* kCmdOpenUlog        = "px4.file.open_ulog";
constexpr const char* kCmdOpenComparison  = "px4.file.open_comparison_ulog";
constexpr const char* kCmdCloseComparison = "px4.file.close_comparison_ulog";
constexpr const char* kCmdAlignLogs       = "px4.plots.align_logs_at_arming";
constexpr const char* kCmdShowModes       = "px4.plots.show_flight_modes";
constexpr const char* kCmdShowEvents      = "px4.plots.show_events";
constexpr const char* kCmdExportCsv       = "px4.file.export_csv";
constexpr const char* kCmdAbout           = "px4.help.about";
constexpr const char* kOpenRecentMenu     = "Open Recent";
constexpr const char* kApplyPresetMenu    = "Presets";
constexpr const char* kSavePresetPopup    = "Save Layout as Preset";
constexpr const char* kFormulaPopup       = "Add Formula";
constexpr const char* kCompOffsetPopup    = "Comparison Time Offset";
constexpr float       kDefaultLeftDockFraction =
    0.36f;   // share of the window for the ULog / Live panels

std::string file_display_name(const std::string& path)
{
    const std::string name = std::filesystem::path(path).filename().string();
    return name.empty() ? path : name;
}

// Parent directory with $HOME shortened to "~", shown as the hint column of an
// Open Recent entry so logs with the same name stay distinguishable.
std::string recent_dir_hint(const std::string& path)
{
    std::string dir  = std::filesystem::path(path).parent_path().string();
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0')
    {
        const std::string_view h(home);
        if (dir.compare(0, h.size(), h) == 0 && (dir.size() == h.size() || dir[h.size()] == '/'))
            dir = "~" + dir.substr(h.size());
    }
    constexpr size_t kMaxHint = 48;
    if (dir.size() > kMaxHint)
        dir = "\xe2\x80\xa6" + dir.substr(dir.size() - (kMaxHint - 1));
    return dir;
}
}   // namespace

// Canvas host that shows an "Open ULog" empty state while nothing is loaded.
class Px4CanvasHost : public spectra::ui::shell::CanvasHost
{
   public:
    Px4CanvasHost(Px4AppShell& shell, spectra::LayoutManager* lm) : CanvasHost(lm), shell_(shell) {}

   protected:
    void draw_empty_state() override
    {
        if (shell_.empty_state_visible())
            shell_.draw_canvas_empty_state(canvas_rect());
    }

   private:
    Px4AppShell& shell_;
};

std::unique_ptr<spectra::ui::shell::CanvasHost> Px4AppShell::create_canvas_host()
{
    return std::make_unique<Px4CanvasHost>(*this, layout_manager());
}

void Px4AppShell::draw_canvas_empty_state(const spectra::Rect& region)
{
    if (region.w < 1.0f || region.h < 1.0f)
        return;

    namespace tokens = spectra::ui::tokens;
    // Approximate height of icon + title + two-line subtitle + buttons + two hints,
    // used to centre the block vertically in the canvas.
    constexpr float kBlockHeight = 210.0f;

    ImGui::SetCursorScreenPos(ImVec2(region.x, region.y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(tokens::SPACE_4, tokens::SPACE_4));
    if (ImGui::BeginChild("##px4_empty_state",
                          ImVec2(region.w, region.h),
                          ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                              | ImGuiWindowFlags_NoBackground))
    {
        ImGui::SetCursorPosY(std::max(tokens::SPACE_4, (region.h - kBlockHeight) * 0.5f));

        const std::array<spectra::ui::widgets::EmptyStateAction, 2> actions{{
            {.label = "Open ULog\xe2\x80\xa6", .id = "open_ulog", .primary = true},
            {.label = "Connect to PX4", .id = "connect_live", .primary = false},
        }};
        const int clicked = spectra::ui::widgets::empty_state(
            Icon::FileText,
            "No flight log loaded",
            "Open a PX4 .ulg file to browse its topics and plot attitude, altitude, velocity "
            "and battery, or connect to a vehicle over MAVLink.",
            actions);
        if (clicked == 0)
            open_ulog_with_dialog();
        else if (clicked == 1)
            connect_live();

        const std::string hint = "Live link: MAVLink on " + live_link().to_string();
        const auto&       c    = spectra::ui::theme();
        ImGui::Dummy(ImVec2(0.0f, tokens::SPACE_3));
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, 0.7f));
        for (const char* line : {hint.c_str(), "Ctrl+K: command palette"})
        {
            const float width = ImGui::CalcTextSize(line).x;
            ImGui::SetCursorPosX(std::max(0.0f, (region.w - width) * 0.5f));
            ImGui::TextUnformatted(line);
        }
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void Px4AppShell::on_register_panels()
{
    auto add_panel = [this](const char* id,
                            const char* title,
                            const char* category,
                            Icon        icon,
                            DockSlot    slot,
                            bool        default_visible,
                            auto        draw_fn)
    {
        PanelInfo info;
        info.id              = id;
        info.title           = title;
        info.category        = category;
        info.icon            = icon;
        info.slot            = slot;
        info.default_visible = default_visible;
        panels().add(std::make_unique<CallbackPanel>(std::move(info), std::move(draw_fn)));
    };

    add_panel("px4.ulog_file",
              "ULog File",
              "Data",
              Icon::FileText,
              DockSlot::Left,
              true,
              [this](bool* p_open) { draw_ulog_file(p_open); });

    add_panel("px4.live_connection",
              "PX4 Live",
              "Connection",
              Icon::Link,
              DockSlot::Left,
              false,
              [this](bool* p_open) { draw_live_connection(p_open); });

    for (const auto& [id, visible] : pending_panel_visibility_)
        panels().set_visible(id, visible);
}

void Px4AppShell::on_populate_menus(spectra::ui::shell::MenuBar& bar)
{
    // Shortcut text comes from the live bindings, so a menu only advertises a
    // shortcut that register_commands() actually bound.
    bar.set_shortcut_resolver(
        [this](const std::string& command_id) -> std::string
        {
            if (!cmd_registry_)
                return {};
            return spectra::menu_shortcut_text(shortcut_mgr_, cmd_registry_, command_id);
        });

    // Same skeleton as Spectra and spectra-ros: File, Edit, View, Plot,
    // Connection, Tools, Help (app_menu_skeleton.hpp).
    spectra::ui::shell::add_menu_skeleton(bar, {"Connection"});

    // Items for the main app's commands run them by id; they stay disabled
    // until register_commands() has supplied the window's registry.
    const spectra::ui::shell::RegistrySource registry = [this]() { return cmd_registry_; };
    auto shared = [&](const char* label, const char* id, Icon icon) {
        return spectra::ui::shell::command_menu_item(label,
                                                     id,
                                                     registry,
                                                     static_cast<uint16_t>(icon));
    };

    // File: the main app's New Figure and Open... (Ctrl+O, ULogs included),
    // then the log items, Export and Exit.
    auto& file = bar.menu("File");
    file.add(shared("New Figure", "figure.new", Icon::Plus));
    file.add(shared("Open...", "file.open", Icon::FolderOpen));
    file.add({.label      = "Open ULog...",
              .command_id = kCmdOpenUlog,
              .icon       = static_cast<uint16_t>(Icon::FolderOpen),
              .on_click   = [this]() { open_ulog_with_dialog(); }});
    file.add({.label      = "Open Comparison Log...",
              .command_id = kCmdOpenComparison,
              .icon       = static_cast<uint16_t>(Icon::FolderOpen),
              .on_click   = [this]() { open_comparison_with_dialog(); },
              .enabled    = [this]() { return reader_.is_open(); }});
    file.add({.label      = "Close Comparison Log",
              .command_id = kCmdCloseComparison,
              .on_click   = [this]() { close_comparison_ulog(); },
              .enabled    = [this]() { return comparison_open(); }});
    file.add({.label = kOpenRecentMenu});
    recent_menu_dirty_ = true;
    file.add_separator();
    {
        // The main app's Export cascade; CSV Data... is the px4 export of the
        // plotted fields.
        spectra::ui::shell::MenuAction exp =
            spectra::ui::shell::figure_export_menu(registry, kCmdExportCsv);
        for (auto& item : exp.submenu)
        {
            if (item.command_id != kCmdExportCsv)
                continue;
            item.on_click = [this]() { export_csv_with_dialog(); };
            item.enabled = [this]() { return reader_.is_open() && !active_plots().groups.empty(); };
        }
        file.add(std::move(exp));
    }
    file.add(shared("Copy as Image", "file.copy_to_clipboard", Icon::Copy));
    file.add_separator();
    // The main app's quit closes the windows, which ends the px4 loop.
    file.add(shared("Exit", "app.quit", Icon::Close));

    spectra::ui::shell::add_undo_redo_items(bar.menu("Edit"),
                                            registry,
                                            [this]() { return undo_mgr_; });

    auto& plots = bar.menu("Plot");
    plots.add(
        {.label    = "Auto Plot",
         .on_click = [this]() { auto_plot_ulog(); },
         .enabled  = [this]() { return reader_.is_open(); },
         .tooltip  = [this]() -> std::string
         {
             return reader_.is_open()
                        ? "Plot the usual signals of this log (attitude, altitude, battery...)"
                        : "Open a ULog first";
         }});
    plots.add({.label    = "Link X Axes",
               .on_click = [this]() { set_link_x(!link_x_); },
               .checked  = [this]() { return link_x_; }});
    // Only means something with a live link: off (and unticked) while a log is reviewed; the
    // choice is kept for the next connection (QA S7-40).
    plots.add({.label    = "Follow Live Data",
               .on_click = [this]() { set_follow_live(!follow_live_); },
               .enabled  = [this]() { return bridge_.is_connected(); },
               .checked  = [this]() { return follow_live_ && bridge_.is_connected(); },
               .tooltip  = [this]() -> std::string
               {
                   return bridge_.is_connected() ? std::string()
                                                 : "Connect to a vehicle first (PX4 Live panel)";
               }});
    plots.add({.label      = "Show Flight Modes",
               .command_id = kCmdShowModes,
               .on_click   = [this]() { set_show_flight_modes(!show_modes_); },
               .checked    = [this]() { return show_modes_; }});
    plots.add({.label      = "Show Events",
               .command_id = kCmdShowEvents,
               .on_click   = [this]() { set_show_events(!show_events_); },
               .checked    = [this]() { return show_events_; }});
    {
        // Plot > Time Origin: cascading submenu so the Plot menu fits 1280x720.
        spectra::ui::shell::MenuAction origin_menu;
        origin_menu.label   = "Time Origin";
        origin_menu.cascade = true;
        for (const TimeOrigin origin :
             {TimeOrigin::Boot, TimeOrigin::LogStart, TimeOrigin::Arming, TimeOrigin::Utc})
        {
            spectra::ui::shell::MenuAction item;
            item.label    = time_origin_name(origin);
            item.on_click = [this, origin]() { set_time_origin(origin); };
            item.enabled  = [this, origin]()
            { return origin == TimeOrigin::Boot || origin_offset_for(origin).has_value(); };
            item.checked = [this, origin]() { return time_origin_ == origin; };
            item.tooltip = [this, origin]() { return time_origin_unavailable_reason(origin); };
            origin_menu.submenu.push_back(std::move(item));
        }
        plots.add(std::move(origin_menu));
    }
    {
        // Plot > Comparison Time Origin + manual Δt offset for dual-log alignment.
        spectra::ui::shell::MenuAction comp_origin;
        comp_origin.label   = "Comparison Time Origin";
        comp_origin.cascade = true;
        comp_origin.enabled = [this]() { return comparison_open(); };
        for (const TimeOrigin origin :
             {TimeOrigin::Boot, TimeOrigin::LogStart, TimeOrigin::Arming, TimeOrigin::Utc})
        {
            spectra::ui::shell::MenuAction item;
            item.label    = time_origin_name(origin);
            item.on_click = [this, origin]() { set_comparison_time_origin(origin); };
            item.enabled  = [this]() { return comparison_open(); };
            item.checked  = [this, origin]() { return comparison_origin_ == origin; };
            comp_origin.submenu.push_back(std::move(item));
        }
        comp_origin.submenu.push_back({.separator = true});
        comp_origin.submenu.push_back(
            {.label    = "Manual Time Offset (Δt)...",
             .on_click = [this]() { comparison_offset_popup_requested_ = true; },
             .enabled  = [this]() { return comparison_open(); }});
        plots.add(std::move(comp_origin));
    }
    {
        // Both logs get the Arming origin, so the two flights line up.
        spectra::ui::shell::MenuAction align;
        align.label      = "Align Logs at Arming";
        align.command_id = kCmdAlignLogs;
        align.on_click   = [this]() { align_logs_at_arming(); };
        align.enabled    = [this]() { return comparison_open() && reader_.is_open(); };
        align.tooltip    = [this]() { return align_logs_unavailable_reason(); };
        plots.add(std::move(align));
    }
    plots.add_separator();
    plots.add({.label    = "Close All Plots",
               .on_click = [this]() { close_all_plots(); },
               .enabled =
                   [this]()
               {
                   const FigurePlots& fp = active_plots();
                   return !fp.groups.empty() || fp.mgr.field_count() > 0;
               }});
    plots.add({.label    = "Add Formula...",
               .on_click = [this]() { formula_popup_requested_ = true; },
               .enabled  = [this]() { return reader_.is_open(); },
               .tooltip =
                   [this]()
               {
                   return reader_.is_open() ? std::string("Plot an expression of logged fields")
                                            : std::string("Open a ULog first");
               }});
    plots.add({.label    = "Add Trajectory (XY)",
               .on_click = [this]() { add_trajectory_xy(); },
               .enabled  = [this]() { return can_add_trajectory_xy(); },
               .tooltip =
                   [this]()
               {
                   return can_add_trajectory_xy()
                              ? std::string("Plot North against East from the local position")
                              : std::string("The log has no vehicle_local_position");
               }});
    plots.add_separator();
    // Presets are files in the presets folder; the name is typed into a small
    // popup (draw_preset_popup), never chosen in an OS file dialog.
    plots.add({.label    = "Save Layout as Preset...",
               .on_click = [this]() { preset_popup_requested_ = true; },
               .enabled  = [this]()
               { return !cfg_.presets_dir.empty() && !active_plots().groups.empty(); }});
    plots.add({.label = kApplyPresetMenu, .cascade = true});
    presets_menu_dirty_ = true;

    auto& view = bar.menu("View");
    view.add({.label = "Navigation Rail",
              .on_click =
                  [this]()
              {
                  set_nav_rail_visible(!nav_rail_visible());
                  sync_layout_chrome();
              },
              .checked = [this]() { return nav_rail_visible(); }});
    view.add({.label = "Expand Rail",
              .on_click =
                  [this]()
              {
                  set_nav_rail_expanded(!nav_rail_expanded());
                  sync_layout_chrome();
              },
              .enabled = [this]() { return nav_rail_visible(); },
              .checked = [this]() { return nav_rail_expanded(); }});
    view.add_separator();
    view.add({.label = "Reset Dock Layout", .on_click = [this]() { request_dock_layout_reset(); }});
    view.add_separator();
    view.add(shared("Crosshair", "view.toggle_crosshair", Icon::Crosshair));
    view.add_separator();

    // Split panes, through the main app's commands so the menu, command
    // palette, pane tab "+" button and shortcuts behave the same.
    view.add(spectra::ui::shell::command_menu_item("Split Right", "view.split_right", registry));
    view.add(spectra::ui::shell::command_menu_item("Split Down", "view.split_down", registry));
    view.add(spectra::ui::shell::command_menu_item("Close Pane", "view.close_split", registry));
    view.add_separator();

    if (file_panel_)
    {
        view.add({.label = "Detach ULog Panel",
                  .on_click =
                      [this]()
                  {
                      if (file_panel_->is_detached())
                          file_panel_->attach();
                      else
                          file_panel_->detach();
                  },
                  .checked = [this]() { return file_panel_->is_detached(); }});
    }
    if (live_panel_)
    {
        view.add({.label = "Detach Live Panel",
                  .on_click =
                      [this]()
                  {
                      if (live_panel_->is_detached())
                          live_panel_->attach();
                      else
                          live_panel_->detach();
                  },
                  .checked = [this]() { return live_panel_->is_detached(); }});
    }

    auto& connection = bar.menu("Connection");
    connection.add({.label    = "Connect",
                    .on_click = [this]() { connect_live(); },
                    .enabled  = [this]() { return !bridge_.is_active(); }});
    connection.add({.label    = "Disconnect",
                    .on_click = [this]() { disconnect_live(); },
                    .enabled  = [this]() { return bridge_.is_active(); }});

    auto& tools = bar.menu("Tools");
    tools.add(shared("Measure", "tool.measure", Icon::Ruler));
    tools.add_separator();
    tools.add(shared("Appearance...", "panel.open_appearance", Icon::Palette));
    tools.add(shared("Command Palette", "app.command_palette", Icon::Search));

    spectra::ui::shell::add_help_items(
        bar.menu("Help"),
        registry,
        {.about_label = "About Spectra PX4", .about_command = kCmdAbout});
}

void Px4AppShell::refresh_recent_menu()
{
    if (!recent_menu_dirty_ || !is_initialized() || !menu_bar().has_menu("File"))
        return;
    recent_menu_dirty_ = false;

    std::vector<spectra::ui::shell::MenuAction> items;
    if (recent_.empty())
    {
        items.push_back({.label = "No Recent Files", .enabled = []() { return false; }});
    }
    else
    {
        for (const std::string& path : recent_.entries())
        {
            items.push_back({.label    = file_display_name(path),
                             .shortcut = recent_dir_hint(path),
                             .icon     = static_cast<uint16_t>(Icon::Clock),
                             .on_click = [this, path]() { open_recent(path); }});
        }
    }
    items.push_back({.separator = true});
    items.push_back({.label    = "Clear Recent Files",
                     .on_click = [this]() { clear_recent_files(); },
                     .enabled  = [this]() { return !recent_.empty(); }});

    for (auto& action : menu_bar().menu("File").items_mut())
    {
        if (action.label == kOpenRecentMenu)
        {
            action.submenu = std::move(items);
            break;
        }
    }
}

void Px4AppShell::refresh_presets_menu()
{
    if (!presets_menu_dirty_ || !is_initialized() || !menu_bar().has_menu("Plot"))
        return;
    presets_menu_dirty_ = false;

    std::vector<spectra::ui::shell::MenuAction> items;
    const auto                                  needs_log = [this]() { return reader_.is_open(); };
    const auto                                  log_hint  = [this]() -> std::string
    { return reader_.is_open() ? std::string() : std::string("Open a ULog first"); };

    // Built-in presets first, then the ones the user saved.
    for (const BuiltinPreset& preset : builtin_presets())
    {
        const std::string name = preset.name;
        const std::string tip  = preset.description;
        items.push_back({.label    = name,
                         .on_click = [this, name]() { apply_builtin_preset(name); },
                         .enabled  = needs_log,
                         .tooltip =
                             [tip, log_hint]()
                         {
                             const std::string why = log_hint();
                             return why.empty() ? tip : why;
                         }});
    }
    const std::vector<std::string> names = list_presets();
    if (!names.empty())
    {
        spectra::ui::shell::MenuAction sep;
        sep.separator = true;
        items.push_back(std::move(sep));
        for (const std::string& name : names)
        {
            // A saved preset named like a built-in one gets its own menu label.
            const std::string label = find_builtin_preset(name) ? name + " (saved)" : name;
            items.push_back({.label    = label,
                             .on_click = [this, name]() { apply_preset(name); },
                             .enabled  = needs_log,
                             .tooltip  = log_hint});
        }
        spectra::ui::shell::MenuAction del_menu;
        del_menu.label   = "Delete Saved Preset";
        del_menu.cascade = true;
        for (const std::string& name : names)
        {
            del_menu.submenu.push_back({.label    = name,
                                        .on_click = [this, name]()
                                        {
                                            std::error_code ec;
                                            std::filesystem::remove(
                                                std::filesystem::path(cfg_.presets_dir)
                                                    / (name + ".json"),
                                                ec);
                                            presets_menu_dirty_ = true;
                                        }});
        }
        items.push_back(std::move(del_menu));
        spectra::ui::shell::MenuAction rename_menu;
        rename_menu.label   = "Rename Saved Preset";
        rename_menu.cascade = true;
        for (const std::string& name : names)
            rename_menu.submenu.push_back({.label    = name,
                                           .on_click = [this, name]()
                                           {
                                               rename_preset_from_     = name;
                                               rename_popup_requested_ = true;
                                           }});
        items.push_back(std::move(rename_menu));
    }
    for (auto& action : menu_bar().menu("Plot").items_mut())
    {
        if (action.label == kApplyPresetMenu)
        {
            action.submenu = std::move(items);
            break;
        }
    }
}

// The preset name popup.  Drawn every frame at the top level (outside menu
// iteration), opened by the menu item through preset_popup_requested_.
void Px4AppShell::draw_preset_popup()
{
    if (preset_popup_requested_)
    {
        preset_popup_requested_ = false;
        preset_name_buf_[0]     = '\0';
        preset_error_.clear();
        preset_overwrite_armed_ = false;
        ImGui::OpenPopup(kSavePresetPopup);
    }
    if (!ImGui::BeginPopupModal(kSavePresetPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool edited  = ImGui::InputText("Name",
                                         preset_name_buf_,
                                         sizeof(preset_name_buf_),
                                         ImGuiInputTextFlags_EnterReturnsTrue);
    const bool entered = edited && ImGui::IsKeyPressed(ImGuiKey_Enter);
    if (ImGui::IsItemEdited())
    {
        preset_error_.clear();
        preset_overwrite_armed_ = false;
    }

    const std::string trimmed(preset_name_buf_);
    const auto        existing = list_presets();
    const bool        exists =
        !trimmed.empty() && std::find(existing.begin(), existing.end(), trimmed) != existing.end();
    if (exists)
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().warning),
                           "Preset '%s' already exists. Click Overwrite to replace it.",
                           trimmed.c_str());
    if (!preset_error_.empty())
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                           "%s",
                           preset_error_.c_str());

    const char* btn_label =
        (exists && preset_overwrite_armed_) ? "Confirm Overwrite" : (exists ? "Overwrite" : "Save");
    const bool save = ImGui::Button(btn_label) || entered;
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (save)
    {
        if (trimmed.empty())
        {
            preset_error_ = "Enter a preset name.";
        }
        else if (exists && !preset_overwrite_armed_)
        {
            preset_overwrite_armed_ = true;
        }
        else if (save_preset(preset_name_buf_))
        {
            ImGui::CloseCurrentPopup();
        }
        else
        {
            preset_error_ =
                last_session_error_.empty() ? "Could not save preset." : last_session_error_;
        }
    }
    else if (cancel)
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Plots > Presets > Rename Saved Preset > <name>: the new name, prefilled with the old one.
void Px4AppShell::draw_rename_preset_popup()
{
    constexpr const char* kRenamePopup = "Rename Preset";
    if (rename_popup_requested_)
    {
        rename_popup_requested_ = false;
        std::snprintf(rename_name_buf_,
                      sizeof(rename_name_buf_),
                      "%s",
                      rename_preset_from_.c_str());
        rename_error_.clear();
        ImGui::OpenPopup(kRenamePopup);
    }
    if (!ImGui::BeginPopupModal(kRenamePopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool entered =
        ImGui::InputText("New name",
                         rename_name_buf_,
                         sizeof(rename_name_buf_),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (ImGui::IsItemEdited())
        rename_error_.clear();
    if (!rename_error_.empty())
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                           "%s",
                           rename_error_.c_str());
    const bool ok = ImGui::Button("Rename") || entered;
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (ok)
    {
        if (rename_preset(rename_preset_from_, rename_name_buf_))
        {
            rename_preset_from_.clear();
            ImGui::CloseCurrentPopup();
        }
        else
            rename_error_ = "Pick a name no other preset has.";
    }
    else if (cancel)
    {
        rename_preset_from_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// The formula popup: one expression, an optional label, field quick-insert, an error line.
void Px4AppShell::draw_formula_popup()
{
    if (formula_popup_requested_)
    {
        formula_popup_requested_ = false;
        formula_name_buf_[0]     = '\0';
        formula_expr_buf_[0]     = '\0';
        formula_error_.clear();
        ImGui::OpenPopup(kFormulaPopup);
    }
    if (!ImGui::BeginPopupModal(kFormulaPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    const ImVec4 muted = spectra::ui::to_imvec4(spectra::ui::theme().text_secondary);
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(480.0f);
    const bool entered_expr = ImGui::InputText("Formula",
                                               formula_expr_buf_,
                                               sizeof(formula_expr_buf_),
                                               ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SetNextItemWidth(480.0f);
    const bool entered_name = ImGui::InputText("Label",
                                               formula_name_buf_,
                                               sizeof(formula_name_buf_),
                                               ImGuiInputTextFlags_EnterReturnsTrue);

    // Quick-insert field picker from loaded ULog so users don't have to memorize topic.field names
    if (reader_.is_open())
    {
        ImGui::SetNextItemWidth(480.0f);
        if (ImGui::BeginCombo("Insert Field", "Pick topic.field...", ImGuiComboFlags_HeightLarge))
        {
            const auto& mgr = active_plots().mgr;
            for (const auto& tkey : mgr.available_topics())
            {
                const auto [topic, multi_id] = Px4PlotManager::split_topic_key(tkey);
                for (const auto& fname : mgr.topic_fields(topic, multi_id))
                {
                    if (fname == "timestamp")
                        continue;
                    const std::string full = tkey + "." + fname;
                    if (ImGui::Selectable(full.c_str()))
                    {
                        std::string cur(formula_expr_buf_);
                        if (!cur.empty() && cur.back() != ' ' && cur.back() != '(')
                            cur += " ";
                        cur += full;
                        std::snprintf(formula_expr_buf_,
                                      sizeof(formula_expr_buf_),
                                      "%s",
                                      cur.c_str());
                    }
                }
            }
            ImGui::EndCombo();
        }
    }

    ImGui::TextColored(muted,
                       "Fields as topic.field, e.g. vehicle_local_position.vx * 2 + "
                       "sqrt(vehicle_local_position.vy)");
    if (!formula_error_.empty())
        ImGui::TextColored(spectra::ui::to_imvec4(spectra::ui::theme().error),
                           "%s",
                           formula_error_.c_str());

    const bool ok = ImGui::Button("OK") || entered_expr || entered_name;
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (ok)
    {
        if (add_formula(formula_name_buf_, formula_expr_buf_, formula_error_))
            ImGui::CloseCurrentPopup();
    }
    else if (cancel)
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Px4AppShell::draw_comparison_offset_popup()
{
    if (comparison_offset_popup_requested_)
    {
        comparison_offset_popup_requested_ = false;
        comparison_offset_edit_            = comparison_manual_offset_s_;
        ImGui::OpenPopup(kCompOffsetPopup);
    }
    if (!ImGui::BeginPopupModal(kCompOffsetPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::TextUnformatted("Shift comparison log X time by Δt seconds (subtracted from Log B):");
    ImGui::SetNextItemWidth(220.0f);
    // Only Enter in the field applies: InputDouble also returns true when a
    // -/+ step button changes the value, which must not close the popup.
    ImGui::InputDouble("Offset [s]", &comparison_offset_edit_, 0.1, 1.0, "%.3f");
    const bool entered = ImGui::IsItemDeactivated()
                         && (ImGui::IsKeyPressed(ImGuiKey_Enter, false)
                             || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
    const bool apply = ImGui::Button("Apply") || entered;
    ImGui::SameLine();
    if (ImGui::Button("Reset 0"))
        comparison_offset_edit_ = 0.0;
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (apply)
    {
        set_comparison_manual_offset(comparison_offset_edit_);
        ImGui::CloseCurrentPopup();
    }
    else if (cancel)
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

bool Px4AppShell::export_csv_with_dialog()
{
    if (!reader_.is_open() || active_plots().groups.empty())
        return false;
    Px4CsvExportOptions opts;
    opts.boot_time = (time_origin_ == TimeOrigin::Boot);
    for (const auto& g : active_plots().groups)
    {
        for (const auto& f : g.fields)
        {
            if (f.live || f.log_id != 0 || f.topic.empty())
                continue;
            const std::string tkey =
                f.multi_id > 0 ? (f.topic + "[" + std::to_string(f.multi_id) + "]") : f.topic;
            const std::string col = tkey + "." + f.key().path();
            if (std::find(opts.columns.begin(), opts.columns.end(), col) == opts.columns.end())
                opts.columns.push_back(col);
        }
    }
    if (opts.columns.empty())
    {
        if (toasts_)
            toasts_->warning("No logged fields to export", "Plot at least one ULog field first.");
        return false;
    }
    const std::filesystem::path src(reader_.metadata().path);
    const std::string           out_path =
        (src.parent_path() / (src.stem().string() + "_export.csv")).string();
    std::ostringstream err_stream;
    if (px4_export_csv_file(reader_.metadata().path, out_path, opts, err_stream) == 0)
    {
        if (toasts_)
            toasts_->success("Exported CSV", out_path);
        return true;
    }
    if (toasts_)
        toasts_->warning("CSV export failed", err_stream.str());
    return false;
}

void Px4AppShell::run_command(const char* id)
{
    if (cmd_registry_)
        cmd_registry_->execute(id);
}

void Px4AppShell::register_commands(spectra::CommandRegistry& registry,
                                    spectra::ShortcutManager& shortcuts)
{
    cmd_registry_ = &registry;
    shortcut_mgr_ = &shortcuts;

    // No key: Ctrl+O is the main app's File > Open..., which opens ULogs
    // here (main.cpp routes them to this shell), as in Spectra.
    registry.register_command(
        kCmdOpenUlog,
        "Open ULog...",
        [this]() { open_ulog_with_dialog(); },
        "",
        "File",
        static_cast<uint16_t>(Icon::FolderOpen));

    registry.register_command(
        kCmdOpenComparison,
        "Open Comparison Log...",
        [this]() { open_comparison_with_dialog(); },
        "",
        "File",
        static_cast<uint16_t>(Icon::FolderOpen));
    registry.register_command(
        kCmdCloseComparison,
        "Close Comparison Log",
        [this]() { close_comparison_ulog(); },
        "",
        "File");
    registry.register_command(
        kCmdAlignLogs,
        "Align Logs at Arming",
        [this]() { align_logs_at_arming(); },
        "",
        "Plot");

    registry.register_command(
        kCmdShowModes,
        "Show Flight Modes",
        [this]() { set_show_flight_modes(!show_modes_); },
        "",
        "Plot");
    registry.register_command(
        kCmdShowEvents,
        "Show Events",
        [this]() { set_show_events(!show_events_); },
        "",
        "Plot");
    registry.register_command(
        "px4.plots.auto_plot",
        "Auto Plot ULog",
        [this]() { auto_plot_ulog(); },
        "",
        "Plot");
    registry.register_command(
        "px4.plots.link_x",
        "Toggle Link X Axes",
        [this]() { set_link_x(!link_x_); },
        "",
        "Plot");
    registry.register_command(
        "px4.plots.follow_live",
        "Toggle Follow Live Data",
        [this]() { set_follow_live(!follow_live_); },
        "",
        "Plot");
    registry.register_command(
        "px4.plots.add_formula",
        "Add Formula...",
        [this]() { formula_popup_requested_ = true; },
        "",
        "Plot");
    registry.register_command(
        "px4.plots.add_trajectory",
        "Add Trajectory (XY)",
        [this]() { add_trajectory_xy(); },
        "",
        "Plot");
    registry.register_command(
        "px4.plots.close_all",
        "Close All Plots",
        [this]() { close_all_plots(); },
        "",
        "Plot");
    registry.register_command(
        kCmdExportCsv,
        "Export Plotted Fields to CSV",
        [this]() { export_csv_with_dialog(); },
        "",
        "File");
    registry.register_command(
        kCmdAbout,
        "About Spectra PX4",
        [this]()
        {
            if (spectra::ImGuiIntegration* ui = chrome_integration())
                ui->show_about("Spectra PX4",
                               "PX4 flight logs (ULog) and live MAVLink telemetry, plotted on "
                               "the Spectra engine");
        },
        "",
        "App",
        static_cast<uint16_t>(Icon::Info));
    registry.register_command(
        "px4.live.connect",
        "Connect Live MAVLink",
        [this]() { connect_live(); },
        "",
        "Connection");
    registry.register_command(
        "px4.live.disconnect",
        "Disconnect Live MAVLink",
        [this]() { disconnect_live(); },
        "",
        "Connection");
    registry.register_command(
        "px4.view.reset_layout",
        "Reset Dock Layout",
        [this]() { request_dock_layout_reset(); },
        "",
        "View");
}

void Px4AppShell::hide_core_commands(spectra::CommandRegistry& registry,
                                     spectra::ShortcutManager& shortcuts)
{
    // The app has no inspector: the first four would open an empty panel
    // beside its own.  Help > About names spectra-px4 (px4.help.about).
    for (const char* id : {"view.fullscreen",
                           "panel.toggle_inspector",
                           "series.edit_style",
                           "axes.edit_properties",
                           "help.about"})
    {
        shortcuts.unbind_command(id);
        registry.unregister_command(id);
    }
}

std::span<const spectra::CommandEquivalent> Px4AppShell::core_command_equivalents()
{
    static constexpr spectra::CommandEquivalent kEquivalents[] = {
        {"file.export_csv", kCmdExportCsv},   // File > Export > CSV Data...
        {"help.about", kCmdAbout},            // Help > About
    };
    return kEquivalents;
}

void Px4AppShell::unregister_commands()
{
    if (cmd_registry_)
    {
        cmd_registry_->unregister_command(kCmdOpenUlog);
        cmd_registry_->unregister_command(kCmdOpenComparison);
        cmd_registry_->unregister_command(kCmdCloseComparison);
        cmd_registry_->unregister_command(kCmdAlignLogs);
        cmd_registry_->unregister_command(kCmdShowModes);
        cmd_registry_->unregister_command(kCmdShowEvents);
        cmd_registry_->unregister_command("px4.plots.auto_plot");
        cmd_registry_->unregister_command("px4.plots.link_x");
        cmd_registry_->unregister_command("px4.plots.follow_live");
        cmd_registry_->unregister_command("px4.plots.add_formula");
        cmd_registry_->unregister_command("px4.plots.add_trajectory");
        cmd_registry_->unregister_command("px4.plots.close_all");
        cmd_registry_->unregister_command(kCmdExportCsv);
        cmd_registry_->unregister_command(kCmdAbout);
        cmd_registry_->unregister_command("px4.live.connect");
        cmd_registry_->unregister_command("px4.live.disconnect");
        cmd_registry_->unregister_command("px4.view.reset_layout");
    }
    shortcut_mgr_ = nullptr;
    cmd_registry_ = nullptr;
}

void Px4AppShell::on_populate_nav_rail(spectra::ui::shell::NavRail& rail)
{
    // Custom items already cover every registered panel; listing the registry
    // too would show each panel twice.
    rail.set_show_registry_panels(false);

    spectra::ui::shell::NavItem ulog_item;
    ulog_item.id        = "px4.nav.ulog_file";
    ulog_item.label     = "ULog File";
    ulog_item.icon      = Icon::FileText;
    ulog_item.is_active = [this]() { return panel_visible("px4.ulog_file"); };
    ulog_item.on_click  = [this]() { panels().toggle("px4.ulog_file"); };
    rail.add_custom_item(std::move(ulog_item));

    spectra::ui::shell::NavItem live_item;
    live_item.id        = "px4.nav.live_connection";
    live_item.label     = "PX4 Live";
    live_item.icon      = Icon::Link;
    live_item.is_active = [this]() { return panel_visible("px4.live_connection"); };
    live_item.on_click  = [this]() { panels().toggle("px4.live_connection"); };
    rail.add_custom_item(std::move(live_item));

    spectra::ui::shell::NavItem sep;
    sep.label             = "##px4_nav_sep";
    sep.is_section_header = true;
    rail.add_custom_item(std::move(sep));

    // Same name as spectra-ros's button.
    spectra::ui::shell::NavItem reset_item;
    reset_item.id       = "px4.nav.reset_layout";
    reset_item.label    = "Reset Layout";
    reset_item.tooltip  = "Reset Dock Layout";
    reset_item.icon     = Icon::Refresh;
    reset_item.on_click = [this]() { request_dock_layout_reset(); };
    rail.add_custom_item(std::move(reset_item));

    // Settings and Help end the rail, as in Spectra and spectra-ros.
    spectra::ui::shell::NavItem sep2;
    sep2.label             = "##px4_nav_sep2";
    sep2.is_section_header = true;
    rail.add_custom_item(std::move(sep2));
    rail.add_custom_item(
        spectra::ui::shell::settings_rail_item([this]() { return chrome_integration(); }));
    rail.add_custom_item(spectra::ui::shell::help_rail_item([this]() { return cmd_registry_; }));
}

void Px4AppShell::on_default_layout(unsigned int dockspace_id)
{
    #ifdef IMGUI_HAS_DOCK
    if (dockspace_id == 0)
        return;

    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, ImGui::GetWindowSize());

    ImGuiID dock_left = 0;
    ImGuiID dock_main = 0;
    // Wide enough for the five tabs of the ULog panel (Topics ... Parameters, Log) to read in
    // full at the default window size.
    ImGui::DockBuilderSplitNode(dockspace_id,
                                ImGuiDir_Left,
                                kDefaultLeftDockFraction,
                                &dock_left,
                                &dock_main);

    ImGui::DockBuilderDockWindow("ULog File", dock_left);
    ImGui::DockBuilderDockWindow("PX4 Live", dock_left);

    ImGui::DockBuilderFinish(dockspace_id);

    if (file_panel_)
        file_panel_->set_dock_id(dockspace_id);
    if (live_panel_)
        live_panel_->set_dock_id(dockspace_id);
    #else
    (void)dockspace_id;
    if (file_panel_)
        file_panel_->set_dock_id(dockspace_id);
    if (live_panel_)
        live_panel_->set_dock_id(dockspace_id);
    #endif
}

void Px4AppShell::on_build_status_bar(spectra::ui::shell::StatusBar& bar)
{
    bar.clear();

    // Each status column is a third of the bar: its text is built from whole items that fit
    // the width the column has, least important dropped first, never cut mid-word.
    auto column = [](std::function<std::vector<StatusItem>()> make_items)
    {
        return [make_items = std::move(make_items)]()
        {
            const std::vector<StatusItem> items = make_items();
            if (items.empty())
                return;
            const std::string line = fit_status_line(items,
                                                     ImGui::GetContentRegionAvail().x,
                                                     [](const std::string& t)
                                                     { return ImGui::CalcTextSize(t.c_str()).x; });
            if (!line.empty())
                ImGui::TextUnformatted(line.c_str());
        };
    };

    bar.add_segment({.align   = spectra::ui::shell::StatusAlign::Left,
                     .draw_fn = column([this]() { return log_status_items(); })});

    bar.add_segment(
        {.align   = spectra::ui::shell::StatusAlign::Center,
         .draw_fn = column(
             [this]()
             {
                 std::vector<StatusItem> items;
                 if (reader_.is_open())
                 {
                     items.push_back({"Topics: " + std::to_string(reader_.topic_count()), 0});
                     items.push_back(
                         {"Messages: " + std::to_string(reader_.metadata().message_count), 1});
                 }
                 return items;
             })});

    bar.add_segment({.align   = spectra::ui::shell::StatusAlign::Right,
                     .draw_fn = column(
                         [this]()
                         {
                             std::vector<StatusItem> items;
                             if (bridge_.is_receiving())
                             {
                                 char buf[160];
                                 std::snprintf(buf,
                                               sizeof(buf),
                                               "Live: %s (%.0f msg/s)",
                                               bridge_.endpoint().to_string().c_str(),
                                               bridge_.message_rate());
                                 items.push_back({buf, 0});
                             }
                             size_t field_total = 0;
                             for (const auto& g : active_plots().groups)
                                 field_total += g.fields.size();
                             if (field_total == 0)
                                 field_total = active_plots().mgr.field_count();
                             items.push_back({"Fields: " + std::to_string(field_total), 1});
                             return items;
                         })});
}
#endif

}   // namespace spectra::adapters::px4
