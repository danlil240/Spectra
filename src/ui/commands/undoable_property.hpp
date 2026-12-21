#pragma once

#include <functional>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "doc_edit.hpp"
#include "undo_manager.hpp"

namespace spectra
{

// ─── Convenience helpers for undoable property mutations ─────────────────────
// Each makes its change as one edit() (doc_edit.hpp) of the figure that holds
// the axes or series: the undo step is the change's ops by node ID.  All
// helpers are safe to call with a null UndoManager pointer (the change still
// happens; nothing is pushed), and push nothing when nothing changed.

// Generic: push a value change with a setter lambda
template <typename T>
void undoable_set(UndoManager*                  mgr,
                  const std::string&            description,
                  T                             before,
                  T                             after,
                  std::function<void(const T&)> setter)
{
    if (setter)
        setter(after);
    if (mgr)
        mgr->push_value<T>(description, before, after, std::move(setter));
}

// ─── Axis style ──────────────────────────────────────────────────────────────

// Set an axes' AxisStyle (tick / label sizes and colours, grid, tick length)
// to `after`; undo restores `before`.  Nothing is pushed when they are equal.
inline void undoable_axis_style(UndoManager*       mgr,
                                Figure&            fig,
                                AxesBase&          ax,
                                const AxisStyle&   before,
                                const AxisStyle&   after,
                                const std::string& description = "Change axis style",
                                const void*        owner       = nullptr)
{
    auto same_color = [](const Color& a, const Color& b)
    { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    const bool unchanged =
        same_color(before.tick_color, after.tick_color)
        && same_color(before.label_color, after.label_color)
        && same_color(before.grid_color, after.grid_color)
        && before.tick_length == after.tick_length && before.label_size == after.label_size
        && before.title_size == after.title_size && before.grid_width == after.grid_width
        && before.tick_size == after.tick_size;
    if (!mgr || unchanged)
    {
        ax.axis_style() = after;
        return;
    }
    // The edit starts where the caller's gesture did (`after` may be the
    // axes' own style: copied first).
    const AxisStyle target = after;
    ax.axis_style()        = before;
    edit(mgr, fig, description, [&] { ax.axis_style() = target; }, owner);
}

// ─── Axis limits ─────────────────────────────────────────────────────────────

inline void undoable_xlim(UndoManager* mgr, Figure& fig, Axes& ax, float new_min, float new_max)
{
    edit(mgr, fig, "Change X limits", [&] { ax.xlim(new_min, new_max); });
}

inline void undoable_ylim(UndoManager* mgr, Figure& fig, Axes& ax, float new_min, float new_max)
{
    edit(mgr, fig, "Change Y limits", [&] { ax.ylim(new_min, new_max); });
}

inline void undoable_set_limits(UndoManager* mgr,
                                Figure&      fig,
                                Axes&        ax,
                                AxisLimits   new_x,
                                AxisLimits   new_y)
{
    edit(mgr,
         fig,
         "Change axis limits",
         [&]
         {
             ax.xlim(new_x.min, new_x.max);
             ax.ylim(new_y.min, new_y.max);
         });
}

// ─── Grid toggle ─────────────────────────────────────────────────────────────

inline void undoable_toggle_grid(UndoManager* mgr,
                                 Figure&      fig,
                                 Axes&        ax,
                                 const void*  owner = nullptr)
{
    const bool on = !ax.grid_enabled();
    edit(mgr, fig, on ? "Show grid" : "Hide grid", [&] { ax.set_grid_enabled(on); }, owner);
}

// ─── Border toggle ──────────────────────────────────────────────────────────

inline void undoable_toggle_border(UndoManager* mgr,
                                   Figure&      fig,
                                   Axes&        ax,
                                   const void*  owner = nullptr)
{
    const bool on = !ax.border_enabled();
    edit(mgr, fig, on ? "Show border" : "Hide border", [&] { ax.set_border_enabled(on); }, owner);
}

// ─── Series visibility ──────────────────────────────────────────────────────

inline void undoable_toggle_series_visibility(UndoManager* mgr, Figure& fig, Series& s)
{
    const bool        on   = !s.visible();
    const std::string name = s.label().empty() ? "series" : s.label();
    edit(mgr, fig, on ? "Show " + name : "Hide " + name, [&] { s.visible(on); });
}

// ─── Series color ────────────────────────────────────────────────────────────

// Undo back to a palette / format-letter colour keeps following the theme:
// the colour's slot and letter are in the step with it.
inline void undoable_set_series_color(UndoManager* mgr,
                                      Figure&      fig,
                                      Series&      s,
                                      const Color& new_color)
{
    edit(mgr,
         fig,
         "Change color of " + (s.label().empty() ? std::string("series") : s.label()),
         [&] { s.set_color(new_color); });
}

// ─── Line width ──────────────────────────────────────────────────────────────

inline void undoable_set_line_width(UndoManager* mgr, Figure& fig, LineSeries& ls, float new_width)
{
    edit(mgr, fig, "Change line width", [&] { ls.width(new_width); });
}

// ─── Marker size ─────────────────────────────────────────────────────────────

inline void undoable_set_marker_size(UndoManager*   mgr,
                                     Figure&        fig,
                                     ScatterSeries& sc,
                                     float          new_size)
{
    edit(mgr, fig, "Change marker size", [&] { sc.size(new_size); });
}

// ─── Line style ──────────────────────────────────────────────────────────────

inline void undoable_set_line_style(UndoManager* mgr, Figure& fig, Series& s, LineStyle new_style)
{
    edit(mgr, fig, "Change line style", [&] { s.line_style(new_style); });
}

// ─── Marker style ────────────────────────────────────────────────────────────

inline void undoable_set_marker_style(UndoManager* mgr,
                                      Figure&      fig,
                                      Series&      s,
                                      MarkerStyle  new_style)
{
    edit(mgr, fig, "Change marker style", [&] { s.marker_style(new_style); });
}

// ─── Series marker size (on base Series) ─────────────────────────────────────

inline void undoable_set_series_marker_size(UndoManager* mgr,
                                            Figure&      fig,
                                            Series&      s,
                                            float        new_size)
{
    edit(mgr, fig, "Change marker size", [&] { s.marker_size(new_size); });
}

// ─── Series opacity ──────────────────────────────────────────────────────────

inline void undoable_set_opacity(UndoManager* mgr, Figure& fig, Series& s, float new_opacity)
{
    edit(mgr, fig, "Change opacity", [&] { s.opacity(new_opacity); });
}

// ─── Legend visibility ───────────────────────────────────────────────────────

inline void undoable_toggle_legend(UndoManager* mgr, Figure& fig)
{
    const bool on = !fig.legend().visible;
    edit(mgr, fig, on ? "Show legend" : "Hide legend", [&] { fig.legend().visible = on; }, &fig);
}

// ─── Axis title / labels ────────────────────────────────────────────────────

inline void undoable_set_title(UndoManager*       mgr,
                               Figure&            fig,
                               Axes&              ax,
                               const std::string& new_title)
{
    edit(mgr, fig, "Change title", [&] { ax.title(new_title); });
}

inline void undoable_set_xlabel(UndoManager*       mgr,
                                Figure&            fig,
                                Axes&              ax,
                                const std::string& new_label)
{
    edit(mgr, fig, "Change X label", [&] { ax.xlabel(new_label); });
}

inline void undoable_set_ylabel(UndoManager*       mgr,
                                Figure&            fig,
                                Axes&              ax,
                                const std::string& new_label)
{
    edit(mgr, fig, "Change Y label", [&] { ax.ylabel(new_label); });
}

// ─── Grouped multi-axes operations ──────────────────────────────────────────

// Toggle grid on all 2D axes in a figure as a single undo action
// (Axes3D grid is always rendered and not togglable via this function)
inline void undoable_toggle_grid_all(UndoManager* mgr, Figure& fig)
{
    if (mgr)
        mgr->begin_group("Toggle grid");
    for (auto& ax : fig.axes_mut())
    {
        if (ax)
            undoable_toggle_grid(mgr, fig, *ax, &fig);
    }
    if (mgr)
        mgr->end_group();
}

// Toggle border on all 2D axes in a figure as a single undo action
// (Axes3D border is always rendered and not togglable via this function)
inline void undoable_toggle_border_all(UndoManager* mgr, Figure& fig)
{
    if (mgr)
        mgr->begin_group("Toggle border");
    for (auto& ax : fig.axes_mut())
    {
        if (ax)
            undoable_toggle_border(mgr, fig, *ax, &fig);
    }
    if (mgr)
        mgr->end_group();
}

// Capture full figure axis state for undo (e.g., before auto-fit / reset view)
// Captures both 2D axes (xlim/ylim) and 3D axes (xlim/ylim/zlim + camera).
struct FigureAxisSnapshot
{
    struct Entry2D
    {
        Axes*      axes;
        AxisLimits x_limits;
        AxisLimits y_limits;
    };
    struct Entry3D
    {
        Axes3D*    axes;
        AxisLimits x_limits;
        AxisLimits y_limits;
        AxisLimits z_limits;
        Camera     camera;
    };
    std::vector<Entry2D> entries;
    std::vector<Entry3D> entries3d;
};

inline FigureAxisSnapshot capture_figure_axes(Figure& fig)
{
    FigureAxisSnapshot snap;
    for (auto& ax : fig.axes_mut())
    {
        if (ax)
        {
            snap.entries.push_back({ax.get(), ax->x_limits(), ax->y_limits()});
        }
    }
    for (auto& ax_base : fig.all_axes_mut())
    {
        if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
        {
            snap.entries3d.push_back(
                {ax3d, ax3d->x_limits(), ax3d->y_limits(), ax3d->z_limits(), ax3d->camera()});
        }
    }
    return snap;
}

inline void restore_figure_axes(const FigureAxisSnapshot& snap)
{
    for (auto& e : snap.entries)
    {
        if (e.axes)
        {
            e.axes->xlim(e.x_limits.min, e.x_limits.max);
            e.axes->ylim(e.y_limits.min, e.y_limits.max);
        }
    }
    for (auto& e : snap.entries3d)
    {
        if (e.axes)
        {
            e.axes->xlim(e.x_limits.min, e.x_limits.max);
            e.axes->ylim(e.y_limits.min, e.y_limits.max);
            e.axes->zlim(e.z_limits.min, e.z_limits.max);
            e.axes->camera() = e.camera;
            e.axes->camera().update_position_from_orbit();
        }
    }
}

inline void undoable_reset_view(UndoManager* mgr, Figure& fig)
{
    auto before = capture_figure_axes(fig);
    for (auto& ax : fig.axes_mut())
    {
        if (ax)
            ax->auto_fit();
    }
    for (auto& ax_base : fig.all_axes_mut())
    {
        if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
            ax3d->auto_fit();
    }
    auto after = capture_figure_axes(fig);
    if (mgr)
    {
        // Not as ops: auto_fit() leaves the limits autoscaled, but the redo
        // callback sets them explicit, so it never gives the pushed state back.
        mgr->push(UndoAction{"Reset view",
                             [before]() { restore_figure_axes(before); },
                             [after]() { restore_figure_axes(after); },
                             &fig});
    }
}

}   // namespace spectra
