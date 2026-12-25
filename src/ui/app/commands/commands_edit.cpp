// commands_edit.cpp — Edit command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/icons.hpp"
#endif

#include <algorithm>
#include <string>

namespace spectra
{

std::vector<CommandDescriptor> make_edit_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& undo_mgr = ctx.ui_ctx.undo_mgr;

    // The toast names what changed: an undone edit may be in a collapsed
    // inspector section or off screen.  Pressed again it is replaced: a stack
    // of them covers the end of the curves.
    auto& toasts = ctx.ui_ctx.toasts;

    // One stack for all tabs: a step that changes a figure behind another tab
    // brings it to the front, and the toast names a figure that is not active.
    const auto run = [&undo_mgr, &toasts, &ui = ctx.ui_ctx](bool redo)
    {
        std::string what;
        FigureId    other = INVALID_FIGURE_ID;
        undo_mgr.visit_next(redo,
                            [&](const UndoAction& step)
                            {
                                what = step.description;
                                if (!ui.fig_mgr)
                                    return;
                                for (const FigureId id : ui.fig_mgr->figure_ids())
                                {
                                    if (std::ranges::find(step.figures, id) == step.figures.end()
                                        && !step.owned_by(ui.fig_mgr->get_figure(id)))
                                        continue;
                                    other = id;
                                    if (id == ui.fig_mgr->active_index())
                                        break;
                                }
                                if (other == ui.fig_mgr->active_index())
                                    other = INVALID_FIGURE_ID;
                            });
        if (!(redo ? undo_mgr.redo() : undo_mgr.undo()))
            return;
        if (other != INVALID_FIGURE_ID)
        {
            const SplitPane* pane = ui.dock_system.split_view().pane_for_figure(other);
            if (!ui.dock_system.is_split() || !pane || pane->figure_index() != other)
                ui.fig_mgr->queue_switch(other);
            if (!what.empty())
                what += " in " + ui.fig_mgr->get_title(other);
        }
        if (!what.empty())
            toasts.info_replacing("undo_redo", (redo ? "Redid: " : "Undid: ") + what);
    };

    cmds.push_back(
        {"edit.undo", "Undo", "Ctrl+Z", "Edit", static_cast<uint16_t>(ui::Icon::Undo), [run]() {
             run(false);
         }});

    cmds.push_back(
        {"edit.redo", "Redo", "Ctrl+Y", "Edit", static_cast<uint16_t>(ui::Icon::Redo), [run]() {
             run(true);
         }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
