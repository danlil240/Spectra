#pragma once

// Whole-layout operations on the canvas split tree: complete snapshots (for
// undo), arranging the open figures as columns / rows / a grid, equal pane
// sizes, and closing a pane without losing its tabs.

#include <spectra/fwd.hpp>

#include <memory>
#include <string>
#include <vector>

#include "ui/docking/dock_system.hpp"

namespace spectra::dock_arrange
{

// One node of a captured split tree.  Unlike DockSystem::serialize() a leaf
// keeps every tab of its pane, not just the active one.
struct Node
{
    bool                        leaf = true;
    std::vector<FigureId>       figures;                         // leaf: tabs in order
    FigureId                    active    = INVALID_FIGURE_ID;   // leaf: shown tab
    SplitDirection              direction = SplitDirection::Horizontal;
    float                       ratio     = 0.5f;
    std::shared_ptr<const Node> first;
    std::shared_ptr<const Node> second;
};

struct Snapshot
{
    std::shared_ptr<const Node> root;
    FigureId                    active = INVALID_FIGURE_ID;

    bool operator==(const Snapshot& other) const;
};

Snapshot capture(const DockSystem& dock);

// Rebuild the split tree from `snap`.  Figures not in `existing` are dropped
// (panes left empty are closed); figures of `existing` that the snapshot does
// not mention are added as tabs of the active pane, so no figure is ever left
// without a tab.
void restore(DockSystem& dock, const Snapshot& snap, const std::vector<FigureId>& existing);

// Rebuild the split tree from the dock state of a file, which has figure
// positions in place of ids: `figures` are the figures now, in that order, with
// INVALID_FIGURE_ID for one that could not be loaded.
// As with restore() each of them gets a tab, and no pane is empty.  Returns
// false, with nothing changed, when `state` cannot be read.
bool restore_saved(DockSystem&                  dock,
                   const std::string&           state,
                   const std::vector<FigureId>& figures);

enum class Mode
{
    SideBySide,   // one column per figure
    Stacked,      // one row per figure
    Grid,         // near-square grid, rows of equal height
};

// The layout arrange() builds: one equally sized pane per figure, in order.
// Beyond SplitViewManager::MAX_PANES the remaining figures become tabs of the
// last pane.
Snapshot make_layout(const std::vector<FigureId>& figures, Mode mode, FigureId active);

// Rearrange the panes so every figure gets its own, equally sized pane.
// Returns false when there are fewer than two figures.
bool arrange(DockSystem& dock, const std::vector<FigureId>& figures, Mode mode, FigureId active);

// Give every pane of a row / column the same size.  Returns true when a
// ratio changed.
bool equalize(DockSystem& dock);

// Close the pane that shows `figure`; its tabs move to the neighbouring pane
// instead of being left without one.
bool close_pane_keep_tabs(DockSystem& dock, FigureId figure);

// Right-click menu of the splitter between two panes (QA S2-21).
enum class SplitterAction
{
    Equalize,      // both sides get half
    Swap,          // the two sides change places
    CloseFirst,    // close the left / top pane, its tabs move across
    CloseSecond,   // close the right / bottom pane, its tabs move across
};

// Menu text, e.g. "Close Left Pane" for a side-by-side split.
const char* splitter_action_label(const SplitPane& splitter, SplitterAction action);
// Whether the action applies to `splitter` (a split node): closing needs
// that side to be a single pane, equalizing a ratio other than one half.
bool splitter_action_available(const SplitPane& splitter, SplitterAction action);
// Apply it to `splitter`, a split node of `dock`.  Returns true when the
// layout changed.
bool apply_splitter_action(DockSystem& dock, SplitPane& splitter, SplitterAction action);

}   // namespace spectra::dock_arrange
