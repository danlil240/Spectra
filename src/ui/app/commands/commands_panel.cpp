// commands_panel.cpp — Panel toggle command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/app/window_memory.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/topics/topics_panel.hpp"
#endif

namespace spectra
{

std::vector<CommandDescriptor> make_panel_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& ui_ctx   = ctx.ui_ctx;
    auto& imgui_ui = ui_ctx.imgui_ui;
    // The command lambdas outlive this function: capture only references to
    // objects owned by ui_ctx, and copy the helper lambda into each command.
    auto& app_shell = ui_ctx.app_shell;

    // Showing or hiding a panel is not an edit of the document: it stays off
    // the undo stack, so Ctrl+Z after a style edit undoes the edit.
    auto toggle_shell_panel = [&app_shell](const char* id)
    {
        if (auto* shell = app_shell.get())
            shell->toggle_panel(id);
    };

    cmds.push_back({"panel.toggle_timeline",
                    "Toggle Timeline Panel",
                    "T",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Play),
                    [&, toggle_shell_panel]()
                    {
                        if (app_shell)
                            toggle_shell_panel("core.timeline");
                        else if (imgui_ui)
                            imgui_ui->set_timeline_visible(!imgui_ui->is_timeline_visible());
                    }});

    cmds.push_back({"panel.toggle_plugins",
                    "Toggle Plugins Panel",
                    "",
                    "Panel",
                    0,
                    [&, toggle_shell_panel]()
                    {
                        if (app_shell)
                            toggle_shell_panel("core.plugins");
                        else if (imgui_ui)
                            imgui_ui->set_plugins_panel_visible(
                                !imgui_ui->is_plugins_panel_visible());
                    }});

    cmds.push_back({"panel.toggle_data",
                    "Toggle Data Sidebar",
                    "Ctrl+B",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Database),
                    [&, toggle_shell_panel]()
                    {
                        if (app_shell)
                            toggle_shell_panel("core.data");
                        else if (imgui_ui)
                        {
                            auto& lm = imgui_ui->get_layout_manager();
                            lm.set_left_panel_visible(!lm.is_left_panel_visible());
                        }
                    }});

    cmds.push_back({"panel.toggle_topics",
                    "Toggle Topics Panel",
                    "Ctrl+Shift+T",
                    "Panel",
                    0,
                    [&, toggle_shell_panel]()
                    {
                        if (app_shell)
                            toggle_shell_panel("core.topics");
                        else
                            ui_ctx.topics_panel.set_visible(!ui_ctx.topics_panel.is_visible());
                    }});

    cmds.push_back({"panel.toggle_logs",
                    "Toggle Log Browser",
                    "",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::FolderOpen),
                    [&, toggle_shell_panel]()
                    {
                        if (app_shell)
                            toggle_shell_panel("core.logs");
                        else
                            ui_ctx.log_browser_panel.set_visible(
                                !ui_ctx.log_browser_panel.is_visible());
                    }});

    // Also opens it: the panel draws in the frame after.
    auto show_table = [&app_shell, &imgui_ui](bool show)
    {
        if (!imgui_ui)
            return;
        if (app_shell)
            app_shell->set_panel_visible("core.table", show);
        else
            imgui_ui->table_panel().set_visible(show);
    };
    cmds.push_back({"panel.toggle_table",
                    "Toggle Data Table",
                    "",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Table),
                    [&, show_table]()
                    { show_table(!(imgui_ui && imgui_ui->table_panel().is_visible())); }});

    cmds.push_back({"table.go_to",
                    "Go to Time in Data Table",
                    "Ctrl+G",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Table),
                    [&, show_table]()
                    {
                        show_table(true);
                        if (imgui_ui)
                            imgui_ui->table_panel().focus_go_to();
                    }});

    cmds.push_back({"panel.open_settings", "Settings", "", "Panel", 0, [&]() {
                        ui_ctx.settings_panel.open();
                    }});

    // Theme, palette, colour vision preview, UI scale and glass in one place.
    cmds.push_back({"panel.open_appearance",
                    "Appearance Settings",
                    "",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Palette),
                    [&]()
                    {
                        ui_ctx.settings_panel.select_tab(0);
                        ui_ctx.settings_panel.open();
                    }});

    cmds.push_back({"panel.toggle_inspector",
                    "Toggle Inspector Panel",
                    "",
                    "Panel",
                    0,
                    [&, toggle_shell_panel]()
                    {
                        if (app_shell)
                        {
                            toggle_shell_panel("core.inspector");
                        }
                        else if (imgui_ui)
                        {
                            auto& lm      = imgui_ui->get_layout_manager();
                            bool  old_val = lm.is_inspector_visible();
                            lm.set_inspector_visible(!old_val);
                        }
                    }});

    cmds.push_back({"panel.toggle_nav_rail",
                    "Toggle Navigation Rail",
                    "",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Menu),
                    [&]()
                    {
                        if (imgui_ui)
                        {
                            auto& lm      = imgui_ui->get_layout_manager();
                            bool  old_val = lm.is_nav_rail_expanded();
                            lm.set_nav_rail_expanded(!old_val);
                        }
                    }});

    cmds.push_back({"panel.toggle_data_editor",
                    "Toggle Data Editor",
                    "",
                    "Panel",
                    static_cast<uint16_t>(ui::Icon::Edit),
                    [&]()
                    {
                        if (!imgui_ui)
                            return;
                        auto*      shell = app_shell.get();
                        const bool inspector_open =
                            shell ? shell->panel_visible("core.inspector")
                                  : imgui_ui->get_layout_manager().is_inspector_visible();
                        if (inspector_open && imgui_ui->is_inspector_section_data_editor())
                        {
                            if (shell)
                                shell->set_panel_visible("core.inspector", false);
                            else
                                imgui_ui->get_layout_manager().set_inspector_visible(false);
                        }
                        else
                        {
                            imgui_ui->set_inspector_section_data_editor();
                            if (shell)
                                shell->set_panel_visible("core.inspector", true);
                            else
                                imgui_ui->get_layout_manager().set_inspector_visible(true);
                        }
                    }});

    cmds.push_back({"panel.reset_layout",
                    "Reset Layout",
                    "",
                    "Panel",
                    0,
                    [&ui_ctx]()
                    {
                        reset_window_layout(ui_ctx);
                        ui_ctx.toasts.info("Layout reset",
                                           "The panels are at their usual places and sizes");
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
