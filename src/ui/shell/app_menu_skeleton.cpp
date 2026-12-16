#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/app_menu_skeleton.hpp"

    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/settings/settings_panel.hpp"
    #include "ui/theme/icons.hpp"

namespace spectra::ui::shell
{
std::vector<std::string> app_menu_order(std::initializer_list<std::string_view> app_menus)
{
    std::vector<std::string> order = {"File", "Edit", "View", "Plot"};
    for (std::string_view name : app_menus)
        order.emplace_back(name);
    order.emplace_back("Tools");
    order.emplace_back("Help");
    return order;
}

void add_menu_skeleton(MenuBar& bar, std::initializer_list<std::string_view> app_menus)
{
    for (const std::string& name : app_menu_order(app_menus))
        bar.menu(name);
}

MenuAction command_menu_item(std::string    label,
                             std::string    command_id,
                             RegistrySource registry,
                             uint16_t       icon)
{
    MenuAction action;
    action.label      = std::move(label);
    action.command_id = std::move(command_id);
    action.icon       = icon;
    action.on_click   = [registry, id = action.command_id]()
    {
        if (spectra::CommandRegistry* r = registry ? registry() : nullptr)
            r->execute(id);
    };
    action.enabled = [registry, id = action.command_id]()
    {
        const spectra::CommandRegistry* r = registry ? registry() : nullptr;
        return r && r->find(id) != nullptr;
    };
    return action;
}

void add_undo_redo_items(Menu& edit, RegistrySource registry, UndoSource undo)
{
    auto step = [undo](bool redo_step) -> std::string
    {
        const spectra::UndoManager* u    = undo ? undo() : nullptr;
        const char*                 verb = redo_step ? "Redo" : "Undo";
        if (!u || !(redo_step ? u->can_redo() : u->can_undo()))
            return verb;
        const std::string what = redo_step ? u->redo_description() : u->undo_description();
        return what.empty() ? std::string(verb) : std::string(verb) + " " + what;
    };
    for (const bool redo_step : {false, true})
    {
        MenuAction action =
            command_menu_item(redo_step ? "Redo" : "Undo",
                              redo_step ? "edit.redo" : "edit.undo",
                              registry,
                              static_cast<uint16_t>(redo_step ? Icon::Redo : Icon::Undo));
        action.dynamic_label = [step, redo_step]() { return step(redo_step); };
        // Without an undo history (not wired yet) the command decides.
        action.enabled = [undo, redo_step, has = action.enabled]()
        {
            if (!has())
                return false;
            const spectra::UndoManager* u = undo ? undo() : nullptr;
            return !u || (redo_step ? u->can_redo() : u->can_undo());
        };
        edit.add(std::move(action));
    }
}

MenuAction figure_export_menu(RegistrySource                             registry,
                              std::string                                csv_command,
                              std::function<bool(const std::string& id)> enabled)
{
    auto item = [&](const char* label, const std::string& id)
    {
        MenuAction action = command_menu_item(label, id, registry);
        if (enabled)
            action.enabled = [has = action.enabled, enabled, id]() { return has() && enabled(id); };
        return action;
    };

    // Export Figure... is the dialog with size / DPI / theme / style and a
    // preview; the format items open it with that format selected, and
    // Export Again repeats the last export of this figure.
    MenuAction exp;
    exp.label   = EXPORT_MENU_LABEL;
    exp.icon    = static_cast<uint16_t>(Icon::Export);
    exp.cascade = true;
    exp.submenu.push_back(item("Export Figure...", "file.export_dialog"));
    exp.submenu.push_back(item("Export Again", "file.export_again"));
    exp.submenu.push_back({.separator = true});
    exp.submenu.push_back(item("PNG Image...", "file.export_png"));
    exp.submenu.push_back(item("SVG Image...", "file.export_svg"));
    exp.submenu.push_back(item("PDF Document...", "file.export_pdf"));
    exp.submenu.push_back(item("CSV Data...", csv_command));
    exp.submenu.push_back(item("Accessible HTML Table...", "data.export_html_table"));
    exp.submenu.push_back({.separator = true});
    exp.submenu.push_back(item("Shareable Layout (no data)...", "file.save_layout"));
    return exp;
}

void add_help_items(Menu& help, RegistrySource registry, const HelpMenuOptions& options)
{
    help.add(command_menu_item("Keyboard Shortcuts and Mouse Gestures",
                               "help.shortcuts",
                               registry,
                               static_cast<uint16_t>(Icon::Keyboard)));
    help.add(command_menu_item("Online Documentation",
                               "help.show",
                               registry,
                               static_cast<uint16_t>(Icon::Help)));
    for (const MenuAction& item : options.app_items)
        help.add(item);
    help.add_separator();
    help.add(command_menu_item(options.about_label,
                               options.about_command,
                               registry,
                               static_cast<uint16_t>(Icon::Info)));
}

NavItem settings_rail_item(std::function<spectra::ImGuiIntegration*()> imgui)
{
    NavItem item;
    item.icon      = Icon::Settings;
    item.label     = "Settings";
    item.id        = "core.settings";
    item.tooltip   = "Settings";
    item.is_active = [imgui]()
    {
        spectra::ImGuiIntegration* ui = imgui ? imgui() : nullptr;
        return ui && ui->settings_panel() && ui->settings_panel()->is_visible();
    };
    item.on_click = [imgui]()
    {
        spectra::ImGuiIntegration* ui = imgui ? imgui() : nullptr;
        if (ui && ui->settings_panel())
            ui->settings_panel()->set_visible(!ui->settings_panel()->is_visible());
    };
    return item;
}

NavItem help_rail_item(RegistrySource registry)
{
    NavItem item;
    item.icon      = Icon::Help;
    item.label     = "Help";
    item.id        = "help";
    item.tooltip   = "Shortcuts and help";
    item.is_active = []() { return false; };
    item.on_click  = [registry]()
    {
        if (spectra::CommandRegistry* r = registry ? registry() : nullptr)
            r->execute("help.shortcuts");
    };
    return item;
}
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
