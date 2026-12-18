// Undo and redo steps for a client's own User transactions (see history.hpp).

#include <algorithm>

#include "doc/ops/history.hpp"

namespace spectra::doc::ops
{

History::History(size_t max_steps) : max_steps_(max_steps) {}

void History::record(const Transaction& done, const Transaction& inverse)
{
    ++clock_;
    undo_.push_back(Step{done.id, clock_, inverse});
    redo_.clear();
    while (undo_.size() > max_steps_)
        undo_.pop_front();
}

void History::note_other(std::span<const Change> changes)
{
    ++clock_;
    for (const Change& change : changes)
        touched_[change.series] = clock_;
}

std::optional<Transaction> History::take_undo()
{
    return take(undo_);
}

void History::undone(uint64_t undo_id, const Transaction& inverse)
{
    ++clock_;
    redo_.push_back(Step{undo_id, clock_, inverse});
    while (redo_.size() > max_steps_)
        redo_.pop_front();
}

std::optional<Transaction> History::take_redo()
{
    return take(redo_);
}

void History::redone(uint64_t redo_id, const Transaction& inverse)
{
    ++clock_;
    undo_.push_back(Step{redo_id, clock_, inverse});
    while (undo_.size() > max_steps_)
        undo_.pop_front();
}

void History::forget(uint64_t txn_id)
{
    const auto is_txn = [txn_id](const Step& step) { return step.txn_id == txn_id; };
    std::erase_if(undo_, is_txn);
    std::erase_if(redo_, is_txn);
}

std::string History::undo_label() const
{
    if (undo_.empty())
        return {};
    return undo_.back().ops.label;
}

std::string History::redo_label() const
{
    if (redo_.empty())
        return {};
    return redo_.back().ops.label;
}

void History::clear()
{
    undo_.clear();
    redo_.clear();
    touched_.clear();
}

std::optional<Transaction> History::take(std::deque<Step>& from)
{
    while (!from.empty())
    {
        const Step step = from.back();
        from.pop_back();
        Transaction txn   = step.ops;
        const auto  stale = [&](const Op& op)
        {
            const auto note = touched_.find(op.series);
            return note != touched_.end() && note->second > step.stamp;
        };
        txn.ops.erase(std::remove_if(txn.ops.begin(), txn.ops.end(), stale), txn.ops.end());
        if (txn.ops.empty())
            continue;
        txn.client        = 0;
        txn.id            = 0;
        txn.base_revision = 0;
        return txn;
    }
    return std::nullopt;
}

}   // namespace spectra::doc::ops