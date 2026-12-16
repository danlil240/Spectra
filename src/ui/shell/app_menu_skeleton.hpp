#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <functional>
    #include <initializer_list>
    #include <string>
    #include <string_view>
    #include <vector>

    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/nav_rail.hpp"

namespace spectra
{
class CommandRegistry;
class ImGuiIntegration;
class UndoManager;
}   // namespace spectra

// The menu bar and rail parts the three Spectra apps (spectra, spectra-px4,
// spectra-ros) share, built once here so they read the same in each app.
namespace spectra::ui::shell
{
// Top-level menus, in order: File, Edit, View, Plot, then the app's own
// menus (spectra: Axes, Transforms; spectra-px4: Connection), then Tools, Help.
std::vector<std::string> app_menu_order(std::initializer_list<std::string_view> app_menus = {});

// Creates the (empty) top-level menus of app_menu_order() in that order, so the
// menu builder can fill them in any order.
void add_menu_skeleton(MenuBar& bar, std::initializer_list<std::string_view> app_menus = {});

// The shells get the window's command registry (and undo history) after their
// menus are built, so the items look them up when drawn or clicked.
using RegistrySource = std::function<spectra::CommandRegistry*()>;
using UndoSource     = std::function<spectra::UndoManager*()>;

// Menu item that runs @p command_id, shows its shortcut, and is greyed out
// while the command is not registered.
MenuAction command_menu_item(std::string    label,
                             std::string    command_id,
                             RegistrySource registry,
                             uint16_t       icon = 0);

// Edit > Undo / Redo, naming the step ("Undo Paste Series"), greyed out when
// there is none.
void add_undo_redo_items(Menu& edit, RegistrySource registry, UndoSource undo);

// File > Export cascade: Export Figure..., Export Again, the image / PDF / CSV
// formats and the shareable layout.  @p csv_command is the app's CSV export
// ("file.export_csv" in Spectra); @p enabled greys an item out (no figure open).
MenuAction figure_export_menu(RegistrySource registry,
                              std::string    csv_command = "file.export_csv",
                              std::function<bool(const std::string& id)> enabled = {});

inline constexpr const char* EXPORT_MENU_LABEL = "Export";

// Help: Keyboard Shortcuts and Mouse Gestures (F1), Online Documentation,
// then About <app>.
struct HelpMenuOptions
{
    std::string about_label   = "About Spectra";
    std::string about_command = "help.about";
    // App items placed after the shared ones, before About.
    std::vector<MenuAction> app_items = {};
};
void add_help_items(Menu& help, RegistrySource registry, const HelpMenuOptions& options = {});

// Rail buttons every app ends with: Settings (the Settings window) and Help
// (the shortcut sheet), in that order.
NavItem settings_rail_item(std::function<spectra::ImGuiIntegration*()> imgui);
NavItem help_rail_item(RegistrySource registry);
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
