#pragma once

// Phase 2a prototype: undo as inverse operations (document_ops.hpp).
//
// A step holds the operations that undo one of the user's own transactions,
// never callbacks, so it cannot reach a deleted object.  Only Origin::User
// transactions of this client become steps.  When a change from anyone else
// (another client, or a script or stream of this one) touched a series after
// a step was made, undoing that step leaves that series alone.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

#include "doc/ops/document_ops.hpp"

namespace spectra::doc::ops
{

class History
{
   public:
    explicit History(size_t max_steps = 100);

    // A User transaction @p done of this client was applied; @p inverse is what
    // apply() returned for it.  Becomes the newest undo step, tagged with
    // done.id; clears the redo steps.  The oldest step goes beyond max_steps.
    void record(const Transaction& done, const Transaction& inverse);

    // Changes by anyone else: undo and redo leave these series alone in the
    // steps made before now.
    void note_other(std::span<const Change> changes);

    // The transaction that undoes the newest step, without the operations on
    // series noted by note_other() since that step was made.  A step left with
    // no operations is dropped and the one before it is tried.  The step leaves
    // the undo stack.  Client, id and base_revision are 0: the caller fills
    // them in, applies it, then calls undone() with the inverse.  nullopt when
    // there is nothing to undo.
    std::optional<Transaction> take_undo();

    // An undo transaction @p undo_id was applied and @p inverse undoes it:
    // that becomes the newest redo step, tagged with @p undo_id.
    void undone(uint64_t undo_id, const Transaction& inverse);

    // As take_undo() / undone(), the other way round: a redo becomes an undo
    // step again, and the redo steps after it stay.
    std::optional<Transaction> take_redo();
    void                       redone(uint64_t redo_id, const Transaction& inverse);

    // The transaction tagged @p txn_id was refused by the server: its step, on
    // either stack, goes.
    void forget(uint64_t txn_id);

    bool        can_undo() const { return !undo_.empty(); }
    bool        can_redo() const { return !redo_.empty(); }
    std::string undo_label() const;   // "" when there is none
    std::string redo_label() const;
    size_t      undo_size() const { return undo_.size(); }
    size_t      redo_size() const { return redo_.size(); }
    void        clear();

   private:
    struct Step
    {
        uint64_t    txn_id = 0;   // the transaction it came from
        uint64_t    stamp  = 0;   // clock_ when it was made
        Transaction ops;          // what undoes (or redoes) it
    };

    std::optional<Transaction> take(std::deque<Step>& from);

    size_t                               max_steps_;
    uint64_t                             clock_ = 0;   // rises with every record and note
    std::deque<Step>                     undo_;        // newest last
    std::deque<Step>                     redo_;        // newest last
    std::unordered_map<NodeId, uint64_t> touched_;     // series -> clock_ of the last other change
};

}   // namespace spectra::doc::ops
