// commands_figure.cpp — Figure management command descriptors.

#include "command_context.hpp"
#include "command_groups.hpp"
#include "command_descriptor.hpp"

#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>

#include "ui/app/session_runtime.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/figures/figure_manager.hpp"

#ifdef SPECTRA_USE_GLFW
    #include "ui/window/window_manager.hpp"
#endif

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/icons.hpp"
#endif

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI
void close_figure_reopenable(FigureManager&  fig_mgr,
                             ui::ToastQueue& toasts,
                             FigureId        id,
                             const char*     verb)
{
    if (!fig_mgr.get_figure(id))
        return;
    if (fig_mgr.has_data(id))
    {
        // One toast at a time: its button reopens the figure closed last.
        const uint64_t toast =
            toasts.info_replacing("closed_figure", std::string(verb) + " " + fig_mgr.get_title(id));
        toasts.set_lifetime(toast, 8.0f);
        toasts.set_action(toast, "Reopen", [&fig_mgr]() { fig_mgr.reopen_closed(); });
    }
    fig_mgr.queue_close_keep_window(id);
}

void request_close_figure(FigureManager&               fig_mgr,
                          DocumentSession&             document,
                          ui::ToastQueue&              toasts,
                          FigureId                     id,
                          const std::function<bool()>& close_window)
{
    if (id == INVALID_FIGURE_ID || !fig_mgr.get_figure(id))
        return;
    // The last figure of a second window: the window goes with it (its own
    // unsaved-changes prompt covers the figure).
    if (fig_mgr.count() == 1 && close_window && close_window())
        return;
    document.prompt().request(
        UnsavedChangesPrompt::Reason::CloseFigure,
        document.is_figure_modified(id),
        [&fig_mgr, &toasts, id]() { close_figure_reopenable(fig_mgr, toasts, id); },
        "\"" + fig_mgr.get_title(id) + "\"");
}

void request_close_figures(FigureManager&        fig_mgr,
                           DocumentSession&      document,
                           std::vector<FigureId> ids,
                           FigureId              stays)
{
    std::erase_if(ids, [&](FigureId id) { return id == stays || !fig_mgr.get_figure(id); });
    if (ids.empty())
        return;
    std::vector<FigureId> unsaved;
    std::copy_if(ids.begin(),
                 ids.end(),
                 std::back_inserter(unsaved),
                 [&](FigureId id) { return document.is_figure_modified(id); });
    const std::string subject = unsaved.size() == 1
                                    ? "\"" + fig_mgr.get_title(unsaved.front()) + "\""
                                    : std::to_string(unsaved.size()) + " figures";
    document.prompt().request(
        UnsavedChangesPrompt::Reason::CloseFigure,
        !unsaved.empty(),
        [&fig_mgr, ids, stays]()
        {
            for (FigureId id : ids)
                fig_mgr.queue_close_keep_window(id);
            // The shown tab closes: show the one that stays.
            if (std::find(ids.begin(), ids.end(), fig_mgr.active_index()) != ids.end())
                fig_mgr.queue_switch(stays);
        },
        subject);
}

#endif

std::vector<CommandDescriptor> make_figure_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& fig_mgr  = *ctx.ui_ctx.fig_mgr;
    auto& document = ctx.ui_ctx.document;
    auto& undo_mgr = ctx.ui_ctx.undo_mgr;

    std::function<bool()> close_window;
    #ifdef SPECTRA_USE_GLFW
    if (WindowManager* wm = ctx.window_mgr)
        close_window = [wm, ui = &ctx.ui_ctx]() { return wm->close_window_with_last_figure(ui); };
    #endif

    cmds.push_back({"figure.new",
                    "New Figure",
                    "Ctrl+T",
                    "Figure",
                    static_cast<uint16_t>(ui::Icon::Plus),
                    [&fig_mgr, &undo_mgr, &toasts = ctx.ui_ctx.toasts]()
                    {
                        // Undo closes the new figure again; redo opens it.
                        fig_mgr.queue_create(
                            [&fig_mgr, &undo_mgr, &toasts](FigureId id)
                            {
                                auto       again = std::make_shared<std::function<void()>>();
                                const auto undo  = [&fig_mgr, &toasts, id, again]()
                                {
                                    // Data that came without a step stays within reach.
                                    if (fig_mgr.has_data(id))
                                    {
                                        close_figure_reopenable(fig_mgr, toasts, id);
                                        *again = [&fig_mgr]() { fig_mgr.queue_create(); };
                                    }
                                    else
                                        *again = fig_mgr.queue_close_for_undo(id);
                                };
                                const auto redo = [again]()
                                {
                                    if (*again)
                                        (*again)();
                                };
                                UndoAction step   = about_figure(id, {"New figure", undo, redo});
                                step.opens_figure = true;
                                undo_mgr.push(std::move(step));
                            });
                    }});

    cmds.push_back(
        {"figure.close",
         "Close Figure",
         "Ctrl+W",
         "Figure",
         static_cast<uint16_t>(ui::Icon::Close),
         [&fig_mgr, &document, &toasts = ctx.ui_ctx.toasts, close_window]()
         {
             // Ctrl+W / Q close the figure, never the app: the last
             // one leaves the start page (in a second window it
             // closes that window).  Unsaved changes ask first.
             request_close_figure(fig_mgr, document, toasts, fig_mgr.active_index(), close_window);
         }});

    // Brings back the figure closed last (tab menu; Ctrl+Shift+T is Topics).
    cmds.push_back({"figure.reopen_closed",
                    "Reopen Closed Figure",
                    "",
                    "Figure",
                    static_cast<uint16_t>(ui::Icon::Undo),
                    [&fig_mgr, &toasts = ctx.ui_ctx.toasts]()
                    {
                        if (fig_mgr.reopen_closed() == INVALID_FIGURE_ID)
                            toasts.info("No closed figure to reopen");
                        else
                            toasts.dismiss_replacing("closed_figure");
                    }});

    // Tab switching (1-9)
    for (int i = 0; i < 9; ++i)
    {
        cmds.push_back({"figure.tab_" + std::to_string(i + 1),
                        "Switch to Figure " + std::to_string(i + 1),
                        std::to_string(i + 1),
                        "Figure",
                        0,
                        [&fig_mgr, i]()
                        {
                            const auto& ids = fig_mgr.figure_ids();
                            if (static_cast<size_t>(i) < ids.size())
                                fig_mgr.queue_switch(ids[static_cast<size_t>(i)]);
                        }});
    }

    cmds.push_back({"figure.next_tab", "Next Figure Tab", "Ctrl+Tab", "Figure", 0, [&fig_mgr]() {
                        fig_mgr.switch_to_next();
                    }});

    cmds.push_back(
        {"figure.prev_tab", "Previous Figure Tab", "Ctrl+Shift+Tab", "Figure", 0, [&fig_mgr]() {
             fig_mgr.switch_to_previous();
         }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
