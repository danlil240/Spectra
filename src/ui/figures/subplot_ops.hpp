#pragma once

// subplot_ops.hpp — grow a figure's 2D subplot grid from the UI.

#include <cstddef>
#include <memory>

namespace spectra
{

class Axes;
class Figure;
class UndoManager;

// The figure's first 2D axes; a figure without one gets a 1x1 plot first, as
// an undo step named "New plot" when `undo` is set.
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

// Redo: put a detached subplot back at `slot` of a `rows` x `cols` grid.
// Fails (and leaves `axes` with the caller) when the grid has another
// column count now or the slot is taken.
bool reattach_subplot(Figure& fig, std::unique_ptr<Axes>& axes, size_t slot, int rows, int cols);

}   // namespace spectra
