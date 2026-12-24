#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <cstdint>
    #include <deque>
    #include <functional>
    #include <span>
    #include <string>
    #include <string_view>
    #include <vector>

    #include "ui/imgui/imgui_integration.hpp"

namespace spectra::ui::shell
{
struct MenuAction
{
    std::string label{};
    // Explicit shortcut text. When empty and command_id is set, the shortcut is
    // looked up from the live shortcut bindings at draw time (see ShortcutResolver).
    std::string shortcut{};
    // Set = the label is computed each time the menu is drawn ("Undo Paste
    // series"); `label` stays the fallback and the id used in logs.
    std::function<std::string()> dynamic_label{};
    // Command-registry id this item runs; used only for the shortcut lookup.
    std::string command_id{};
    // ui::Icon codepoint drawn in the icon column (0 = none).
    uint16_t              icon = 0;
    std::function<void()> on_click{};
    std::function<bool()> enabled{};
    std::function<bool()> checked{};
    // Hover text, also shown while the item is disabled (why it is).
    std::function<std::string()> tooltip{};
    bool                         separator = false;
    std::vector<MenuAction>      submenu{};
    // Command bar: draw `submenu` as a cascading menu that opens on hover
    // ("Export ▸").  Without it the submenu is flattened into a section.
    bool cascade = false;
    // Command bar, flattened submenu only: put `label` above the section as a caption.
    bool section_heading = false;
};

class Menu
{
   public:
    explicit Menu(std::string name);

    const std::string&             name() const;
    Menu&                          add(MenuAction action);
    void                           add_separator();
    const std::vector<MenuAction>& items() const;
    std::vector<MenuAction>&       items_mut();
    void                           remove_submenu(std::string_view label);
    // Removes every item bound to @p command_id; false when there was none.
    bool remove_item(std::string_view command_id);

    // Items the app builds each time the menu is drawn (Spectra's Axes and
    // Transforms), drawn instead of items().
    using ItemSource = std::function<std::vector<spectra::ImGuiIntegration::MenuItem>()>;
    void              set_item_source(ItemSource source) { item_source_ = std::move(source); }
    const ItemSource& item_source() const { return item_source_; }

   private:
    std::string             name_;
    std::vector<MenuAction> items_;
    ItemSource              item_source_;
};

class Panel;
class PanelRegistry;

// Maps a command id to the shortcut text shown in a menu (empty = no shortcut).
using ShortcutResolver = std::function<std::string(const std::string& command_id)>;

// Optional overrides for the panel items built by MenuBar::bind_panel_registry.
// Shells whose panels mirror state owned elsewhere route visibility and toggling
// through these so the checkmark and the click agree with the real panel.
struct PanelMenuHooks
{
    std::function<bool(const std::string& panel_id)>        is_visible{};
    std::function<void(const std::string& panel_id)>        toggle{};
    std::function<std::string(const std::string& panel_id)> command_id{};
    // Which panels get an item (all when unset).
    std::function<bool(const Panel& panel)> include{};
    // Draw the panel items as a cascading "Panels ▸" submenu instead of a
    // section of the parent menu (keeps a long View menu short).
    bool cascade = false;
};

class MenuBar
{
   public:
    Menu& menu(std::string_view name);
    bool  has_menu(std::string_view name) const;
    // Removes a whole top-level menu.  References to other menus stay valid
    // only when the removed one was the last; take them again afterwards.
    bool                     remove_menu(std::string_view name);
    std::vector<std::string> menu_names() const;

    // Builds a checkable submenu from a SNAPSHOT of the registry's current panels.
    // The PanelRegistry must outlive this MenuBar and stay valid while menu callbacks
    // run. Panels registered after this call do not appear until bind_panel_registry
    // is called again.
    void bind_panel_registry(PanelRegistry&   registry,
                             std::string_view top_level     = "View",
                             std::string_view submenu_label = "Panels",
                             PanelMenuHooks   hooks         = {});

    // Renders top-level menus in the current ImGui window (command bar style).
    // draw_fn renders a menu (e.g. hover-switch popups) and calls items() for
    // its rows only while the menu is open: building them asks every item
    // whether it can run, which is too much work for every frame.
    // With label_width (the drawn width of a menu's button) the menus that a
    // narrow window has no room for are together in a last menu, "More".
    void draw_inline(
        const std::function<void(const char*                                   label,
                                 const spectra::ImGuiIntegration::MenuItemsFn& items)>& draw_fn,
        const std::function<float(const char*)>& label_width = {}) const;

    // How many menus fit side by side in @p available; when not all do, there
    // is room for one of width @p more after them.
    static size_t menus_that_fit(std::span<const float> widths,
                                 float                  spacing,
                                 float                  more,
                                 float                  available);

    // The items of the menus from the @p first on, each group under its name.
    std::vector<spectra::ImGuiIntegration::MenuItem> imgui_items_from(size_t first) const;

    // A menu's items as drawn: its item source, or its actions with their shortcuts.
    std::vector<spectra::ImGuiIntegration::MenuItem> imgui_items(const Menu& menu) const;

    void set_trailing_draw(std::function<void()> fn);

    // Supplies shortcut text for items that name a command_id but no explicit shortcut.
    void                    set_shortcut_resolver(ShortcutResolver fn);
    const ShortcutResolver& shortcut_resolver() const { return shortcut_resolver_; }

    // Vision command-bar frame + inline menus (requires bound ImGuiIntegration).
    void draw_command_bar(spectra::ImGuiIntegration* imgui);

    void draw();

   private:
    std::deque<Menu>      menus_;
    std::function<void()> trailing_draw_;
    ShortcutResolver      shortcut_resolver_;
};

// Shared converter for Vision command-bar menu rendering. Submenus are flattened
// into their own separated section; shortcut text comes from MenuAction::shortcut,
// or from `resolve_shortcut(command_id)` when that is empty.
std::vector<spectra::ImGuiIntegration::MenuItem> to_imgui_menu_items(
    const std::vector<MenuAction>& actions,
    const ShortcutResolver&        resolve_shortcut = {});
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
