#ifdef SPECTRA_USE_IMGUI

    #include "marker_actions.hpp"

    #include <algorithm>
    #include <cmath>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>

    #include "core/axis_scale.hpp"
    #include "data_interaction.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/undo_manager.hpp"

namespace spectra
{

namespace
{

bool series_in(const AxesBase& axes, const Series* s)
{
    for (const auto& p : axes.series())
        if (p.get() == s)
            return true;
    return false;
}

const AxesBase* owning_axes(const DataMarker& m, const Figure& figure)
{
    const AxesBase* want =
        m.is_3d ? static_cast<const AxesBase*>(m.axes3d) : static_cast<const AxesBase*>(m.axes);
    if (!want)
        return nullptr;
    for (const auto& a : figure.axes())
        if (a.get() == want)
            return a.get();
    for (const auto& a : figure.all_axes())
        if (a.get() == want)
            return a.get();
    return nullptr;
}

bool same_marker(const DataMarker& a, const DataMarker& b)
{
    return a.series == b.series && a.point_index == b.point_index && a.axes == b.axes
           && a.axes3d == b.axes3d && a.is_3d == b.is_3d && a.data_x == b.data_x
           && a.data_y == b.data_y && a.data_z == b.data_z;
}

int find_marker(const DataInteraction& di, const DataMarker& m)
{
    const auto& all = di.markers();
    for (size_t i = 0; i < all.size(); ++i)
        if (same_marker(all[i], m))
            return static_cast<int>(i);
    return -1;
}

// A tip removed for undo, held by the id of its series (an address can be
// reused by a later series).
struct SavedTip
{
    size_t        index;
    DataMarker    tip;
    std::uint64_t series_id;
};

// The figure a step was made on (see DataInteraction::StepFigure): by its ID
// after a tab switch, or the current figure while it is that one.
Figure* step_target(const DataInteraction&             di,
                    const DataInteraction::StepFigure& on,
                    const CurrentFigureFn&             current_figure)
{
    return di.resolve(on, current_figure ? current_figure() : nullptr);
}

// Re-insert @p saved (index, marker) pairs, ascending by index, that still
// belong to the step's figure and are not already present.
void restore_markers(DataInteraction&                   di,
                     const std::vector<SavedTip>&       saved,
                     const DataInteraction::StepFigure& on,
                     const CurrentFigureFn&             current_figure)
{
    Figure* fig = step_target(di, on, current_figure);
    if (!fig)
        return;
    for (const auto& s : saved)
    {
        const std::optional<DataMarker> live = rebind_tip(s.tip, s.series_id, *fig);
        if (live && marker_in_figure(*live, *fig) && find_marker(di, *live) < 0)
            di.insert_marker(s.index, *live);
    }
}

void remove_saved(DataInteraction&                   di,
                  const std::vector<SavedTip>&       saved,
                  const DataInteraction::StepFigure& on,
                  const CurrentFigureFn&             current_figure)
{
    Figure* fig = step_target(di, on, current_figure);
    if (!fig)
        return;
    for (const auto& s : saved)
    {
        const std::optional<DataMarker> live = rebind_tip(s.tip, s.series_id, *fig);
        if (!live)
            continue;
        const int i = find_marker(di, *live);
        if (i >= 0)
            di.remove_marker(static_cast<size_t>(i));
    }
}

}   // namespace

bool marker_in_figure(const DataMarker& m, const Figure& figure)
{
    const AxesBase* axes = owning_axes(m, figure);
    return axes != nullptr && series_in(*axes, m.series);
}

const Series* find_series_by_id(const Figure& figure, std::uint64_t id)
{
    if (id == 0)
        return nullptr;
    auto in_axes = [id](const AxesBase& a) -> const Series*
    {
        for (const auto& sp : a.series())
            if (sp && sp->instance_id() == id)
                return sp.get();
        return nullptr;
    };
    for (const auto& a : figure.axes())
        if (const Series* s = in_axes(*a))
            return s;
    for (const auto& a : figure.all_axes())
        if (const Series* s = in_axes(*a))
            return s;
    return nullptr;
}

std::optional<DataMarker> rebind_tip(DataMarker tip, std::uint64_t series_id, const Figure& figure)
{
    if (series_id == 0)
        return std::nullopt;
    auto rebind = [&tip, series_id](const AxesBase& a) -> std::optional<DataMarker>
    {
        const Series* live = nullptr;
        for (const auto& sp : a.series())
            if (sp && sp->instance_id() == series_id)
            {
                live = sp.get();
                break;
            }
        if (!live)
            return std::nullopt;
        if (tip.is_3d)
        {
            tip.axes3d = dynamic_cast<const Axes3D*>(&a);
            if (!tip.axes3d)
                return std::nullopt;
        }
        else
        {
            tip.axes = dynamic_cast<const Axes*>(&a);
            if (!tip.axes)
                return std::nullopt;
        }
        tip.series = live;
        return tip;
    };
    for (const auto& a : figure.axes())
        if (auto out = rebind(*a))
            return out;
    for (const auto& a : figure.all_axes())
        if (auto out = rebind(*a))
            return out;
    return std::nullopt;
}

std::vector<size_t> figure_marker_indices(const std::vector<DataMarker>& markers,
                                          const Figure&                  figure)
{
    std::vector<size_t> out;
    for (size_t i = 0; i < markers.size(); ++i)
        if (marker_in_figure(markers[i], figure))
            out.push_back(i);
    return out;
}

std::string marker_series_name(const DataMarker& m)
{
    return m.series_label.empty() ? std::string("Series") : m.series_label;
}

bool remove_marker_undoable(DataInteraction& di,
                            size_t           idx,
                            UndoManager*     undo,
                            CurrentFigureFn  current_figure)
{
    if (idx >= di.markers().size())
        return false;
    const DataMarker      m = di.markers()[idx];
    std::vector<SavedTip> saved{{idx, m, m.series ? m.series->instance_id() : 0}};
    di.remove_marker(idx);
    if (undo)
    {
        DataInteraction* dip   = &di;
        const auto       alive = di.alive();
        const auto       on    = di.step_figure(current_figure ? current_figure() : nullptr);
        undo->push(UndoAction{"Remove data tip",
                              [dip, saved, on, current_figure, alive]()
                              {
                                  if (alive.expired())
                                      return;
                                  restore_markers(*dip, saved, on, current_figure);
                              },
                              [dip, saved, on, current_figure, alive]()
                              {
                                  if (alive.expired())
                                      return;
                                  remove_saved(*dip, saved, on, current_figure);
                              },
                              &UI_STATE_OWNER});
    }
    return true;
}

size_t clear_figure_markers_undoable(DataInteraction& di,
                                     const Figure&    figure,
                                     UndoManager*     undo,
                                     CurrentFigureFn  current_figure)
{
    const std::vector<size_t> indices = figure_marker_indices(di.markers(), figure);
    if (indices.empty())
        return 0;
    std::vector<SavedTip> saved;
    saved.reserve(indices.size());
    for (size_t i : indices)
    {
        const DataMarker m = di.markers()[i];
        saved.push_back({i, m, m.series ? m.series->instance_id() : 0});
    }
    for (auto it = indices.rbegin(); it != indices.rend(); ++it)
        di.remove_marker(*it);
    if (undo)
    {
        DataInteraction* dip   = &di;
        const auto       alive = di.alive();
        const auto       on    = di.step_figure(&figure);
        undo->push(UndoAction{saved.size() == 1 ? "Clear data tip" : "Clear data tips",
                              [dip, saved, on, current_figure, alive]()
                              {
                                  if (alive.expired())
                                      return;
                                  restore_markers(*dip, saved, on, current_figure);
                              },
                              [dip, saved, on, current_figure, alive]()
                              {
                                  if (alive.expired())
                                      return;
                                  remove_saved(*dip, saved, on, current_figure);
                              },
                              &UI_STATE_OWNER});
    }
    return saved.size();
}

bool center_view_on_marker(const DataMarker&   m,
                           Figure&             figure,
                           UndoManager*        undo,
                           const FigureLookup& lookup)
{
    if (m.is_3d || !marker_in_figure(m, figure))
        return false;
    Axes* axes = nullptr;
    for (auto& a : figure.axes_mut())
        if (a.get() == m.axes)
            axes = a.get();
    if (!axes)
        return false;

    auto drawable = [](ScaleType s, double v)
    { return std::isfinite(v) && (!is_log_scale(s) || v > 0.0); };
    if (!drawable(axes->xscale(), m.data_x) || !drawable(axes->yscale(), m.data_y))
        return false;

    const AxisLimits old_x = axes->x_limits();
    const AxisLimits old_y = axes->y_limits();
    const AxisLimits new_x = zoom_limits_centered(axes->xscale(), old_x, m.data_x, 1.0);
    const AxisLimits new_y = zoom_limits_centered(axes->yscale(), old_y, m.data_y, 1.0);
    if (!(std::isfinite(new_x.min) && std::isfinite(new_x.max) && new_x.min < new_x.max
          && std::isfinite(new_y.min) && std::isfinite(new_y.max) && new_y.min < new_y.max))
        return false;
    // A view edit: its step holds the limits as ops by node ID, which the
    // app's step applies to the figure by its FigureId (nothing once closed).
    // Without a lookup the figure may be one no step can reach: no undo.
    const FigureId id       = lookup ? lookup.id_of(&figure) : INVALID_FIGURE_ID;
    const bool     undoable = undo && id != 0 && id != INVALID_FIGURE_ID;
    edit(undoable ? undo : nullptr,
         figure,
         "Go to data tip",
         [&]()
         {
             axes->xlim(new_x.min, new_x.max);
             axes->ylim(new_y.min, new_y.max);
         });
    return true;
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
