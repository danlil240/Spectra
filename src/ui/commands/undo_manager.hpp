#pragma once

#include <spectra/fwd.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{

struct OpsStep;   // ui/commands/ops_undo.hpp

// A single undoable action with forward (redo) and backward (undo) operations.
struct UndoAction
{
    std::string           description;   // Human-readable description, e.g. "Change line color"
    std::function<void()> undo_fn;       // Restores previous state
    std::function<void()> redo_fn;       // Re-applies the change

    // Opaque owner token (the plugin module that pushed the action); nullptr for
    // host actions.  remove_owned() drops a plugin's actions before it unloads.
    const void* owner = nullptr;

    // Further owners whose callbacks this action reaches (a group combined by
    // end_group() lists every owner of its children here, nested groups
    // included).  remove_owned() matches `owner` and every entry.
    std::vector<const void*> owners{};

    // The callbacks reach the document only through operations by node ID,
    // never through pointers to figures, axes or series: the action stays
    // valid when its figure is built again (a window process).  A group is
    // this when all its actions are.  A window process's push hook leaves
    // such an action alone: its ops are the backend's already.
    bool by_ops = false;

    // The bytes of samples the step holds now (undo and redo swap what it
    // holds).  Called on any thread that pushes, under the manager's lock.
    // Empty: next to none.
    std::function<size_t()> bytes{};

    // OpsUndo's steps this action flips (a group: those of all its actions).
    // They name the figures it changes, so it can follow one to another window.
    std::vector<std::shared_ptr<OpsStep>> op_steps{};

    // The figures it changes, as far as it names them (a group: those of all
    // its actions).  A step of the view history has its figure as `owner`.
    std::vector<FigureId> figures{};

    // Undo closes the figure this action opened, redo opens it again.  In
    // between `closed` holds what `figures` had.
    bool                  opens_figure = false;
    std::vector<FigureId> closed{};

    // Whether removing `token`'s actions must drop this one.
    bool owned_by(const void* token) const;
    // Whether figure @p id is the only one it names.
    bool only_about(FigureId id) const;
};

// @p action as one that changes figure @p id.
UndoAction about_figure(FigureId id, UndoAction action);

// Owner (&UI_STATE_OWNER) of an action that changes no document state (data
// tips, a theme, a tab title): a window process's push hook keeps its
// callbacks instead of making the figures' unsent changes its ops.  Its
// callbacks hold IDs and look them up when they run, doing nothing once the
// object is gone.
inline constexpr char UI_STATE_OWNER = 0;

struct DocEdit;   // ui/commands/doc_edit.hpp

// Manages an undo/redo stack for property changes.
// Thread-safe: push/undo/redo may be called from any thread.
// Capped at MAX_STACK_SIZE entries and, for the samples its steps hold, at a
// memory limit.
class UndoManager
{
   public:
    static constexpr size_t MAX_STACK_SIZE       = 100;
    static constexpr size_t DEFAULT_MEMORY_LIMIT = size_t{512} << 20;

    UndoManager()  = default;
    ~UndoManager() = default;

    UndoManager(const UndoManager&)            = delete;
    UndoManager& operator=(const UndoManager&) = delete;

    // Push a new undoable action. Clears the redo stack.
    // If the stack exceeds MAX_STACK_SIZE, the oldest entry is removed.
    void push(UndoAction action);

    // Convenience: push with captured before/after values.
    // setter is called with `before` on undo and `after` on redo.
    template <typename T>
    void push_value(const std::string&            description,
                    T                             before,
                    T                             after,
                    std::function<void(const T&)> setter)
    {
        UndoAction action;
        action.description = description;
        action.undo_fn     = [setter, before]() { setter(before); };
        action.redo_fn     = [setter, after]() { setter(after); };
        push(std::move(action));
    }

    // Undo the last action. Returns false if nothing to undo, or when the
    // callback of a plugin failed: that step is dropped.
    bool undo();

    // Redo the last undone action. Returns false if nothing to redo, or when
    // the callback of a plugin failed: that step is dropped.
    bool redo();

    // undo() and redo() do nothing (return false) while @p waiting returns
    // true: the in-process app's OpsUndo with structure flips waiting for the
    // frame end (one structure undo or redo per frame, so flips keep the
    // order of the steps).  Pushes are not held back: their steps are ops by
    // node ID relative to the figure as it is, which flip in any order with
    // the ones waiting.  A Layout op is the exception: it lists the whole
    // axes set, so a structure edit with one is refused while its figure's
    // flips wait (OpsUndo, agent::WindowUndo).  Called on the undoing thread,
    // outside the lock.  Empty: never.
    void set_wait_check(std::function<bool()> waiting);
    bool waiting() const;

    // Check if undo/redo are available.
    bool can_undo() const;
    bool can_redo() const;

