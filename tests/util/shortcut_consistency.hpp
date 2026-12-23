#pragma once

// The shortcut table of a Spectra window: one key runs one command, and every
// key a command shows runs that command (QA S7-39).

#include <memory>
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
// A headless window of the main app with all its commands and keys.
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

// Problems inside one app's table: a key that runs a command the app does not
// have, or a key a command shows (menus, palette) that runs another command.
inline std::vector<std::string> shortcut_table_problems(const CommandRegistry& registry,
                                                        const ShortcutManager& shortcuts)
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
        if (runs == cmd->id)
            continue;
        problems.push_back(sc.to_string() + " is " + cmd->id + "'s key, but it runs "
                           + (runs.empty() ? std::string("nothing") : runs));
    }
    return problems;
}

}   // namespace spectra::test
