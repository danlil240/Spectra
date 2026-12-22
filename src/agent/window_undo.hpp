#pragma once

// A window's undo steps as operations by node ID, not callbacks.
//
// UndoManager stays the window's undo stack (labels, groups, menus).  Every
// action pushed to it goes through pushed() first: the window's figures are
// bridged (WindowOps::bridge()), and the ops queued since the last step are
// that action's.  Their inverse (ipc::invert_ops() on the document before
// them) replaces the action's callbacks, which then hold only figure IDs and
// ops: they cannot reach a figure, axes or series that is gone, so the step
// stays when its figure is built again from the backend's state.
//
// Undo and redo are the same flip of a step: the ops it holds, without what
// someone else changed since the step was last flipped or made
// (ipc::OpsTouches), and without those that no longer apply, go to the
// backend; their inverse becomes the step.  They apply to the built figure
// where it is, as another window's do (agent/window_replica.hpp): property
// changes in place at once; structure ops, which destroy series and axes,
// at apply_deferred() (the top of the window's next pass), since undo runs
// mid-frame (a menu, a shortcut) while the UI may hold pointers into them.
// Until then that figure's later flips wait too, and no bridge reaches it
// (it would take the ops back).  Only a figure that does not take them is
// built again.
//
// An action stays as it is (callbacks) when no ops were queued for it (its
// state is not in the document: a 3D view, the UI) or it belongs to a plugin.
//
// A property edit made with edit() (ui/commands/doc_edit.hpp) does not wait
// for the bridge: edited() queues its ops at once and makes the step of
// their inverse on what the figure showed before the edit (a gesture's
// values may have reached the backend already), and pushed() then leaves
// the action alone (by_ops is set).  What changed outside the edit (a drag
// without a step, auto-zoom) stays the bridge's.  queue() marks every op
// queued before it, of any figure, not only the edited one: an op a
// structure change queued without a push of its own, in the same pass
// before the edit, then is in no step (structure changes push at once, so
// there is none).

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "agent/window_replica.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"
#include "ipc/ops_touches.hpp"

namespace spectra
{
class Figure;
struct DocEdit;
struct UndoAction;
}   // namespace spectra

namespace spectra::agent
{

class WindowOps;

class WindowUndo : public std::enable_shared_from_this<WindowUndo>
{
   public:
    // How the window's figures are reached, by IPC figure id.
    struct Figures
    {
        std::function<std::vector<uint64_t>()>              ids;      // the built figures
        std::function<Figure*(uint64_t)>                    figure;   // nullptr: not built
        std::function<const ipc::FigureDocument*(uint64_t)> cache;    // the backend's state
    };

    // Use through std::make_shared: the steps hold weak pointers to it.
    WindowUndo(WindowOps& ops, Figures figures);

    // UndoManager::set_push_hook(): makes @p action a step when ops were
    // queued for it (see the top of this file).
    void pushed(UndoAction& action);

    // UndoManager::set_edit_hook(): queues @p edit's ops for the backend and
    // makes @p action the step of their inverse (see the top of this file).
    // False when the figure is not a built one of this window's, or the
    // backend takes no requests for it (edit() then keeps the step by
    // pointer, and the figure's edits stay in this window).  A structure
    // edit of a built figure is never left to a step by pointer: when its
    // ops cannot be found it sets edit.refused (no step).  A dropped edit
    // (edit.dropped) marks the ops queued for it.
    bool edited(const DocEdit& edit, UndoAction& action);

    // A STATE_OPS: ops from another window are noted, so undo leaves what
    // they changed alone.
    void received(const ipc::StateOpsPayload& p, ipc::WindowId self);

    // Hear what a flip's ops took out of a built figure
    // (agent/window_replica.hpp).
    void set_hooks(StructureHooks hooks) { hooks_ = std::move(hooks); }

    // The structure ops of the flips since the last call, applied to their
    // built figures: call it where nothing in the UI points into a figure
    // (between frames), before the bridge.  A figure that does not take them
    // goes to take_rebuild().
    void apply_deferred();

    // True while figure @p figure_id has flips waiting for apply_deferred().
    bool deferred(uint64_t figure_id) const;

    // The figures (IPC ids) a flip could not change in place: they must be
    // built again from the cache (once; the list empties).
    std::vector<uint64_t> take_rebuild();

    // Figure @p figure_id is gone from this window.
    void forget(uint64_t figure_id);

   private:
    struct Step
    {
        uint64_t                   figure = 0;
        uint64_t                   stamp  = 0;   // touches_ when made or last flipped
        std::vector<ipc::SeriesOp> ops;          // what undoes (or redoes) it
        std::atomic<size_t>        bytes = 0;    // ipc::ops_bytes(ops), for UndoAction::bytes
    };

    // A figure's flips waiting for apply_deferred().
    struct Deferred
    {
        uint64_t                   figure = 0;
        std::vector<uint8_t>       before;   // the shadow the figure shows
        std::vector<ipc::SeriesOp> ops;      // the flips' ops, in order
        std::vector<uint8_t>       after;    // the shadow after the last flip
    };

    // edited() for an edit_structure(): the ops its series_ops host queued
    // and those still to queue (ipc::structure_ops() against the shadow, or,
    // while flips wait, against what the figure showed before the edit; the
    // edit's ops then join the flips' waiting).
    bool structure_edited(uint64_t                   id,
                          const ipc::FigureDocument& cache,
                          const DocEdit&             edit,
                          UndoAction&                action);
    void flip(Step& step);
    void rebuild(uint64_t figure_id);

    WindowOps&            ops_;
    Figures               figures_;
    StructureHooks        hooks_;
    ipc::OpsTouches       touches_;
    std::vector<Deferred> deferred_;
    std::vector<uint64_t> rebuild_;
};

}   // namespace spectra::agent