    // Get description of the next undo/redo action.
    std::string undo_description() const;
    std::string redo_description() const;

    // Calls @p fn with the next action to undo or, with @p redo, to redo; not
    // when there is none.  @p fn must not call the manager.
    void visit_next(bool redo, const std::function<void(const UndoAction&)>& fn) const;

    // Bumped by every change of the stacks (push outside a group, undo,
    // redo, clear, end_group, remove_owned).  Lets a caller tell whether its
    // action is still the newest one with nothing undone / redone since.
    uint64_t revision() const;

    // Rename the newest undo action without counting as a change (the
    // revision stays): for an action that grows in place, such as a run of
    // view changes.  No-op when the stack is empty or a group is open.
    void rename_last(std::string description);

    // Bytes of samples the steps may hold together.  Over it the oldest undo
    // steps are dropped, then the redo steps furthest away; the next undo and
    // the next redo always stay, so the last edit undoes whatever its size.
    void   set_memory_limit(size_t bytes);
    size_t memory_bytes() const;

    // Drops what is over the limit.  push(), undo() and redo() do it; call it
    // when steps changed later (OpsUndo::apply_deferred()).
    void trim();

    // Number of items in undo/redo stacks.
    size_t undo_count() const;
    size_t redo_count() const;

    // Clear all undo/redo history.
    void clear();

    // Remove every undo/redo (and pending group) action owned by `owner`, so no
    // callback into an unloaded plugin stays reachable.  A group combined by
    // end_group() is owned by every owner of its actions: it is dropped whole
    // when any of them is removed (undoing only part of a group is unsafe).
    // Returns the number of top-level actions removed; nullptr removes nothing.
    size_t remove_owned(const void* owner);

    // Remove every undo/redo (and pending group) action @p pred selects.
    // Returns the number of actions removed.
    size_t remove_if(const std::function<bool(const UndoAction&)>& pred);

    // Actions taken out of a manager, oldest first, for another one.
    struct Taken
    {
        std::vector<UndoAction> undo;
        std::vector<UndoAction> redo;
    };
    // Takes every undo and redo action @p pred selects out, in order.
    Taken take_if(const std::function<bool(const UndoAction&)>& pred);
    // Puts them on top of the stacks: they are the next to undo and redo.
    // Neither the push hook runs nor is the redo stack cleared.
    void put(Taken taken);

    // Begin/end a group: multiple pushes between begin_group/end_group
    // are treated as a single undoable action.
    void begin_group(const std::string& description);
    void end_group();
    bool in_group() const;

    // Called with every action push() gets (one in a group too) before it is
    // stored, on the pushing thread, outside the lock; not for an action
    // pushed while an undo or redo runs its callback.  A window process
    // swaps the callbacks for operations there (agent/window_undo.hpp).
    // Empty: none.
    void set_push_hook(std::function<void(UndoAction&)> hook);

    // Makes the undo step of a property edit made with edit()
    // (ui/commands/doc_edit.hpp): sets the action's callbacks to ops by node
    // ID (by_ops) and returns true; false leaves the step to edit() (by
    // pointer: a figure the hook does not know).  The process installs it:
    // OpsUndo in the in-process app, agent::WindowUndo in a window process.
    // Called on the editing (UI) thread, outside the lock.  Empty: none.
    using EditHook = std::function<bool(const DocEdit&, UndoAction&)>;
    void     set_edit_hook(EditHook hook);
    EditHook edit_hook() const;

    // The manager calls on this one go to; this one itself by default.  Plugins keep one
    // handle for as long as they are loaded, while the window it stands for may change
    // (PluginManager::move_to_window()).
    UndoManager& target()
    {
        UndoManager* to = forward_to_.load();
        return to ? *to : *this;
    }
    void set_forward(UndoManager* to) { forward_to_.store(to); }

   private:
    void trim_locked();
    // Runs a step's callback.  A plugin's (@p guard_name not empty) may throw or
    // crash: false then.
    bool run(const std::function<void()>& fn, const std::string& guard_name);

    std::atomic<UndoManager*> forward_to_{nullptr};

    std::function<void(UndoAction&)> push_hook_;
    EditHook                         edit_hook_;
    std::function<bool()>            wait_check_;
    std::atomic<int>                 running_{0};   // undo/redo callbacks running

    mutable std::mutex      mutex_;
    std::vector<UndoAction> undo_stack_;
    std::vector<UndoAction> redo_stack_;
    uint64_t                revision_     = 0;
    size_t                  memory_limit_ = DEFAULT_MEMORY_LIMIT;

    // Group state (depth counter supports nested begin_group/end_group)
    size_t                  group_depth_ = 0;
    std::string             group_description_;
    std::vector<UndoAction> group_actions_;
};

}   // namespace spectra
