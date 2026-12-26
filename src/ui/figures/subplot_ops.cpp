#include "ui/figures/subplot_ops.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "ui/commands/doc_edit.hpp"
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

namespace spectra
{

Axes* first_plot(const Figure& fig)
{
    for (const auto& ax : fig.axes())
        if (ax)
            return ax.get();
    return nullptr;
}

std::vector<AxesBase*> axes_by_cell(const Figure& fig)
{
    std::vector<AxesBase*> cells(std::max(fig.axes().size(), fig.all_axes().size()));
    for (size_t i = 0; i < cells.size(); ++i)
    {
        if (i < fig.all_axes().size() && fig.all_axes()[i])
            cells[i] = fig.all_axes()[i].get();
        else if (i < fig.axes().size())
            cells[i] = fig.axes()[i].get();
    }
    return cells;
}

AxesBase* first_axes(const Figure& fig)
{
    for (AxesBase* ax : axes_by_cell(fig))
        if (ax)
            return ax;
    return nullptr;
}

Axes& first_plot_or_new(UndoManager* undo, Figure& fig)
{
    if (Axes* ax = first_plot(fig))
        return *ax;
    // Below the 3D plots, if there are any: a cell shows one plot.
    const bool below = first_axes(fig) != nullptr;
    const int  rows  = below ? std::max(1, fig.grid_rows()) : 0;
    const int  cols  = below ? std::max(1, fig.grid_cols()) : 1;
    // edit_structure() runs the change even with a null manager.
    edit_structure(undo,
                   fig,
                   "New plot",
                   [&](StructureChange&) { fig.subplot(rows + 1, cols, rows * cols + 1); });
    return *first_plot(fig);
}

Axes* add_subplot(Figure& fig, const Axes* near, bool right)
{
    for (const auto& ax : fig.all_axes())
    {
        if (ax)
            return nullptr;
    }
    auto& axes = fig.axes_mut();
    if (axes.empty())
        return &fig.subplot(1, 1, 1);

    const int rows     = std::max(1, fig.grid_rows());
    const int cols     = std::max(1, fig.grid_cols());
    int       near_idx = 0;
    for (size_t i = 0; i < axes.size(); ++i)
    {
        if (axes[i] && axes[i].get() == near)
            near_idx = static_cast<int>(i);
    }
    const int near_row = std::min(near_idx / cols, rows - 1);
    const int near_col = near_idx % cols;

    // The new subplot reads time the way its neighbour does (a figure that
    // shares its x axis shows one time base).
    const Axes* source = axes[static_cast<size_t>(near_idx)].get();
    auto        adopt  = [source](Axes& made) -> Axes*
    {
        if (source)
        {
            made.xaxis_datetime(source->xaxis_datetime());
            made.xaxis_time_origin(source->xaxis_time_origin());
            made.marked_ranges(source->marked_ranges());
        }
        return &made;
    };

    if (!right)
        return adopt(fig.subplot(rows + 1, cols, rows * cols + near_col + 1));

    // A new column changes every row-major index: move the axes over.
    std::vector<std::unique_ptr<Axes>> old = std::move(axes);
    axes.clear();
    axes.resize(static_cast<size_t>(rows) * static_cast<size_t>(cols + 1));
    for (size_t i = 0; i < old.size(); ++i)
    {
        const int r = static_cast<int>(i) / cols;
        const int c = static_cast<int>(i) % cols;
        if (old[i] && r < rows)
            axes[static_cast<size_t>(r * (cols + 1) + c)] = std::move(old[i]);
    }
    fig.set_grid(rows, cols + 1);
    return adopt(fig.subplot(rows, cols + 1, near_row * (cols + 1) + cols + 1));
}

std::unique_ptr<Axes> detach_subplot(Figure& fig, const Axes* axes, size_t& slot, int min_rows)
{
    auto& list = fig.axes_mut();
    for (size_t i = 0; i < list.size(); ++i)
    {
        if (!list[i] || list[i].get() != axes)
            continue;
        std::unique_ptr<Axes> out = std::move(list[i]);
        slot                      = i;
        // Out of every share group: the figure's other subplots must not
        // follow (or keep a pointer to) an axes that is not shown.
        out->unshare_x();
        out->unshare_y();
        while (!list.empty() && !list.back())
            list.pop_back();
        const int cols   = std::max(1, fig.grid_cols());
        const int needed = static_cast<int>((list.size() + static_cast<size_t>(cols) - 1)
                                            / static_cast<size_t>(cols));
        fig.set_grid(std::max({1, min_rows, needed}), cols);
        return out;
    }
    return nullptr;
}

}   // namespace spectra
