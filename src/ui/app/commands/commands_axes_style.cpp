// commands_axes_style.cpp — axis scale commands (axes.toggle_x_log,
// axes.toggle_y_log).  They act on the active axes (the one under the cursor
// or last clicked; the axes context menu scopes them to its axes) and fall
// back to the first 2D axes of the active figure.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>

    #include "ui/commands/axis_scale_actions.hpp"
    #include "ui/theme/icons.hpp"
#endif

namespace spectra
{

std::vector<CommandDescriptor> make_axes_style_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto&  ui_ctx        = ctx.ui_ctx;
    auto*& active_figure = *ctx.active_figure;

    auto target_axes = [&ui_ctx, &active_figure]() -> Axes*
    {
        if (!active_figure)
            return nullptr;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        // The hovered axes, else the last clicked one (the pointer is on the menu),
        // when it belongs to this figure.
        for (Axes* active :
             {ui_ctx.input_handler.active_axes(), ui_ctx.input_handler.last_pressed_axes()})
        {
            for (auto& ax : active_figure->axes_mut())
                if (ax && ax.get() == active)
                    return active;
        }
    #endif
        for (auto& ax : active_figure->axes_mut())
            if (ax)
                return ax.get();
        return nullptr;
    };

    auto toggle_log = [&ui_ctx, &active_figure, target_axes](bool x_axis)
    {
        Axes* ax = target_axes();
        if (!ax)
            return;
        const ScaleType current = x_axis ? ax->xscale() : ax->yscale();
        const ScaleType next    = axis_scale_is_log(current) ? ScaleType::Linear : ScaleType::Log10;
        const AxisScaleResult res =
            set_axis_scale(&ui_ctx.undo_mgr, active_figure, *ax, x_axis, next);
        const std::string axis = x_axis ? "X" : "Y";
        if (res.non_positive > 0)
            ui_ctx.toasts.warning(non_positive_message(res.non_positive, x_axis),
                                  "A log axis only shows values above zero");
        else
            ui_ctx.toasts.info(axis + " axis: " + (next == ScaleType::Linear ? "linear" : "log")
                               + " scale");
    };

    cmds.push_back({"axes.toggle_x_log",
                    "Toggle Log Scale (X Axis)",
                    "",
                    "Axes",
                    static_cast<uint16_t>(ui::Icon::Axes),
                    [toggle_log]() { toggle_log(true); },
                    [target_axes]()
                    {
                        const Axes* ax = target_axes();
                        return ax && axis_scale_is_log(ax->xscale());
                    }});
    cmds.push_back({"axes.toggle_y_log",
                    "Toggle Log Scale (Y Axis)",
                    "",
                    "Axes",
                    static_cast<uint16_t>(ui::Icon::Axes),
                    [toggle_log]() { toggle_log(false); },
                    [target_axes]()
                    {
                        const Axes* ax = target_axes();
                        return ax && axis_scale_is_log(ax->yscale());
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
