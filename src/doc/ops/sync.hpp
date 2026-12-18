#pragma once

// Phase 2a prototype: a server that orders transactions on one document, and
// the copy a window keeps of it (document_ops.hpp).  No transport: the caller
// carries the values between them, in order on each connection.
//
// - Each transaction carries its client, a rising id and the revision it was
//   made on.  The server answers each one: Committed with the new revision
//   (to every client, its own too), or Rejected with a reason (to its client).
// - A replica applies its own changes at once and keeps them until answered.
//   A change from the server goes underneath them: the replica takes its
//   unanswered changes back, applies the server's, then applies them again.
// - After a reconnect the replica asks for the changes after its revision, or
//   gets the full document when the server's log no longer has them, and sends
//   its unanswered changes again.  The server ignores an id it has seen.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "doc/ops/document_ops.hpp"
#include "doc/ops/history.hpp"

namespace spectra::doc::ops
{

struct Committed
{
    uint64_t    revision = 0;   // the document's revision after it
    Transaction txn;            // as the client sent it
};

struct Rejected
{
    uint32_t    client = 0;
    uint64_t    id     = 0;
    std::string reason;
};

struct Resync
{
    uint64_t revision    = 0;   // the server's revision now
    uint64_t last_txn_id = 0;   // the last transaction id seen from the client
    // The transactions after the client's revision, in order; or, when the log
    // no longer holds them all, `full` instead.
    std::vector<Committed>  changes;
    std::optional<Document> full;
};

class DocumentServer
{
   public:
    explicit DocumentServer(Document doc, size_t log_limit = 1024);

    // Applies @p t when it is valid on the document as it is now (operations
    // name nodes by ID, so base_revision does not decide).  Committed: send it
    // to every client.  Rejected: send it to t.client.  std::monostate when
    // t.id is not above the last id seen from t.client (a resend): nothing to
    // send, the client learns the outcome from resync().
    std::variant<std::monostate, Committed, Rejected> submit(const Transaction& t);

    // What @p client needs after a reconnect, when it has revision @p since.
    // `full` when since is older than the log or newer than the server.
    Resync resync(uint32_t client, uint64_t since) const;

    const Document& document() const { return doc_; }
    uint64_t        revision() const { return revision_; }

   private:
    Document                               doc_;
    uint64_t                               revision_ = 0;
    size_t                                 log_limit_;
    std::deque<Committed>                  log_;       // the newest log_limit_, oldest first
    std::unordered_map<uint32_t, uint64_t> last_id_;   // client -> last id seen
};

class DocumentReplica
{
   public:
    // A replica of client @p client (not 0, which is the server) that starts
    // from the server's @p doc at @p revision.
    DocumentReplica(uint32_t client, Document doc, uint64_t revision);

    struct Local
    {
        std::optional<Transaction> send;    // to the server, when applied
        std::string                error;   // why not, otherwise
    };

    // A change made here: applied to view() at once.  A User change becomes an
    // undo step; any other origin counts as someone else's for undo.
    Local edit(std::vector<Op> ops, std::string label, Origin origin = Origin::User);
    Local undo();
    Local redo();

    // From the server, in revision order.  False, changing nothing, when
    // c.revision is not revision() + 1; also false when it does not apply
    // (then needs_resync()).
    bool receive(const Committed& c);
    void receive(const Rejected& r);
    // After a reconnect: the transactions to send again, in order.
    std::vector<Transaction> receive(const Resync& r);

    // The server's document at revision() with this replica's unanswered
    // changes on top.
    const Document& view() const { return view_; }
    uint64_t        revision() const { return revision_; }
    size_t          pending() const { return pending_.size(); }
    bool            needs_resync() const { return needs_resync_; }
    uint32_t        client() const { return client_; }
    const History&  history() const { return history_; }
    IdSource&       ids() { return ids_; }

   private:
    struct Pending
    {
        Transaction txn;
        Transaction inverse;           // valid when applied
        bool        applied = false;   // false when it no longer applied here
        enum class Kind : uint8_t
        {
            Edit,
            Undo,
            Redo
        } kind = Kind::Edit;
    };

    Local submit(Transaction t, Pending::Kind kind);
    void  rewind();    // takes the applied pending changes back off view_
    void  reapply();   // applies the pending changes again, in order

    uint32_t            client_;
    Document            view_;
    uint64_t            revision_ = 0;
    uint64_t            next_id_  = 1;
    std::deque<Pending> pending_;   // oldest first
    History             history_;
    IdSource            ids_;
    bool                needs_resync_ = false;
};

}   // namespace spectra::doc::ops
