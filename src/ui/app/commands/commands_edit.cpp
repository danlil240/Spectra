// commands_edit.cpp — Edit command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/icons.hpp"
#endif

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

    cmds.push_back({"edit.undo",
                    "Undo",
                    "Ctrl+Z",
                    "Edit",
                    static_cast<uint16_t>(ui::Icon::Undo),
                    [&]()
                    {
                        const std::string what = undo_mgr.undo_description();
                        if (undo_mgr.undo() && !what.empty())
                            toasts.info_replacing("undo_redo", "Undid: " + what);
                    }});

    cmds.push_back({"edit.redo",
                    "Redo",
                    "Ctrl+Y",
                    "Edit",
                    static_cast<uint16_t>(ui::Icon::Redo),
                    [&]()
                    {
                        const std::string what = undo_mgr.redo_description();
                        if (undo_mgr.redo() && !what.empty())
                            toasts.info_replacing("undo_redo", "Redid: " + what);
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
