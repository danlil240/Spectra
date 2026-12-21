#pragma once

// The in-process app's undo steps as operations by node ID, not callbacks
// (the window process does the same with agent::WindowUndo).
//
// UndoManager stays the window's undo stack (labels, groups, menus).  Every
// action pushed to it goes through pushed() first.  OpsUndo keeps a baseline
// document of each of the window's figures (props and structure, no
// samples): the property changes between it and the figure now are that
// action's (ipc::property_ops()).  Their inverse (ipc::invert_ops() on the
// baseline) replaces the action's callbacks, which then hold only figure IDs
// and ops: they cannot reach a figure, axes or series that is gone, and a
// series made again with the same node ID (cut, then undo) gets the change.
//
// A step holds every document property change since the previous push, also
// those that had no undo step of their own (a slider drag pushes at its end):
// undo goes back to the state of the previous push, as in the window.
//
// Undo and redo are the same flip of a step: the ops that still apply to the
// figure as it is now are applied; their inverse becomes the step.  A step
// whose figure is closed does nothing.
//
// An action keeps its callbacks when:
//  - it belongs to a plugin (an owner that is not one of the window's
//    figures): they may reach the plugin's own state;
//  - it sets UndoAction::keep_callbacks;
//  - no document property changed (its state is not in the document: the
//    theme, the selection, data tips);
//  - a figure's structure changed (axes, series, grid, twins, annotation
//    counts): structure undo stays on its callbacks (series_ops) for now.
// Kept callbacks are wrapped so the baselines follow what they change.
//
// Threads: pushes that change figures, undo and redo come from the UI thread
// that owns the figures; pushed() and the steps run there and read the
// figures without a lock.

#include <spectra/fwd.hpp>

#include <functional>
#include <memory>
#include <unordered_map>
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
    // Takes a baseline of every figure there is (which gives their axes and
    // series node IDs, as doc::capture_document() does).
    explicit OpsUndo(Figures figures);

    // UndoManager::set_push_hook(): makes @p action a step when it changed
    // document properties only (see the top of this file).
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

    // The baseline of every figure of the window from what it is now; those
    // no longer in the window are forgotten.
    void rebaseline_all();

    // @p action keeps its callbacks; each takes the baselines again after
    // it runs.
    void keep(UndoAction& action);

    Figures                                            figures_;
    std::unordered_map<FigureId, std::vector<uint8_t>> baseline_;   // FigureDoc buffers
};

}   // namespace spectra
