#pragma once

// dimension_ops.hpp — turning a 3D plot into a 2D one of two of its axes, and a 2D plot into
// a 3D one.  Each is a real plot of its kind, in the same grid cell and in one undo step
// (edit_structure()).  No drawing here: ui/animation/dimension_transition.hpp shows the change as
// a turn of the camera.
//
//  - 3D to 2D: lines and points keep their third coordinate (detail::SeriesColumns::depth())
//    and the axes keep the 3D ones they were (Axes::flat_view()).
//  - 2D to 3D: a plot with a third coordinate goes back to where it was, with the limits,
//    labels and styles it has now.  Another plot takes it from its curves: two over the same
//    x become one line (x, first, second), three become the line (first, second, third).
//
// What a 3D plot has no place for goes: annotations, reference lines, marked ranges.  Undo
// brings it back.

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <spectra/fwd.hpp>

#include "core/flat_view.hpp"
#include "data/sample_view.hpp"

namespace spectra
{

class UndoManager;

namespace dimension_ops
{

// Called with the axes that are about to be destroyed: nothing may keep them.
using GoneFn = std::function<void(AxesBase&)>;

// Why @p axes cannot be shown flat, "" when it can.
std::string flatten_blocked_reason(const Figure& fig, const Axes3D& axes);
// The 2D axes that show @p plane of @p axes, in its place.  Null when that is blocked.
Axes* flatten(UndoManager*  undo,
              Figure&       fig,
              Axes3D&       axes,
              FlatPlane     plane,
              const GoneFn& gone = {});

// The same for any plot: a 3D one, or a 2D one that shows another plane of the 3D plot it was
// (one undo step).
std::string plane_blocked_reason(const Figure& fig, const AxesBase& axes, FlatPlane plane);
Axes*       show_plane(UndoManager*  undo,
                       Figure&       fig,
                       AxesBase&     axes,
                       FlatPlane     plane,
                       const GoneFn& gone = {});

// Whether @p axes has a third coordinate to show.
bool has_depth(const Axes& axes);
// The curves that make the 3D one of a plot without a third coordinate, in this order: those
// of @p chosen that are on @p axes when there are any, else all that are shown.
std::vector<const Series*> curves_to_raise(const Axes& axes, std::span<const Series* const> chosen);
// Why @p axes cannot be shown in 3D, "" when it can.
std::string raise_blocked_reason(const Figure&                  fig,
                                 const Axes&                    axes,
                                 std::span<const Series* const> chosen = {});
// What raise() makes of a plot with a third coordinate, for another use: in no figure, and
// @p axes stays.
std::unique_ptr<Axes3D> raised_copy(const Axes& axes);
// The 3D axes made of @p axes, in its place.  Null when that is blocked.
Axes3D* raise(UndoManager*                   undo,
              Figure&                        fig,
              Axes&                          axes,
              std::span<const Series* const> chosen = {},
              const GoneFn&                  gone   = {});

// A third coordinate for a line or scatter: one value per point, and the curve's data
// binding with it.
struct Depth
{
    Series*             series = nullptr;
    std::vector<double> values;
    std::string         binding;
};
// Gives the curves of @p axes their third coordinate, called @p label, and shows them in 3D.
// The others lie at 0.
Axes3D* raise_with(UndoManager*       undo,
                   Figure&            fig,
                   Axes&              axes,
                   std::vector<Depth> depths,
                   const std::string& label,
                   const GoneFn&      gone = {});
// The same for curves of a 3D plot that have no z yet.
bool fill_z(UndoManager*       undo,
            Figure&            fig,
            Axes3D&            axes,
            std::vector<Depth> depths,
            const std::string& label);

}   // namespace dimension_ops

}   // namespace spectra
