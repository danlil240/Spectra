#ifdef SPECTRA_USE_IMGUI

// Showing a 3D plot as a real 2D one of a plane, and a 2D plot in 3D, from the menus and
// commands (ui/commands/dimension_ops.hpp).

    #include <algorithm>
    #include <functional>
    #include <span>
    #include <string>
    #include <utility>
    #include <vector>

    #include "imgui_integration_internal.hpp"
    #include "ui/commands/dimension_ops.hpp"
    #include "ui/overlay/toast_queue.hpp"

namespace spectra
{

namespace
{

// Calls @p use with each plot of @p fig, the 3D ones first, until it returns true.
AxesBase* find_plot(Figure& fig, const std::function<bool(const AxesBase&)>& use)
{
    for (const auto& ax : fig.all_axes())
        if (ax && use(*ax))
            return ax.get();
    for (const auto& ax : fig.axes())
        if (ax && use(*ax))
            return ax.get();
    return nullptr;
}

bool shows_plane(const AxesBase& ax)
{
    const auto* flat = dynamic_cast<const Axes*>(&ax);
    return dynamic_cast<const Axes3D*>(&ax) || (flat && flat->flat_view());
}

}   // namespace

AxesBase* ImGuiIntegration::dimension_target(Figure& fig, bool to_2d) const
{
    const auto fits = [to_2d](const AxesBase& ax)
    { return to_2d ? shows_plane(ax) : dynamic_cast<const Axes*>(&ax) != nullptr; };
    AxesBase* at = input_handler_ ? input_handler_->keyboard_axes_base() : nullptr;
    if (at && series_ops::figure_owns_axes(fig, at) && fits(*at))
        return at;
    return find_plot(fig, fits);
}

std::vector<const Series*> ImGuiIntegration::selected_curves() const
{
    std::vector<const Series*> out;
    for (const auto& ref : series_ops::live_selection(series_ops_host_, selection_ctx_))
        out.push_back(ref.series);
    return out;
}

std::string ImGuiIntegration::show_in_2d_blocked(const Figure&   fig,
                                                 const AxesBase* axes,
                                                 FlatPlane       plane) const
{
    if (!axes)
        return "The figure has no 3D plot";
    return dimension_ops::plane_blocked_reason(fig, *axes, plane);
}

std::string ImGuiIntegration::show_in_3d_blocked(const Figure& fig, const AxesBase* axes) const
{
    const auto* flat = dynamic_cast<const Axes*>(axes);
    if (!flat)
        return "The figure has no 2D plot";
    return dimension_ops::raise_blocked_reason(fig, *flat, selected_curves());
}

void ImGuiIntegration::show_in_2d(Figure& fig, AxesBase* axes, FlatPlane plane)
{
    defer_dimension_change(
        fig,
        axes,
        [plane](UndoManager* undo, Figure& f, AxesBase& a, const dimension_ops::GoneFn& gone)
        { return static_cast<AxesBase*>(dimension_ops::show_plane(undo, f, a, plane, gone)); });
}

void ImGuiIntegration::show_in_3d(Figure& fig, AxesBase* axes)
{
    defer_dimension_change(
        fig,
        axes,
        [chosen = selected_curves()](UndoManager*                 undo,
                                     Figure&                      f,
                                     AxesBase&                    a,
                                     const dimension_ops::GoneFn& gone) -> AxesBase*
        {
            auto* flat = dynamic_cast<Axes*>(&a);
            return flat ? dimension_ops::raise(undo, f, *flat, chosen, gone) : nullptr;
        });
}

void ImGuiIntegration::set_depth(AxesBase&                         axes,
                                 std::vector<dimension_ops::Depth> depths,
                                 const std::string&                label,
                                 const std::function<void()>&      done)
{
    const series_ops::AxesRef at = series_ops::find_axes(series_ops_host_, &axes);
    if (Figure* f = at.axes ? series_ops_host_.figure(at.figure) : nullptr)
        defer_dimension_change(
            *f,
            &axes,
            [depths = std::move(depths), label](UndoManager*                 undo,
                                                Figure&                      f,
                                                AxesBase&                    a,
                                                const dimension_ops::GoneFn& gone) -> AxesBase*
            {
                auto here = depths;
                std::erase_if(here,
                              [&](const dimension_ops::Depth& d) {
                                  return std::ranges::none_of(a.series(),
                                                              [&](const auto& s)
                                                              { return s.get() == d.series; });
                              });
                if (auto* solid = dynamic_cast<Axes3D*>(&a))
                    return dimension_ops::fill_z(undo, f, *solid, std::move(here), label) ? &a
                                                                                          : nullptr;
                return dimension_ops::raise_with(undo,
                                                 f,
                                                 static_cast<Axes&>(a),
                                                 std::move(here),
                                                 label,
                                                 gone);
            });
    defer_figure_change(done);
}

void ImGuiIntegration::defer_dimension_change(Figure& fig, AxesBase* axes, DimensionChange change)
{
    const Figure* const wanted = &fig;
    defer_figure_change(
        [this, wanted, axes, change = std::move(change)]
        {
            // The figure may be closed and the axes gone by now.
            const series_ops::AxesRef ref = series_ops::find_axes(series_ops_host_, axes);
            Figure*                   f = ref.axes ? series_ops_host_.figure(ref.figure) : nullptr;
            if (!f || f != wanted)
                return;
            const bool inspected = selection_ctx_.axes_base == ref.axes;
            const auto gone      = [this, id = ref.figure](AxesBase& a)
            {
                if (series_ops_host_.axes_detached)
                    series_ops_host_.axes_detached(id, &a);
            };
            AxesBase* made = change(undo_manager_, *f, *ref.axes, gone);
            if (!made)
                return;
            if (input_handler_)
                input_handler_->set_active_axes_base(made);
            if (inspected)
            {
                selection_ctx_.select_axes(f, dynamic_cast<Axes*>(made), 0);
                selection_ctx_.axes_base = made;
            }
        });
}

void ImGuiIntegration::flush_deferred_figure_changes()
{
    for (const auto& change : std::exchange(deferred_figure_changes_, {}))
        change();
}

}   // namespace spectra

#endif
