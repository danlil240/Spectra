#pragma once

// The in-process app's property undo steps as operations by node ID, not
// callbacks that hold pointers to figures, axes or series (the window
// process does the same with agent::WindowUndo).
//
// UndoManager stays the window's undo stack (labels, groups, menus).  A
// property edit made with edit() (ui/commands/doc_edit.hpp) comes to
// edited() as ops by node ID with their inverse; the step holds the figure's
// FigureId and those ops.  Every other action is left exactly as it is,
// without a look at any figure: plugins (also from other threads), the
// theme, the selection, view history and animations, structure and data
// edits.
//
// Undo and redo are the same flip of a step: the ops that still apply to the
// figure as it is now are applied, and their inverse becomes the step.  The
// step then holds only figure IDs and ops: it cannot reach a figure, axes or
// series that is gone, does nothing once its figure is closed, and a series
// made again with the same node ID (cut, then undo) gets the change.
//
// Threads: edits are made, undone and redone on the UI thread that owns the
// window's figures; the steps read and change the figures there without a
// lock.

#include <spectra/fwd.hpp>

#include <functional>
#include <memory>
#include <vector>

#include "ipc/message.hpp"

namespace spectra
{

class Figure;
class UndoManager;
struct DocEdit;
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

    // UndoManager::set_edit_hook(): makes @p action a step of @p edit's
    // inverse ops on its figure's FigureId.  False when the figure is not
    // one of the window's (edit() then keeps it by pointer).
    bool edited(const DocEdit& edit, UndoAction& action);

    // Makes an OpsUndo for @p figures and sets it as @p mgr's edit hook,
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
