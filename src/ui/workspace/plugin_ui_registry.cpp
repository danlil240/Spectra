// plugin_ui_registry.cpp — panels and menu items of C plugins (API 2.3).

#include "ui/overlay/overlay_scale.hpp"
#include "ui/workspace/plugin_ui_registry.hpp"

#include <algorithm>
#include <optional>

#include "core/plugin_guard.hpp"
#include "ui/commands/command_registry.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
#endif

namespace spectra
{

// Shared with the panel's draw callback, so an unloaded or disabled plugin is
// never called even while its panel is still in the registry.
struct PluginUiRegistry::PanelState
{
    std::string        title;
    SpectraPanelDrawFn draw      = nullptr;
    void*              user_data = nullptr;
    bool               alive     = true;
    bool               enabled   = true;
};

#ifdef SPECTRA_USE_IMGUI
// Draws a plugin's panel.  When the plugin throws or crashes, ImGui's stacks
// are put back as they were, and the panel stays empty until the plugin is
// disabled and enabled again.
void PluginUiRegistry::draw_guarded(PanelState& state)
{
    ImGuiErrorRecoveryState before;
    ImGui::ErrorRecoveryStoreState(&before);
    const auto result =
        plugin_guard_invoke(state.title.c_str(),
                            [&]() { state.draw(state.user_data, ImGui::GetCurrentContext()); });
    if (result == PluginCallResult::Success)
        return;
    state.enabled                      = false;
    ImGuiIO&   io                      = ImGui::GetIO();
    const bool assert_was              = io.ConfigErrorRecoveryEnableAssert;
    io.ConfigErrorRecoveryEnableAssert = false;
    ImGui::ErrorRecoveryTryToRecoverState(&before);
    io.ConfigErrorRecoveryEnableAssert = assert_was;
}
#endif

// Plain data only until sync(): on Windows add_panel() runs in the plugin's
// own copy of this code, and anything polymorphic it created (a shared_ptr
// control block) would be released after the plugin is unloaded.  sync() runs
// in the host and creates `state` there.
struct PluginUiRegistry::PanelRecord
{
    std::string                 id;
    std::string                 title;
    std::string                 category;
    SpectraPanelDrawFn          draw            = nullptr;
    void*                       user_data       = nullptr;
    int                         slot            = SPECTRA_DOCK_FLOATING;
    bool                        default_visible = false;
    bool                        alive           = true;
    bool                        enabled         = true;
    const void*                 owner           = nullptr;
    std::shared_ptr<PanelState> state;   // created by sync()
    ui::shell::PanelRegistry*   installed_in = nullptr;
    std::optional<bool>         shown;   // in the window it was in before
};

struct PluginUiRegistry::ItemRecord
{
    std::string         menu;
    std::string         submenu;   // empty: the item is directly in `menu`
    std::string         label;
    std::string         command_id;
    const void*         owner        = nullptr;
    bool                alive        = true;
    ui::shell::MenuBar* installed_in = nullptr;
};

PluginUiRegistry::PluginUiRegistry()  = default;
PluginUiRegistry::~PluginUiRegistry() = default;

void PluginUiRegistry::set_host(ui::shell::PanelRegistry* panels,
                                ui::shell::MenuBar*       menus,
                                CommandRegistry*          commands)
{
    if (panels != panels_ || menus != menus_)
    {
        // The previous host is going away: forget what was installed there
        // (a new registry may even reuse its address).
        for (auto& rec : panel_records_)
        {
#ifdef SPECTRA_USE_IMGUI
            if (rec.installed_in && rec.installed_in == panels_)
                if (const ui::shell::Panel* panel = panels_->find(rec.id))
                    rec.shown = panel->visible();
#endif
            rec.installed_in = nullptr;
            if (rec.state)
                rec.state->alive = false;
            rec.state.reset();   // sync() makes a new one for the new host
        }
        for (auto& rec : item_records_)
            rec.installed_in = nullptr;
        created_menus_.clear();
    }
    panels_   = panels;
    menus_    = menus;
    commands_ = commands;
    dirty_    = true;
}

int PluginUiRegistry::add_panel(const SpectraPanelDesc* desc, const void* owner)
{
    if (!desc || !desc->id || !desc->id[0] || !desc->title || !desc->title[0] || !desc->draw)
        return -1;
    if (desc->slot < SPECTRA_DOCK_FLOATING || desc->slot > SPECTRA_DOCK_BOTTOM)
        return -1;
#ifdef SPECTRA_USE_IMGUI
    if (desc->imgui_version != IMGUI_VERSION_NUM)
        return -2;
#else
    return -2;   // no ImGui in this build: nothing could draw the panel
#endif
    const std::string id = desc->id;
    for (const auto& rec : panel_records_)
    {
        if (rec.alive && rec.id == id)
            return -3;
    }
#ifdef SPECTRA_USE_IMGUI
    if (panels_ && panels_->find(id))
        return -3;
#endif

    PanelRecord rec;
    rec.id              = id;
    rec.title           = desc->title;
    rec.category        = desc->category && desc->category[0] ? desc->category : "Plugins";
    rec.draw            = desc->draw;
    rec.user_data       = desc->user_data;
    rec.slot            = desc->slot;
    rec.default_visible = desc->default_visible != 0;
    rec.owner           = owner;
    panel_records_.push_back(std::move(rec));
    dirty_ = true;
    return 0;
}

int PluginUiRegistry::add_menu_item(const char* menu_path,
                                    const char* command_id,
                                    const void* owner)
{
    if (!menu_path || !command_id || !command_id[0])
        return -1;
    std::vector<std::string> parts;
    std::string_view         rest(menu_path);
    while (true)
    {
        const size_t slash = rest.find('/');
        parts.emplace_back(rest.substr(0, slash));
        if (parts.back().empty())
            return -1;
        if (slash == std::string_view::npos)
            break;
        rest.remove_prefix(slash + 1);
    }
    if (parts.size() < 2 || parts.size() > 3)
        return -1;
    const Command* cmd = commands_ ? commands_->find(command_id) : nullptr;
    if (!cmd)
        return -4;
    if (!owner)
        owner = cmd->owner;

    ItemRecord rec;
    rec.menu       = parts.front();
    rec.submenu    = parts.size() == 3 ? parts[1] : std::string();
    rec.label      = parts.back();
    rec.command_id = command_id;
    rec.owner      = owner;
    for (const auto& other : item_records_)
    {
        if (other.alive && other.menu == rec.menu && other.submenu == rec.submenu
            && other.label == rec.label)
            return -3;
    }
    item_records_.push_back(std::move(rec));
    dirty_ = true;
    return 0;
}

void PluginUiRegistry::remove_owner(const void* owner)
{
    for (auto& rec : panel_records_)
    {
        if (rec.owner == owner)
        {
            rec.alive = false;
            if (rec.state)
                rec.state->alive = false;
            dirty_ = true;
        }
    }
    for (auto& rec : item_records_)
    {
        if (rec.owner == owner)
        {
            rec.alive = false;
            dirty_    = true;
        }
    }
}

void PluginUiRegistry::set_owner_enabled(const void* owner, bool enabled)
{
    for (auto& rec : panel_records_)
    {
        if (rec.owner == owner)
        {
            rec.enabled = enabled;
            if (rec.state)
                rec.state->enabled = enabled;
            dirty_ = true;
        }
    }
}

size_t PluginUiRegistry::panel_count() const
{
    return static_cast<size_t>(std::count_if(panel_records_.begin(),
                                             panel_records_.end(),
                                             [](const PanelRecord& r) { return r.alive; }));
}

size_t PluginUiRegistry::panels_of(const void* owner) const
{
    size_t n = 0;
    for (const PanelRecord& rec : panel_records_)
        if (owner && rec.alive && rec.owner == owner)
            ++n;
    return n;
}

std::vector<std::string> PluginUiRegistry::menus_of(const void* owner) const
{
    std::vector<std::string> menus;
    for (const ItemRecord& rec : item_records_)
        if (owner && rec.alive && rec.owner == owner)
            menus.push_back(rec.menu);
    return menus;
}

#ifdef SPECTRA_USE_IMGUI

namespace
{
ui::shell::DockSlot to_dock_slot(int slot)
{
    switch (slot)
    {
        case SPECTRA_DOCK_LEFT:
            return ui::shell::DockSlot::Left;
        case SPECTRA_DOCK_RIGHT:
            return ui::shell::DockSlot::Right;
        case SPECTRA_DOCK_BOTTOM:
            return ui::shell::DockSlot::Bottom;
        default:
            return ui::shell::DockSlot::Floating;
    }
}

ui::shell::MenuAction* find_submenu(std::vector<ui::shell::MenuAction>& items,
                                    const std::string&                  label)
{
    for (auto& item : items)
    {
        if (!item.separator && item.label == label && item.command_id.empty() && !item.on_click)
            return &item;
    }
    return nullptr;
}
}   // namespace

bool PluginUiRegistry::remove_panel_from_host(PanelRecord& rec)
{
    const bool removed = rec.installed_in && rec.installed_in == panels_ && panels_->remove(rec.id);
    rec.installed_in   = nullptr;
    return removed;
}

bool PluginUiRegistry::remove_item_from_host(ItemRecord& rec)
{
    if (!rec.installed_in || rec.installed_in != menus_ || !menus_->has_menu(rec.menu))
    {
        rec.installed_in = nullptr;
        return false;
    }
    rec.installed_in = nullptr;
    auto&      items = menus_->menu(rec.menu).items_mut();
    const auto match = [&](const ui::shell::MenuAction& a)
    { return a.label == rec.label && a.command_id == rec.command_id; };
    if (rec.submenu.empty())
        return std::erase_if(items, match) > 0;
    ui::shell::MenuAction* sub = find_submenu(items, rec.submenu);
    if (!sub)
        return false;
    const bool removed = std::erase_if(sub->submenu, match) > 0;
    if (sub->submenu.empty())
        std::erase_if(items, [sub](const ui::shell::MenuAction& a) { return &a == sub; });
    return removed;
}

bool PluginUiRegistry::sync()
{
    if (!dirty_)
        return false;
    dirty_       = false;
    bool changed = false;

    // Panels.
    for (auto& rec : panel_records_)
    {
        if (!rec.alive)
        {
            changed = remove_panel_from_host(rec) || changed;
            continue;
        }
        if (!rec.state)
        {
            rec.state            = std::make_shared<PanelState>();
            rec.state->title     = rec.title;
            rec.state->draw      = rec.draw;
            rec.state->user_data = rec.user_data;
            rec.state->enabled   = rec.enabled;
        }
        if (!panels_)
            continue;
        if (rec.installed_in != panels_)
        {
            if (panels_->find(rec.id))
                continue;   // a host panel took the id meanwhile
            ui::shell::PanelInfo info;
            info.id              = rec.id;
            info.title           = rec.title;
            info.category        = rec.category;
            info.slot            = to_dock_slot(rec.slot);
            info.default_visible = rec.default_visible;
            auto state           = rec.state;
            auto panel           = std::make_unique<ui::shell::CallbackPanel>(
                std::move(info),
                [state](bool* p_open)
                {
                    if (!state->alive || !state->enabled || !state->draw)
                        return;
                    ImGui::SetNextWindowSize(
                        ImVec2(380.0f * ui::overlay_scale(), 300.0f * ui::overlay_scale()),
                        ImGuiCond_FirstUseEver);
                    if (ImGui::Begin(state->title.c_str(), p_open))
                        draw_guarded(*state);
                    ImGui::End();
                });
            if (!panels_->add(std::move(panel)))
                continue;
            rec.installed_in = panels_;
            changed          = true;
            if (rec.shown)
                panels_->set_visible(rec.id, *rec.shown);
            rec.shown.reset();
        }
        if (!rec.enabled)
        {
            if (ui::shell::Panel* panel = panels_->find(rec.id); panel && panel->visible())
            {
                panel->set_visible(false);
                changed = true;
            }
        }
    }
    std::erase_if(panel_records_, [](const PanelRecord& r) { return !r.alive; });

    // Menu items.
    for (auto& rec : item_records_)
    {
        if (!rec.alive)
        {
            changed = remove_item_from_host(rec) || changed;
            continue;
        }
        if (!menus_ || rec.installed_in == menus_)
            continue;
        if (!menus_->has_menu(rec.menu))
            created_menus_.push_back(rec.menu);
        auto& items = menus_->menu(rec.menu).items_mut();

        ui::shell::MenuAction action;
        action.label           = rec.label;
        action.command_id      = rec.command_id;
        CommandRegistry*  cmds = commands_;
        const std::string id   = rec.command_id;
        action.on_click        = [cmds, id]()
        {
            if (cmds)
                cmds->execute(id);
        };
        action.enabled = [cmds, id]()
        {
            const Command* cmd = cmds ? cmds->find(id) : nullptr;
            return cmd && cmd->enabled;
        };

        if (rec.submenu.empty())
        {
            items.push_back(std::move(action));
        }
        else
        {
            ui::shell::MenuAction* sub = find_submenu(items, rec.submenu);
            if (!sub)
            {
                ui::shell::MenuAction group;
                group.label   = rec.submenu;
                group.cascade = true;
                items.push_back(std::move(group));
                sub = &items.back();
            }
            sub->submenu.push_back(std::move(action));
        }
        rec.installed_in = menus_;
        changed          = true;
    }
    std::erase_if(item_records_, [](const ItemRecord& r) { return !r.alive; });

    // Top-level menus this registry created and that are now empty.
    if (menus_)
    {
        std::erase_if(created_menus_,
                      [&](const std::string& name)
                      {
                          if (!menus_->has_menu(name))
                              return true;
                          if (!menus_->menu(name).items().empty())
                              return false;
                          menus_->remove_menu(name);
                          return true;
                      });
    }
    return changed;
}

#else   // !SPECTRA_USE_IMGUI

bool PluginUiRegistry::remove_panel_from_host(PanelRecord&)
{
    return false;
}
bool PluginUiRegistry::remove_item_from_host(ItemRecord&)
{
    return false;
}
bool PluginUiRegistry::sync()
{
    dirty_ = false;
    std::erase_if(panel_records_, [](const PanelRecord& r) { return !r.alive; });
    std::erase_if(item_records_, [](const ItemRecord& r) { return !r.alive; });
    return false;
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra
