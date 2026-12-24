#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/menu_bar.hpp"

    #include <algorithm>
    #include <iterator>
    #include <utility>

    #include "imgui.h"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/ui_interaction_log.hpp"
    #include "ui/shell/panel_registry.hpp"

namespace spectra::ui::shell
{
namespace
{
using ImGuiMenuItem = spectra::ImGuiIntegration::MenuItem;

void append_separator(std::vector<ImGuiMenuItem>& out)
{
    // No leading or doubled separators.
    if (!out.empty() && !out.back().label.empty())
        out.emplace_back("", nullptr);
}

void append_item(std::vector<ImGuiMenuItem>& out,
                 const MenuAction&           action,
                 const ShortcutResolver&     resolve_shortcut)
{
    if (action.separator)
    {
        append_separator(out);
        return;
    }
    const bool  enabled = !action.enabled || action.enabled();
    std::string label   = action.dynamic_label ? action.dynamic_label() : action.label;
    if (label.empty())
        label = action.label;
    ImGuiMenuItem item(label, enabled ? action.on_click : nullptr);
    item.shortcut = action.shortcut;
    if (item.shortcut.empty() && !action.command_id.empty() && resolve_shortcut)
        item.shortcut = resolve_shortcut(action.command_id);
    item.checked = action.checked;
    item.icon    = action.icon;
    item.tooltip = action.tooltip;
    out.push_back(std::move(item));
}
}   // namespace

std::vector<spectra::ImGuiIntegration::MenuItem> to_imgui_menu_items(
    const std::vector<MenuAction>& actions,
    const ShortcutResolver&        resolve_shortcut)
{
    std::vector<ImGuiMenuItem> out;
    out.reserve(actions.size());
    for (const MenuAction& action : actions)
    {
        if (!action.submenu.empty() && action.cascade)
        {
            ImGuiMenuItem parent(action.label, nullptr);
            parent.icon     = action.icon;
            parent.children = to_imgui_menu_items(action.submenu, resolve_shortcut);
            out.push_back(std::move(parent));
            continue;
        }
        if (!action.submenu.empty())
        {
            // Without `cascade` a submenu becomes its own separated section of
            // the parent menu.
            append_separator(out);
            if (action.section_heading)
            {
                ImGuiMenuItem caption(action.label, nullptr);
                caption.heading = true;
                out.push_back(std::move(caption));
            }
            for (const MenuAction& sub : action.submenu)
                append_item(out, sub, resolve_shortcut);
            append_separator(out);
            continue;
        }
        append_item(out, action, resolve_shortcut);
    }
    if (!out.empty() && out.back().label.empty())
        out.pop_back();
    return out;
}

Menu::Menu(std::string name) : name_(std::move(name)) {}

const std::string& Menu::name() const
{
    return name_;
}

Menu& Menu::add(MenuAction action)
{
    items_.push_back(std::move(action));
    return *this;
}

void Menu::add_separator()
{
    MenuAction sep;
    sep.separator = true;
    items_.push_back(std::move(sep));
}

const std::vector<MenuAction>& Menu::items() const
{
    return items_;
}

std::vector<MenuAction>& Menu::items_mut()
{
    return items_;
}

void Menu::remove_submenu(std::string_view label)
{
    const std::string label_str(label);
    items_.erase(std::remove_if(items_.begin(),
                                items_.end(),
                                [&](const MenuAction& action)
                                { return action.label == label_str && !action.submenu.empty(); }),
                 items_.end());
}

bool Menu::remove_item(std::string_view command_id)
{
    const auto before = items_.size();
    std::erase_if(items_,
                  [&](const MenuAction& action) { return action.command_id == command_id; });
    return items_.size() != before;
}

bool MenuBar::remove_menu(std::string_view name)
{
    const auto before = menus_.size();
    std::erase_if(menus_, [&](const Menu& m) { return m.name() == name; });
    return menus_.size() != before;
}

Menu& MenuBar::menu(std::string_view name)
{
    const std::string name_str(name);
    for (Menu& m : menus_)
    {
        if (m.name() == name_str)
            return m;
    }
    menus_.emplace_back(name_str);
    return menus_.back();
}

bool MenuBar::has_menu(std::string_view name) const
{
    const std::string name_str(name);
    for (const Menu& m : menus_)
    {
        if (m.name() == name_str)
            return true;
    }
    return false;
}

std::vector<std::string> MenuBar::menu_names() const
{
    std::vector<std::string> names;
    names.reserve(menus_.size());
    for (const Menu& m : menus_)
        names.push_back(m.name());
    return names;
}

void MenuBar::bind_panel_registry(PanelRegistry&   registry,
                                  std::string_view top_level,
                                  std::string_view submenu_label,
                                  PanelMenuHooks   hooks)
{
    Menu& top_menu = menu(top_level);
    top_menu.remove_submenu(submenu_label);

    MenuAction panels_action;
    panels_action.label   = std::string(submenu_label);
    panels_action.cascade = hooks.cascade;

    PanelRegistry* reg_ptr = &registry;
    for (Panel* panel : registry.all())
    {
        if (hooks.include && !hooks.include(*panel))
            continue;
        const std::string id    = panel->id();
        const std::string title = panel->title();

        MenuAction item;
        item.label = title;
        item.icon  = static_cast<uint16_t>(panel->icon());
        if (hooks.command_id)
            item.command_id = hooks.command_id(id);
        if (hooks.is_visible)
        {
            item.checked = [is_visible = hooks.is_visible, id]() { return is_visible(id); };
        }
        else
        {
            item.checked = [reg_ptr, id]()
            {
                Panel* p = reg_ptr->find(id);
                return p && p->visible();
            };
        }
        if (hooks.toggle)
            item.on_click = [toggle = hooks.toggle, id]() { toggle(id); };
        else
            item.on_click = [reg_ptr, id]() { reg_ptr->toggle(id); };
        panels_action.submenu.push_back(std::move(item));
    }

    top_menu.add(std::move(panels_action));
}

void MenuBar::draw_inline(
    const std::function<void(const char*                                   label,
                             const spectra::ImGuiIntegration::MenuItemsFn& items)>& draw_fn,
    const std::function<float(const char*)>& label_width) const
{
    if (!draw_fn)
        return;

    size_t shown = menus_.size();
    if (label_width)
    {
        std::vector<float> widths;
        widths.reserve(menus_.size());
        for (const Menu& m : menus_)
            widths.push_back(label_width(m.name().c_str()));
        shown = menus_that_fit(widths,
                               ImGui::GetStyle().ItemSpacing.x,
                               label_width("More"),
                               ImGui::GetContentRegionAvail().x);
    }
    for (size_t i = 0; i < shown; ++i)
    {
        const Menu& m = menus_[i];
        draw_fn(m.name().c_str(), [this, &m]() { return imgui_items(m); });
        ImGui::SameLine();
    }
    if (shown < menus_.size())
    {
        draw_fn("More", [this, shown]() { return imgui_items_from(shown); });
        ImGui::SameLine();
    }
}

size_t MenuBar::menus_that_fit(std::span<const float> widths,
                               float                  spacing,
                               float                  more,
                               float                  available)
{
    size_t fit  = 0;   // menus with room for "More" after them
    float  used = 0.0f;
    for (size_t i = 0; i < widths.size(); ++i)
    {
        used += widths[i];
        if (used + spacing + more <= available)
            fit = i + 1;
        if (i + 1 < widths.size())
            used += spacing;
    }
    return used <= available ? widths.size() : fit;
}

std::vector<spectra::ImGuiIntegration::MenuItem> MenuBar::imgui_items_from(size_t first) const
{
    std::vector<spectra::ImGuiIntegration::MenuItem> all;
    for (size_t i = first; i < menus_.size(); ++i)
    {
        if (!all.empty())
            all.emplace_back("");
        all.emplace_back(menus_[i].name()).heading = true;
        auto items                                 = imgui_items(menus_[i]);
        std::move(items.begin(), items.end(), std::back_inserter(all));
    }
    return all;
}

std::vector<spectra::ImGuiIntegration::MenuItem> MenuBar::imgui_items(const Menu& menu) const
{
    if (menu.item_source())
        return menu.item_source()();
    return to_imgui_menu_items(menu.items(), shortcut_resolver_);
}

void MenuBar::set_shortcut_resolver(ShortcutResolver fn)
{
    shortcut_resolver_ = std::move(fn);
}

}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
