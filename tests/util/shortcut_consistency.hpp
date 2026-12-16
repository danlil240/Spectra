#pragma once

// Shortcut tables of the three Spectra apps (spectra, spectra-px4,
// spectra-ros): one key runs one command, and the same action has the same
// key in every app (QA S7-39).  An adapter app's own version of a main-app
// command (CommandEquivalent) counts as the same action.

#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>

#include "io/export_registry.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/app/window_ui_context_builder.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/shortcut_manager.hpp"
#include "ui/overlay/overlay_registry.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/plugin_api.hpp"

namespace spectra::test
{
// A headless window of the main app with all its commands and keys; the
// adapter apps register theirs on top of the same table.
struct MainAppWindow
{
    MainAppWindow()
    {
        ui::ThemeManager::set_current(&theme_mgr);
        theme_mgr.ensure_initialized();
        auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
        fig->subplot(1, 1, 1);
        figure_id = registry.register_figure(std::move(fig));

        WindowUIContextBuildOptions options;
        options.registry               = &registry;
        options.theme_mgr              = &theme_mgr;
        options.initial_figure_id      = figure_id;
        options.active_figure          = &active_figure;
        options.active_figure_id       = &active_figure_id;
        options.plugin_manager         = &plugin_manager;
        options.export_format_registry = &export_registry;
        options.overlay_registry       = &overlay_registry;
        options.series_clipboard       = &clipboard;
        ui                             = build_window_ui_context(options);
    }
    ~MainAppWindow()
    {
        ui.reset();
        ui::ThemeManager::set_current(nullptr);
    }
    MainAppWindow(const MainAppWindow&)            = delete;
    MainAppWindow& operator=(const MainAppWindow&) = delete;

    CommandRegistry& commands() { return ui->cmd_registry; }
    ShortcutManager& shortcuts() { return ui->shortcut_mgr; }

    FigureRegistry                   registry;
    ui::ThemeManager                 theme_mgr;
    PluginManager                    plugin_manager;
    ExportFormatRegistry             export_registry;
    OverlayRegistry                  overlay_registry;
    SeriesClipboard                  clipboard;
    Figure*                          active_figure    = nullptr;
    FigureId                         active_figure_id = INVALID_FIGURE_ID;
    FigureId                         figure_id        = INVALID_FIGURE_ID;
    std::unique_ptr<WindowUIContext> ui;
};

// A copy of a window's commands and keys, taken before an adapter app adds
// its own: the reference the adapter's table is compared with.
struct ShortcutTable
{
    ShortcutTable(const CommandRegistry& registry, const ShortcutManager& shortcuts)
    {
        for (const Command* cmd : registry.all_commands())
            commands.register_command(*cmd);
        for (const ShortcutBinding& b : shortcuts.all_bindings())
            keys.bind(b.shortcut, b.command_id);
    }
    CommandRegistry commands;
    ShortcutManager keys;
};

// The main-app command an app command stands for (itself when none).
inline std::string action_of(const std::string&                 command_id,
                             std::span<const CommandEquivalent> equivalents)
{
    for (const CommandEquivalent& e : equivalents)
        if (command_id == e.app_id)
            return e.core_id;
    return command_id;
}

// Problems inside one app's table: a key that runs a command the app does not
// have, or a key a command shows (menus, palette) that runs another command.
inline std::vector<std::string> shortcut_table_problems(
    const CommandRegistry&             registry,
    const ShortcutManager&             shortcuts,
    std::span<const CommandEquivalent> equivalents = {})
{
    std::vector<std::string> problems;
    for (const ShortcutBinding& b : shortcuts.all_bindings())
    {
        if (!registry.find(b.command_id))
            problems.push_back(b.shortcut.to_string() + " runs " + b.command_id
                               + ", which is not a command of this app");
    }
    for (const Command* cmd : registry.all_commands())
    {
        if (cmd->shortcut.empty())
            continue;
        const Shortcut sc = Shortcut::from_string(cmd->shortcut);
        if (!sc.valid())
        {
            problems.push_back(cmd->id + " declares the unreadable key '" + cmd->shortcut + "'");
            continue;
        }
        const std::string runs = shortcuts.command_for_shortcut(sc);
        if (runs == cmd->id || action_of(runs, equivalents) == cmd->id)
            continue;
        problems.push_back(sc.to_string() + " is " + cmd->id + "'s key, but it runs "
                           + (runs.empty() ? std::string("nothing") : runs));
    }
    return problems;
}

// Keys of each action (main-app command id).
inline std::map<std::string, std::set<std::string>> keys_by_action(
    const ShortcutManager&             shortcuts,
    std::span<const CommandEquivalent> equivalents = {})
{
    std::map<std::string, std::set<std::string>> keys;
    for (const ShortcutBinding& b : shortcuts.all_bindings())
        keys[action_of(b.command_id, equivalents)].insert(b.shortcut.to_string());
    return keys;
}

// Where an adapter app's keys differ from the main app's: one key for two
// different actions, or one action on different keys.
inline std::vector<std::string> shortcut_disagreements(
    const CommandRegistry&             main_registry,
    const ShortcutManager&             main_shortcuts,
    const CommandRegistry&             app_registry,
    const ShortcutManager&             app_shortcuts,
    std::span<const CommandEquivalent> equivalents)
{
    std::vector<std::string> problems;
    for (const ShortcutBinding& b : app_shortcuts.all_bindings())
    {
        const std::string main_runs = main_shortcuts.command_for_shortcut(b.shortcut);
        if (!main_runs.empty() && action_of(b.command_id, equivalents) != main_runs)
            problems.push_back(b.shortcut.to_string() + " runs " + main_runs + " in Spectra but "
                               + b.command_id + " here");
    }

    const auto main_keys  = keys_by_action(main_shortcuts);
    const auto app_keys   = keys_by_action(app_shortcuts, equivalents);
    auto       has_action = [&](const std::string& action)
    {
        if (app_registry.find(action))
            return true;
        for (const CommandEquivalent& e : equivalents)
            if (action == e.core_id && app_registry.find(e.app_id))
                return true;
        return false;
    };
    auto join = [](const std::set<std::string>& keys)
    {
        std::string text;
        for (const std::string& k : keys)
            text += (text.empty() ? "" : ", ") + k;
        return text.empty() ? std::string("no key") : text;
    };
    std::set<std::string> actions;
    for (const auto& [action, keys] : main_keys)
        actions.insert(action);
    for (const auto& [action, keys] : app_keys)
        actions.insert(action);
    static const std::set<std::string> none;
    for (const std::string& action : actions)
    {
        if (!main_registry.find(action) || !has_action(action))
            continue;
        const auto  m  = main_keys.find(action);
        const auto  a  = app_keys.find(action);
        const auto& mk = m != main_keys.end() ? m->second : none;
        const auto& ak = a != app_keys.end() ? a->second : none;
        if (mk != ak)
            problems.push_back(action + " is on " + join(mk) + " in Spectra but on " + join(ak)
                               + " here");
    }
    return problems;
}
}   // namespace spectra::test
