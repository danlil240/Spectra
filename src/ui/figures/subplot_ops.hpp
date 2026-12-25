#pragma once

// subplot_ops.hpp — grow a figure's 2D subplot grid from the UI.

#include <cstddef>
#include <memory>
#include <vector>

namespace spectra
{

class Axes;
class AxesBase;
class Figure;
class UndoManager;

// The figure's first 2D axes; null when it has none.  Figure::axes() has a
// null entry for a cell with a 3D plot, so its first entry can be null.
Axes* first_plot(const Figure& fig);

// The axes in each cell of the figure's grid: its 3D plot, else its 2D plot,
// null where there is none.
std::vector<AxesBase*> axes_by_cell(const Figure& fig);

// The figure's first axes in grid order, 2D or 3D; null when it has none.
AxesBase* first_axes(const Figure& fig);

// The figure's first 2D axes; a figure without one gets a 1x1 plot first, as
// an undo step named "New plot" when `undo` is set.  Below 3D plots it gets a
// new row, which undo does not take away.
Axes& first_plot_or_new(UndoManager* undo, Figure& fig);

// Add an empty subplot to `fig`: a new row at the bottom (`right` false) or a
// new column at the right (`right` true), in the column / row of `near` (the
// first cell when null or not in the figure).  Existing subplots keep their
// place and their contents.  Returns the new axes; null for figures with 3D
// axes, whose layout is not a plain 2D grid.
Axes* add_subplot(Figure& fig, const Axes* near, bool right);

// Undo of add_subplot(fig, near, false): take `axes` out of `fig` and drop
// the grid rows left empty at the bottom, keeping at least `min_rows`.  The
// caller keeps the axes alive (for redo), so pointers the UI still holds
// stay valid.  `slot` receives its index in Figure::axes().  Null when
// `fig` does not own `axes`.
std::unique_ptr<Axes> detach_subplot(Figure& fig, const Axes* axes, size_t& slot, int min_rows);

}   // namespace spectra
