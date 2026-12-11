#pragma once

// subplot_ops.hpp — grow a figure's 2D subplot grid from the UI.

namespace spectra
{

class Axes;
class Figure;

// Add an empty subplot to `fig`: a new row at the bottom (`right` false) or a
// new column at the right (`right` true), in the column / row of `near` (the
// first cell when null or not in the figure).  Existing subplots keep their
// place and their contents.  Returns the new axes; null for figures with 3D
// axes, whose layout is not a plain 2D grid.
Axes* add_subplot(Figure& fig, const Axes* near, bool right);

}   // namespace spectra
