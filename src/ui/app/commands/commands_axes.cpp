// commands_axes.cpp — Axes command descriptors (axis linking).

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>

#include "ui/app/window_ui_context.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/figures/figure_manager.hpp"

#include <string>
#include <vector>

namespace spectra
{

std::vector<CommandDescriptor> make_axes_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto&  ui_ctx        = ctx.ui_ctx;
    auto*& active_figure = *ctx.active_figure;
    auto&  fig_mgr       = *ui_ctx.fig_mgr;
    auto&  link_mgr      = ui_ctx.axis_link_mgr;
    auto&  toasts        = ui_ctx.toasts;
    auto&  input_handler = ui_ctx.input_handler;

    auto current_figure = [&fig_mgr, &active_figure]() -> Figure*
    { return fig_mgr.active_figure() ? fig_mgr.active_figure() : active_figure; };

    auto axes2d_of = [](Figure& fig)
    {
        std::vector<Axes*> out;
        for (auto& ax : fig.axes_mut())
            if (ax)
                out.push_back(ax.get());
        return out;
    };
    auto axes3d_of = [](Figure& fig)
    {
        std::vector<Axes3D*> out;
        for (auto& ab : fig.all_axes_mut())
            if (auto* a3 = dynamic_cast<Axes3D*>(ab.get()))
                out.push_back(a3);
        return out;
    };

    // Link (or, when already linked, unlink) every subplot of the active
    // figure on `axis`.  `what` names the dimension in the toast: "X", "Y",
    // "X and Y".
    auto toggle_link = [&, current_figure, axes2d_of, axes3d_of](LinkAxis axis, const char* what)
    {
        Figure* fig = current_figure();
        if (!fig)
            return;
        const auto a2 = axes2d_of(*fig);
        const auto a3 = axes3d_of(*fig);
        if (a2.size() < 2 && a3.size() < 2)
        {
            toasts.info("Nothing to link", "Linking needs two or more subplots in the figure");
            return;
        }
        const LinkAxis axis2d = axis & LinkAxis::Both;
        if (a2.size() >= 2 && static_cast<uint8_t>(axis2d) != 0
            && axes_all_linked(link_mgr, a2, axis2d))
        {
            unlink_axes(link_mgr, a2, axis2d);
            link_mgr.clear_shared_cursor();
            toasts.info(std::string(what) + " axes unlinked");
            SPECTRA_LOG_INFO("axes_link", std::string("Unlinked ") + what);
            return;
        }
        size_t n = 0;
        if (static_cast<uint8_t>(axis2d) != 0)
            n += link_axes_synced(link_mgr, a2, axis2d, input_handler.active_axes());
        n += link_axes3d_synced(link_mgr, a3, axis);
        if (n == 0)
        {
            toasts.info("Nothing to link", "Linking needs two or more subplots in the figure");
            return;
        }
        toasts.success(std::string(what) + " axes linked (" + std::to_string(n) + " subplots)");
        SPECTRA_LOG_INFO("axes_link",
                         std::string("Linked ") + what + " of " + std::to_string(n) + " subplots");
    };

    cmds.push_back({"axes.link_x", "Link X Axes", "Ctrl+Shift+L", "Axes", 0, [toggle_link]() {
                        toggle_link(LinkAxis::X, "X");
                    }});
    cmds.push_back({"axes.link_y", "Link Y Axes", "", "Axes", 0, [toggle_link]() {
                        toggle_link(LinkAxis::Y, "Y");
                    }});
    cmds.push_back({"axes.link_z", "Link Z Axes (3D)", "", "Axes", 0, [toggle_link]() {
                        toggle_link(LinkAxis::Z, "Z");
                    }});
    cmds.push_back({"axes.link_all", "Link All Axes (X and Y)", "", "Axes", 0, [toggle_link]() {
                        toggle_link(LinkAxis::All, "X and Y");
                    }});

    // Link X of every 2D subplot of every figure in this window, so split
    // panes showing different figures pan and zoom together in time.
    cmds.push_back({"axes.link_x_all_figures",
                    "Link X Across All Figures",
                    "",
                    "Axes",
                    0,
                    [&, axes2d_of]()
                    {
                        std::vector<Axes*> all;
                        for (FigureId id : fig_mgr.figure_ids())
                        {
                            if (Figure* fig = fig_mgr.get_figure(id))
                            {
                                const auto a2 = axes2d_of(*fig);
                                all.insert(all.end(), a2.begin(), a2.end());
                            }
                        }
                        if (all.size() < 2)
                        {
                            toasts.info("Nothing to link",
                                        "Linking needs two or more 2D plots in this window");
                            return;
                        }
                        if (axes_all_linked(link_mgr, all, LinkAxis::X))
                        {
                            unlink_axes(link_mgr, all, LinkAxis::X);
                            link_mgr.clear_shared_cursor();
                            toasts.info("X axes unlinked across figures");
                            return;
                        }
                        const size_t n = link_axes_synced(link_mgr,
                                                          all,
                                                          LinkAxis::X,
                                                          input_handler.active_axes());
                        toasts.success("X axes linked across all figures (" + std::to_string(n)
                                       + " plots)");
                    }});

    cmds.push_back({"axes.unlink_all",
                    "Unlink All Axes",
                    "",
                    "Axes",
                    0,
                    [&, current_figure, axes3d_of]()
                    {
                        std::vector<LinkGroupId> ids;
                        for (const auto& [id, group] : link_mgr.groups())
                            ids.push_back(id);
                        for (LinkGroupId id : ids)
                            link_mgr.remove_group(id);
                        size_t n3 = 0;
                        for (FigureId fid : fig_mgr.figure_ids())
                        {
                            if (Figure* fig = fig_mgr.get_figure(fid))
                                for (Axes3D* a3 : axes3d_of(*fig))
                                {
                                    link_mgr.remove_from_all_3d(a3);
                                    ++n3;
                                }
                        }
                        (void)current_figure;
                        link_mgr.clear_shared_cursor();
                        if (!ids.empty() || n3 > 0)
                            toasts.info("All axes unlinked");
                        SPECTRA_LOG_INFO("axes_link", "Unlinked all axes");
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
