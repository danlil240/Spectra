#include "undo_manager.hpp"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <span>
#include <spectra/logger.hpp>

#include "core/plugin_guard.hpp"

namespace spectra
{

namespace
{

size_t bytes_of(const UndoAction& a)
{
    return a.bytes ? a.bytes() : 0;
}

size_t bytes_of(std::span<const UndoAction> actions)
{
    size_t n = 0;
    for (const UndoAction& a : actions)
        n += bytes_of(a);
    return n;
}

// Whether the callbacks of the step reach a plugin's code.
bool reaches_plugin(const UndoAction& a)
{
    const auto plugin = [](const void* owner) { return owner && owner != &UI_STATE_OWNER; };
    return plugin(a.owner) || std::ranges::any_of(a.owners, plugin);
}

}   // namespace

bool UndoAction::owned_by(const void* token) const
{
    if (!token)
        return false;
    return owner == token || std::ranges::find(owners, token) != owners.end();
}

bool UndoAction::only_about(FigureId id) const
{
    return !figures.empty()
           && std::ranges::all_of(figures, [id](FigureId figure) { return figure == id; });
}

UndoAction about_figure(FigureId id, UndoAction action)
{
    if (id != INVALID_FIGURE_ID)
        action.figures.push_back(id);
    return action;
}

// ─── Push ────────────────────────────────────────────────────────────────────

void UndoManager::set_push_hook(std::function<void(UndoAction&)> hook)
{
    std::lock_guard lock(mutex_);
    push_hook_ = std::move(hook);
}

void UndoManager::set_edit_hook(EditHook hook)
{
    std::lock_guard lock(mutex_);
    edit_hook_ = std::move(hook);
}

UndoManager::EditHook UndoManager::edit_hook() const
{
    std::lock_guard lock(mutex_);
    return edit_hook_;
}

void UndoManager::push(UndoAction action)
{
    std::function<void(UndoAction&)> hook;
    {
        std::lock_guard lock(mutex_);
        hook = push_hook_;
    }
    if (hook && running_.load() == 0)
        hook(action);

    std::lock_guard lock(mutex_);

    if (group_depth_ > 0)
    {
        group_actions_.push_back(std::move(action));
        return;
    }

    // Clear redo stack on new action
    redo_stack_.clear();
    ++revision_;

    undo_stack_.push_back(std::move(action));

    // Enforce max stack size
    if (undo_stack_.size() > MAX_STACK_SIZE)
    {
        undo_stack_.erase(undo_stack_.begin());
    }
    trim_locked();
}

// ─── Memory ──────────────────────────────────────────────────────────────────

void UndoManager::set_memory_limit(size_t bytes)
{
    std::lock_guard lock(mutex_);
    memory_limit_ = bytes;
    trim_locked();
}

size_t UndoManager::memory_bytes() const
{
    std::lock_guard lock(mutex_);
    return bytes_of(undo_stack_) + bytes_of(redo_stack_);
}

void UndoManager::trim()
{
    std::lock_guard lock(mutex_);
    trim_locked();
}

void UndoManager::trim_locked()
{
    size_t total = bytes_of(undo_stack_) + bytes_of(redo_stack_);
    size_t steps = 0;
    for (auto* stack : {&undo_stack_, &redo_stack_})
    {
        // The next to undo or redo is at the back.
        size_t drop = 0;
        while (total > memory_limit_ && drop + 1 < stack->size())
            total -= bytes_of((*stack)[drop++]);
        stack->erase(stack->begin(), stack->begin() + static_cast<std::ptrdiff_t>(drop));
        steps += drop;
    }
    if (steps)
        SPECTRA_LOG_DEBUG("undo", "{} old step(s) dropped: over the memory limit", steps);
}

// ─── Undo / Redo ─────────────────────────────────────────────────────────────

void UndoManager::set_wait_check(std::function<bool()> waiting)
{
    std::lock_guard lock(mutex_);
    wait_check_ = std::move(waiting);
}

bool UndoManager::waiting() const
{
    std::function<bool()> check;
    {
        std::lock_guard lock(mutex_);
        check = wait_check_;
    }
    return check && check();
}

bool UndoManager::run(const std::function<void()>& fn, const std::string& guard_name)
{
    if (!fn)
        return true;
    ++running_;
    bool ok = true;
    if (guard_name.empty())
        fn();
    else
        ok =
            plugin_guard_invoke(guard_name.c_str(), [&fn]() { fn(); }) == PluginCallResult::Success;
    --running_;
    return ok;
}

bool UndoManager::undo()
{
    if (waiting())
        return false;
    std::function<void()> fn;
    std::string           guard_name;
    uint64_t              revision = 0;
    {
        std::lock_guard lock(mutex_);
        if (undo_stack_.empty())
            return false;

        auto action = std::move(undo_stack_.back());
        undo_stack_.pop_back();
        SPECTRA_LOG_TRACE("undo", "Undo: {}", action.description);
        revision = ++revision_;
        fn       = action.undo_fn;
        if (reaches_plugin(action))
            guard_name = action.description.empty() ? "undo step" : action.description;
        // It has no figure to go with until redo: closing its own must not take
        // the way back.
        if (action.opens_figure)
            action.closed = std::exchange(action.figures, {});
        redo_stack_.push_back(std::move(action));
    }
    // Execute outside lock
    const bool ok = run(fn, guard_name);
    if (!ok)
    {
        std::lock_guard lock(mutex_);
        if (revision_ == revision && !redo_stack_.empty())
            redo_stack_.pop_back();
    }
    trim();
    return ok;
}

bool UndoManager::redo()
{
    if (waiting())
        return false;
    std::function<void()> fn;
    std::string           guard_name;
    uint64_t              revision = 0;
    {
        std::lock_guard lock(mutex_);
        if (redo_stack_.empty())
            return false;

        auto action = std::move(redo_stack_.back());
        redo_stack_.pop_back();
        SPECTRA_LOG_TRACE("undo", "Redo: {}", action.description);
        revision = ++revision_;
        fn       = action.redo_fn;
        if (reaches_plugin(action))
            guard_name = action.description.empty() ? "undo step" : action.description;
        if (action.opens_figure)
            action.figures = std::exchange(action.closed, {});
        undo_stack_.push_back(std::move(action));
    }
    // Execute outside lock
    const bool ok = run(fn, guard_name);
    if (!ok)
    {
        std::lock_guard lock(mutex_);
        if (revision_ == revision && !undo_stack_.empty())
            undo_stack_.pop_back();
    }
    trim();
    return ok;
}

// ─── Queries ─────────────────────────────────────────────────────────────────

bool UndoManager::can_undo() const
{
    std::lock_guard lock(mutex_);
    return !undo_stack_.empty();
}

bool UndoManager::can_redo() const
{
    std::lock_guard lock(mutex_);
    return !redo_stack_.empty();
}

std::string UndoManager::undo_description() const
{
    std::lock_guard lock(mutex_);
    return undo_stack_.empty() ? "" : undo_stack_.back().description;
}

std::string UndoManager::redo_description() const
{
    std::lock_guard lock(mutex_);
    return redo_stack_.empty() ? "" : redo_stack_.back().description;
}

void UndoManager::visit_next(bool redo, const std::function<void(const UndoAction&)>& fn) const
{
    std::lock_guard lock(mutex_);
    const auto&     stack = redo ? redo_stack_ : undo_stack_;
    if (!stack.empty())
        fn(stack.back());
}

void UndoManager::rename_last(std::string description)
{
    std::lock_guard lock(mutex_);
    if (group_depth_ == 0 && !undo_stack_.empty())
        undo_stack_.back().description = std::move(description);
}

uint64_t UndoManager::revision() const
{
    std::lock_guard lock(mutex_);
    return revision_;
}

size_t UndoManager::undo_count() const
{
    std::lock_guard lock(mutex_);
    return undo_stack_.size();
}

size_t UndoManager::redo_count() const
{
    std::lock_guard lock(mutex_);
    return redo_stack_.size();
}

void UndoManager::clear()
{
    std::lock_guard lock(mutex_);
    undo_stack_.clear();
    redo_stack_.clear();
    ++revision_;
    group_depth_ = 0;
    group_actions_.clear();
}

// ─── Grouping ────────────────────────────────────────────────────────────────

void UndoManager::begin_group(const std::string& description)
{
    std::lock_guard lock(mutex_);
    if (group_depth_ == 0)
    {
        group_description_ = description;
        group_actions_.clear();
    }
    ++group_depth_;
}

void UndoManager::end_group()
{
    std::lock_guard lock(mutex_);
    if (group_depth_ == 0)
        return;
    --group_depth_;
    if (group_depth_ > 0)
        return;

    if (group_actions_.empty())
        return;

    // Combine all group actions into a single UndoAction
    auto        actions = std::move(group_actions_);
    std::string desc    = std::move(group_description_);

    UndoAction combined;
    combined.description = desc;
    combined.by_ops = std::ranges::all_of(actions, [](const UndoAction& a) { return a.by_ops; });
    // The combined callbacks reach every child, so the group belongs to every
    // child's owner(s), including those of a nested combined group.
    auto add_owner = [&combined](const void* token)
    {
        if (!token || combined.owned_by(token))
            return;
        if (!combined.owner)
            combined.owner = token;
        else
            combined.owners.push_back(token);
    };
    for (const auto& a : actions)
    {
        add_owner(a.owner);
        for (const void* token : a.owners)
            add_owner(token);
    }
    for (const auto& a : actions)
    {
        combined.op_steps.insert(combined.op_steps.end(), a.op_steps.begin(), a.op_steps.end());
        combined.figures.insert(combined.figures.end(), a.figures.begin(), a.figures.end());
        combined.opens_figure = combined.opens_figure || a.opens_figure;
    }
    if (std::ranges::any_of(actions, [](const UndoAction& a) { return bool(a.bytes); }))
        combined.bytes = [actions] { return bytes_of(actions); };
    combined.undo_fn = [actions]()
    {
        // Undo in reverse order
        for (const auto& action : std::ranges::reverse_view(actions))
        {
            if (action.undo_fn)
                action.undo_fn();
        }
    };
    combined.redo_fn = [actions]()
    {
        // Redo in forward order
        for (const auto& a : actions)
        {
            if (a.redo_fn)
                a.redo_fn();
        }
    };

    // Clear redo stack on new action
    redo_stack_.clear();
    ++revision_;
    undo_stack_.push_back(std::move(combined));

    if (undo_stack_.size() > MAX_STACK_SIZE)
    {
        undo_stack_.erase(undo_stack_.begin());
    }
    trim_locked();
}

size_t UndoManager::remove_owned(const void* owner)
{
    if (!owner)
        return 0;
    std::lock_guard lock(mutex_);
    size_t          removed = 0;
    for (auto* stack : {&undo_stack_, &redo_stack_, &group_actions_})
        removed +=
            std::erase_if(*stack, [owner](const UndoAction& a) { return a.owned_by(owner); });
    if (removed)
        ++revision_;
    return removed;
}

size_t UndoManager::remove_if(const std::function<bool(const UndoAction&)>& pred)
{
    if (!pred)
        return 0;
    std::lock_guard lock(mutex_);
    size_t          removed = 0;
    for (auto* stack : {&undo_stack_, &redo_stack_, &group_actions_})
        removed += std::erase_if(*stack, pred);
    if (removed)
        ++revision_;
    return removed;
}

UndoManager::Taken UndoManager::take_if(const std::function<bool(const UndoAction&)>& pred)
{
    Taken taken;
    if (!pred)
        return taken;
    std::lock_guard lock(mutex_);
    const auto      take = [&pred](std::vector<UndoAction>& from, std::vector<UndoAction>& to)
    {
        std::vector<UndoAction> kept;
        for (auto& action : from)
            (pred(action) ? to : kept).push_back(std::move(action));
        from = std::move(kept);
    };
    take(undo_stack_, taken.undo);
    take(redo_stack_, taken.redo);
    if (!taken.undo.empty() || !taken.redo.empty())
        ++revision_;
    return taken;
}

void UndoManager::put(Taken taken)
{
    if (taken.undo.empty() && taken.redo.empty())
        return;
    std::lock_guard lock(mutex_);
    const auto      add = [](std::vector<UndoAction>& to, std::vector<UndoAction>& from)
    {
        std::ranges::move(from, std::back_inserter(to));
        if (to.size() > MAX_STACK_SIZE)
            to.erase(to.begin(), to.end() - static_cast<std::ptrdiff_t>(MAX_STACK_SIZE));
    };
    add(undo_stack_, taken.undo);
    add(redo_stack_, taken.redo);
    ++revision_;
    trim_locked();
}

bool UndoManager::in_group() const
{
    std::lock_guard lock(mutex_);
    return group_depth_ > 0;
}

}   // namespace spectra
