#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{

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
    // this when all its actions are.
    bool by_ops = false;

    // The callbacks change only document properties of nodes that exist (no
    // structure, no samples, no state outside the document), on the UI
    // thread: the in-process app may make the action ops by node ID
    // (ui/commands/ops_undo.hpp).  agent::WindowUndo does not read it.
    bool as_ops = false;

    // Whether removing `token`'s actions must drop this one.
    bool owned_by(const void* token) const;

    // An action with as_ops set: push(UndoAction::property_change(...)).
    static UndoAction property_change(std::string           description,
                                      std::function<void()> undo_fn,
                                      std::function<void()> redo_fn,
                                      const void*           owner = nullptr)
    {
        UndoAction action{std::move(description), std::move(undo_fn), std::move(redo_fn), owner};
        action.as_ops = true;
        return action;
    }
};

// Manages an undo/redo stack for property changes.
// Thread-safe: push/undo/redo may be called from any thread.
// Capped at MAX_STACK_SIZE entries to prevent unbounded memory growth.
class UndoManager
{
   public:
    static constexpr size_t MAX_STACK_SIZE = 100;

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

    // Undo the last action. Returns false if nothing to undo.
    bool undo();

    // Redo the last undone action. Returns false if nothing to redo.
    bool redo();

    // Check if undo/redo are available.
    bool can_undo() const;
    bool can_redo() const;

    // Get description of the next undo/redo action.
    std::string undo_description() const;
    std::string redo_description() const;

    // Bumped by every change of the stacks (push outside a group, undo,
    // redo, clear, end_group, remove_owned).  Lets a caller tell whether its
    // action is still the newest one with nothing undone / redone since.
    uint64_t revision() const;

    // Rename the newest undo action without counting as a change (the
    // revision stays): for an action that grows in place, such as a run of
    // view changes.  No-op when the stack is empty or a group is open.
    void rename_last(std::string description);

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

    // Begin/end a group: multiple pushes between begin_group/end_group
    // are treated as a single undoable action.
    void begin_group(const std::string& description);
    void end_group();
    bool in_group() const;

    // Called with every action push() gets (one in a group too) before it is
    // stored, on the pushing thread, outside the lock; not for an action
    // pushed while an undo or redo runs its callback.  A window process
    // swaps the callbacks for operations there (agent/window_undo.hpp), and
    // so does the in-process app (ui/commands/ops_undo.hpp).
    // Empty: none.
    void set_push_hook(std::function<void(UndoAction&)> hook);

   private:
    std::function<void(UndoAction&)> push_hook_;
    std::atomic<int>                 running_{0};   // undo/redo callbacks running

    mutable std::mutex      mutex_;
    std::vector<UndoAction> undo_stack_;
    std::vector<UndoAction> redo_stack_;
    uint64_t                revision_ = 0;

    // Group state (depth counter supports nested begin_group/end_group)
    size_t                  group_depth_ = 0;
    std::string             group_description_;
    std::vector<UndoAction> group_actions_;
};

}   // namespace spectra
