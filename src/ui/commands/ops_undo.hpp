#pragma once

// The in-process app's property undo steps as operations by node ID, not
// callbacks that hold pointers to figures, axes or series (the window
// process does the same with agent::WindowUndo).
//
// UndoManager stays the window's undo stack (labels, groups, menus).  An
// action opts in with UndoAction::as_ops: its callbacks change only document
// properties of nodes that exist (no structure, no samples, no state outside
// the document).  Every other action is left exactly as it is, without a
// look at any figure: plugins (also from other threads), the theme, the
// selection, view history and animations, data edits.
//
// pushed() finds the action's own change exactly, by running it once: each
// of the window's figures is captured (A, the state after the edit), the
// action's undo callback runs (B, the state before it), and the property
// changes A -> B (ipc::property_ops()) are the step's undo ops.  The redo
// callback then puts the figures back to A.  Properties that change without
// a push of their own (topic auto-zoom, animated limits and camera, inertial
// pan, a slider drag before its push) are not the action's and never enter
// its step, so undo leaves them alone.
//
// The action keeps its callbacks when its undo changed no document property,
// changed a figure's structure (axes, series, grid, twins, annotation
// counts), or redo did not give A back (the figure is then put back to A by
// ops, when only properties differ, so the push leaves it as the edit did).
//
// Undo and redo are the same flip of a step: the ops that still apply to the
// figure as it is now are applied, and their inverse becomes the step.  The
// step then holds only figure IDs and ops: it cannot reach a figure, axes or
// series that is gone, does nothing once its figure is closed, and a series
// made again with the same node ID (cut, then undo) gets the change.
//
// Threads: an action with as_ops is pushed, undone and redone on the UI
// thread that owns the window's figures; pushed() and the steps read and
// change the figures there without a lock.

#include <spectra/fwd.hpp>

#include <functional>
#include <memory>
#include <vector>

#include "ipc/message.hpp"

namespace spectra
{

class Figure;
class UndoManager;
struct UndoAction;

class OpsUndo : public std::enable_shared_from_this<OpsUndo>
{
   public:
    // How the window's figures are reached.
    struct Figures
    {
        std::function<std::vector<FigureId>()> ids;      // the window's figures
        std::function<Figure*(FigureId)>       figure;   // nullptr: closed
    };

    // Use through std::make_shared: the steps hold weak pointers to it.
    explicit OpsUndo(Figures figures);

    // UndoManager::set_push_hook(): makes an action with as_ops a step of
    // ops (see the top of this file); returns at once for any other.
    void pushed(UndoAction& action);

    // Makes an OpsUndo for @p figures and sets it as @p mgr's push hook,
    // which owns it.  Returns it (for tests).
    static std::shared_ptr<OpsUndo> install(UndoManager& mgr, Figures figures);

   private:
    struct Step
    {
        FigureId                   figure = 0;
        std::vector<ipc::SeriesOp> ops;   // what undoes (or redoes) it
    };

    void flip(Step& step);

    Figures figures_;
};

}   // namespace spectra
