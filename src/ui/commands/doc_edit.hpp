#pragma once

// One entry point for a property edit of a figure, in either process: an
// edit is a transaction of Set ops by node ID, and its undo step holds their
// inverse, never callbacks a caller wrote.
//
// edit() captures the figure's document, runs the change and finds it as Set
// ops (ipc::property_ops() against the document before).  Only the change's
// own properties are in them: what changed before the edit without a push
// (auto-zoom, a drag) is not, so its undo leaves that alone.  The step is
// made by the UndoManager's edit hook, which the process installs:
//  - the in-process app (OpsUndo, ui/commands/ops_undo.hpp): the step flips
//    the ops on the figure by its FigureId;
//  - a window process (agent::WindowUndo): the ops are queued for the
//    backend at once (the bridge does not find them again), and the step
//    flips them there as ops;
//  - no hook, or a figure the hook does not know (headless use, tests): the
//    step flips the ops on the figure by pointer, as the callbacks it
//    replaces did; the figure must outlive the step.
//
// `change` writes document properties of nodes that exist, on the UI thread
// that owns the figure: no structure, no samples, no state outside the
// document (that is not undone).  A structure change in it is a programming
// error: it is logged, and the step holds only the property changes of the
// nodes that were there before (nothing is pushed when they do not invert).
//
// A gesture (a drag, a colour picker) is one edit: the caller puts the
// property back where the gesture started and calls edit() once at its end
// with a change that sets the final value.  Groups (UndoManager::begin_group)
// work as for any push.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"

namespace spectra
{

class Figure;
class UndoManager;

// What an edit hook gets (UndoManager::set_edit_hook()).
struct DocEdit
{
    Figure&                    figure;
    ipc::FigureDocument        before;    // its document before the change (no samples)
    std::vector<ipc::SeriesOp> ops;       // the change: before -> the figure now
    std::vector<ipc::SeriesOp> inverse;   // what undoes it on `before`
};

// Runs @p change on @p fig, records it as Set ops by node ID and pushes one
// undo step named @p label (owned by @p owner, see UndoAction::owner) that
// holds their inverse.  Returns true when a step was pushed: false when
// nothing changed, the change does not invert, or @p mgr is null (the change
// still runs).
bool edit(UndoManager*                 mgr,
          Figure&                      fig,
          std::string                  label,
          const std::function<void()>& change,
          const void*                  owner = nullptr);

// The flip of a step of Set ops on @p fig (undo and redo alike): the ops
// that still apply to the figure as it is now are applied, and their inverse
// replaces @p ops.  False, with the reason in @p why, when they do not invert
// (@p ops empties: the step does nothing from then on) or do not apply (the
// figure and @p ops stay).
bool flip_ops(Figure& fig, std::vector<ipc::SeriesOp>& ops, std::string* why = nullptr);

}   // namespace spectra
