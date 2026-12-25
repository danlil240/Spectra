#pragma once

// What a 3D axes draws around its series, in data coordinates: the grid on the
// back faces of the box, the edges of the box, tick marks and the axis arrows.
// The renderer (render/render_3d.cpp) and the vector export
// (io/vector_scene.cpp) both draw these.

#include <array>
#include <string>
#include <vector>

#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/math3d.hpp>

#include "draw/axes3d_view.hpp"

namespace spectra
{

// The ticks of the x, y and z axis.  Placing and naming them costs more than
// using them: compute them once.
using Axes3DTicks = std::array<TickResult, 3>;
Axes3DTicks axes3d_ticks(const Axes3D& axes);

struct Line3D
{
    vec3 from, to;
};

// Empty without Axes3D::grid_enabled().
std::vector<Line3D> grid_lines(const Axes3D&      axes,
                               const Axes3DView&  view,
                               const Axes3DTicks& ticks);

// The edges Axes3D::box_style() asks for.
std::vector<Line3D> box_lines(const Axes3D& axes, const Axes3DView& view);

// Outwards from the box edges that carry the tick labels.
std::vector<Line3D> tick_marks(const Axes3DView& view, const Axes3DTicks& ticks);

// The arrows of the x, y and z axis, each going on where its axis ends: the
// horizontal ones at the lowest values of the others, the vertical one at the
// edge with its ticks.  They
// are shortened to end inside `cell` (axes3d_cell_rect()) and below the title,
// with room for the name at the tip, as long as their axis ends in there.
// None when the axes are hidden (AxesBase::show_axes), like the lines above.
struct AxisArrow
{
    Line3D line;
    Color  color;
};
std::vector<AxisArrow> axis_arrows(const Axes3D& axes, const Axes3DView& view, const Rect& cell);

}   // namespace spectra
