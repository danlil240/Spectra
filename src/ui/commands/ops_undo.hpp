#pragma once

// The in-process app's property, structure and sample undo steps as
// operations by node ID, not callbacks that hold pointers to figures, axes
// or series (the window process does the same with agent::WindowUndo).
//
// UndoManager stays the window's undo stack (labels, groups, menus).  An
// edit made with edit() or edit_structure() (ui/commands/doc_edit.hpp)
// comes to edited() as ops by node ID with their inverse; the step holds the
// figure's FigureId and those ops.  Structure ops (Remove, Layout,
// Create/Move) destroy series and axes, so with set_deferred() their flips
// wait for apply_deferred() at the frame end.  Every other action is left
// exactly as it is, without a look at any figure: plugins (also from other
// threads), the theme, the selection, view history, animations and figure
// lifecycle (opening and closing figures).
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

#include <atomic>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "ipc/message.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

class Figure;
struct DocEdit;

class OpsUndo;

// One undo step: what it flips, and the window that flips it.
struct OpsStep
{
    std::weak_ptr<OpsUndo>     owner;
    FigureId                   figure = 0;
    std::vector<ipc::SeriesOp> ops;         // what undoes (or redoes) it
    std::atomic<size_t>        bytes = 0;   // ipc::ops_bytes(ops), for UndoAction::bytes
    StepRevisions              revisions;   // a structure step's
};

class OpsUndo : public std::enable_shared_from_this<OpsUndo>
{
   public:
    // How the window's figures are reached.
    struct Figures
    {
        std::function<std::vector<FigureId>()> ids;      // the window's figures
        std::function<Figure*(FigureId)>       figure;   // nullptr: closed
        // A flip took @p series and @p axes out of figure @p id: drop what
        // points into them (every window's UI: data tips, selection, links,
        // view models, the input handler).  The series by the address they
        // had: keys to drop, never to read (most are destroyed already; a
        // Move makes its series again).  The axes (a Layout's, twins too)
        // are alive while it runs and destroyed after.  May be empty.
        std::function<void(FigureId                       id,
                           std::span<const Series* const> series,
                           std::span<AxesBase* const>     axes)>
            dropped = {};
    };

    // Use through std::make_shared: the steps hold weak pointers to it.
    explicit OpsUndo(Figures figures);

    // UndoManager::set_edit_hook(): makes @p action a step of @p edit's
    // inverse ops on its figure's FigureId.  False when the figure is not
    // one of the window's (edit() then keeps it by pointer).
    bool edited(const DocEdit& edit, UndoAction& action);

    // Makes an OpsUndo for @p figures and sets it as @p mgr's edit hook,
    // which owns it, and deferred() as its wait check (no undo or redo while
    // flips wait).  Returns it (for tests).
    static std::shared_ptr<OpsUndo> install(UndoManager& mgr, Figures figures);

    // The app: a flip with structure ops (they destroy series and axes the
    // UI may point into mid-frame), and every flip after it, waits for
    // apply_deferred(), which the app calls at the frame end after its
    // deferred series removals.  Off (tests, headless): flips apply at once.
    void set_deferred(bool on) { deferring_ = on; }

    // The flips waiting, in order, on the figures as they are now.  True when
    // there were some: the steps hold other samples now (UndoManager::trim()).
    bool apply_deferred();

    // True while flips wait for apply_deferred().
    bool deferred() const { return !waiting_.empty(); }

    // The undo steps of one figure on their way to another window.
    struct FigureSteps
    {
        UndoManager::Taken                    actions;
        std::vector<std::shared_ptr<OpsStep>> waiting;
    };
    // Takes the steps that change only figure @p id out of @p mgr, whose edit
    // hook this is.  Steps that only this window can run (its view history:
    // @p key, the figure, owns them; data tips, the tab's title) are dropped;
    // one that changes other figures too stays here for those.
    // @p comes_back: the figure is closed and may be opened again in this
    // window, so steps that are partly the window's are taken too.
    FigureSteps take_figure(UndoManager&  mgr,
                            FigureId      id,
                            const Figure* key,
                            bool          comes_back = false);
    // Puts them on top of @p mgr, whose edit hook this is.  @p id is the
    // figure's ID now, when that is another one.
    void adopt_figure(UndoManager& mgr, FigureSteps steps, FigureId id = INVALID_FIGURE_ID);

   private:
    using Step = OpsStep;

    void flip_or_wait(const std::shared_ptr<Step>& step);
    void flip(Step& step);

    Figures                            figures_;
    bool                               deferring_ = false;
    std::vector<std::shared_ptr<Step>> waiting_;
};

}   // namespace spectra
