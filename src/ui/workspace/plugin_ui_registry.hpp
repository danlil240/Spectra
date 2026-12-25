#pragma once

// plugin_ui_registry.hpp — panels and menu items that C plugins (plugin API
// 2.3) add to the host window: the window whose command registry the
// PluginManager uses.  When that window closes, App reloads the plugins into
// the next window (release_plugin_ui_host), which re-registers them there.
//
// Registrations take effect at the next sync(), which the host window calls
// once per frame outside drawing: a plugin can be loaded, disabled or
// unloaded from the Plugins panel or a menu item, i.e. while panels and menus
// are being drawn, and the registry and menus must not change under them.  A
// panel whose plugin was unloaded or disabled never calls into the plugin
// again, even before that sync.

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ui/workspace/plugin_api.hpp"

namespace spectra
{

class CommandRegistry;

namespace ui::shell
{
class PanelRegistry;
class MenuBar;
}   // namespace ui::shell

class PluginUiRegistry
{
   public:
    PluginUiRegistry();
    ~PluginUiRegistry();

    PluginUiRegistry(const PluginUiRegistry&)            = delete;
    PluginUiRegistry& operator=(const PluginUiRegistry&) = delete;

    // The host window's registries (any may be null: nothing is installed).
    // Call this when the previous window is going away, while its registries
    // still exist.  Panels and items installed there are left there, dead; those
    // of plugins that stay loaded are installed in the new host by sync(), a
    // panel shown or hidden as it was.
    void set_host(ui::shell::PanelRegistry* panels,
                  ui::shell::MenuBar*       menus,
                  CommandRegistry*          commands);

    // C ABI return codes: 0 ok, -1 bad argument, -2 ImGui version mismatch,
    // -3 duplicate id, -4 unknown command.
    int add_panel(const SpectraPanelDesc* desc, const void* owner);
    // @p menu_path is "Menu/Item" or "Menu/Submenu/Item".
    int add_menu_item(const char* menu_path, const char* command_id, const void* owner);

    void remove_owner(const void* owner);
    void set_owner_enabled(const void* owner, bool enabled);

    // Applies pending changes to the host window.  Call outside drawing.
    // Returns true when anything changed.
    bool sync();

    size_t panel_count() const;

    // Number of panels of @p owner, and the menu of each of its menu items.
    size_t                   panels_of(const void* owner) const;
    std::vector<std::string> menus_of(const void* owner) const;

   private:
    struct PanelState;
    static void draw_guarded(PanelState& state);
    struct PanelRecord;
    struct ItemRecord;

    bool remove_panel_from_host(PanelRecord& rec);
    bool remove_item_from_host(ItemRecord& rec);

    ui::shell::PanelRegistry* panels_   = nullptr;
    ui::shell::MenuBar*       menus_    = nullptr;
    CommandRegistry*          commands_ = nullptr;

    std::vector<PanelRecord> panel_records_;
    std::vector<ItemRecord>  item_records_;
    std::vector<std::string> created_menus_;   // top-level menus this registry added
    bool                     dirty_ = false;
};

}   // namespace spectra
