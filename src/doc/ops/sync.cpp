// The server that orders transactions on one document, and the copy a window
// keeps of it (see sync.hpp).

#include <algorithm>
#include <unordered_set>

#include "doc/ops/sync.hpp"

namespace spectra::doc::ops
{

DocumentServer::DocumentServer(Document doc, size_t log_limit)
    : doc_(std::move(doc)), log_limit_(log_limit)
{
}

std::variant<std::monostate, Committed, Rejected> DocumentServer::submit(const Transaction& t)
{
    uint64_t& last = last_id_[t.client];
    if (t.id <= last)
        return std::monostate{};
    last = t.id;

    const auto r = apply(doc_, t);
    if (!r.ok)
        return Rejected{t.client, t.id, r.error};

    ++revision_;
    const Committed c{revision_, t};
    log_.push_back(c);
    while (log_.size() > log_limit_)
        log_.pop_front();
    return c;
}

Resync DocumentServer::resync(uint32_t client, uint64_t since) const
{
    Resync out;
    out.revision = revision_;
    if (const auto it = last_id_.find(client); it != last_id_.end())
        out.last_txn_id = it->second;
    if (since == revision_)
        return out;
    if (since > revision_ || log_.empty() || log_.front().revision > since + 1)
        out.full = doc_;
    else
    {
        for (const auto& c : log_)
            if (c.revision > since)
                out.changes.push_back(c);
    }
    return out;
}

DocumentReplica::DocumentReplica(uint32_t client, Document doc, uint64_t revision)
    : client_(client), view_(std::move(doc)), revision_(revision), ids_(client)
{
}

DocumentReplica::Local DocumentReplica::edit(std::vector<Op> ops, std::string label, Origin origin)
{
    Transaction t{client_, 0, revision_, origin, std::move(label), std::move(ops)};
    return submit(std::move(t), Pending::Kind::Edit);
}

DocumentReplica::Local DocumentReplica::undo()
{
    auto u = history_.take_undo();
    if (!u)
        return Local{std::nullopt, "nothing to undo"};
    u->client        = client_;
    u->base_revision = revision_;
    u->origin        = Origin::User;
    return submit(std::move(*u), Pending::Kind::Undo);
}

DocumentReplica::Local DocumentReplica::redo()
{
    auto u = history_.take_redo();
    if (!u)
        return Local{std::nullopt, "nothing to redo"};
    u->client        = client_;
    u->base_revision = revision_;
    u->origin        = Origin::User;
    return submit(std::move(*u), Pending::Kind::Redo);
}

DocumentReplica::Local DocumentReplica::submit(Transaction t, Pending::Kind kind)
{
    t.id         = next_id_;   // before apply(): the inverse copies the id
    const auto r = apply(view_, t);
    if (!r.ok)
        return Local{std::nullopt, r.error};
    ++next_id_;
    pending_.push_back(Pending{t, r.inverse, true, kind});
    switch (kind)
    {
        case Pending::Kind::Edit:
            if (t.origin == Origin::User)
                history_.record(t, r.inverse);
            else
                history_.note_other(r.changes);
            break;
        case Pending::Kind::Undo:
            history_.undone(t.id, r.inverse);
            break;
        case Pending::Kind::Redo:
            history_.redone(t.id, r.inverse);
            break;
    }
    return Local{std::move(t), ""};
}

void DocumentReplica::rewind()
{
    for (auto it = pending_.rbegin(); it != pending_.rend(); ++it)
    {
        if (!it->applied)
            continue;
        const auto r = apply(view_, it->inverse);
        if (!r.ok)
            needs_resync_ = true;
        it->applied = false;
    }
}

void DocumentReplica::reapply()
{
    for (auto& p : pending_)
    {
        const auto r = apply(view_, p.txn);
        p.applied    = r.ok;
        if (r.ok)
            p.inverse = r.inverse;
    }
}

bool DocumentReplica::receive(const Committed& c)
{
    if (c.revision != revision_ + 1)
        return false;
    rewind();
    const bool own = c.txn.client == client_;
    if (own)
    {
        auto it = std::find_if(pending_.begin(),
                               pending_.end(),
                               [&c](const Pending& p) { return p.txn.id == c.txn.id; });
        if (it != pending_.end())
            pending_.erase(it);
    }
    const auto r = apply(view_, c.txn);
    if (!r.ok)
    {
        needs_resync_ = true;
        reapply();
        return false;
    }
    revision_ = c.revision;
    if (!own || c.txn.origin != Origin::User)
        history_.note_other(r.changes);
    reapply();
    return true;
}

void DocumentReplica::receive(const Rejected& r)
{
    if (r.client != client_)
        return;
    auto it = std::find_if(pending_.begin(),
                           pending_.end(),
                           [&r](const Pending& p) { return p.txn.id == r.id; });
    if (it == pending_.end())
        return;
    rewind();
    pending_.erase(it);
    history_.forget(r.id);
    reapply();
}

std::vector<Transaction> DocumentReplica::receive(const Resync& s)
{
    rewind();

    bool failed = false;
    if (s.full)
    {
        // The series whose ID exists in only one of the two documents, or in
        // both but differently.
        std::unordered_set<NodeId> ours, theirs;
        for (const auto& x : view_.series)
            ours.insert(x.id);
        for (const auto& x : s.full->series)
            theirs.insert(x.id);
        std::vector<Change> changes;
        for (const auto& x : view_.series)
        {
            const auto it = std::find_if(s.full->series.begin(),
                                         s.full->series.end(),
                                         [&x](const SeriesNode& n) { return n.id == x.id; });
            if (!theirs.count(x.id) || it == s.full->series.end() || *it != x)
                changes.push_back(Change{OpKind::MoveSeries, x.id, {}, {}, {}, {}});
        }
        for (const auto& x : s.full->series)
            if (!ours.count(x.id))
                changes.push_back(Change{OpKind::MoveSeries, x.id, {}, {}, {}, {}});
        if (!changes.empty())
            history_.note_other(changes);
        view_ = *s.full;
    }
    else
    {
        for (const auto& c : s.changes)
        {
            if (c.revision <= revision_)
                continue;
            const auto r = apply(view_, c.txn);
            if (!r.ok)
            {
                needs_resync_ = true;
                failed        = true;
                break;
            }
            if (c.txn.client != client_ || c.txn.origin != Origin::User)
                history_.note_other(r.changes);
        }
    }

    revision_ = s.revision;
    if (!failed)
        needs_resync_ = false;

    // The server has answered every id up to its last_txn_id; the ones in
    // s.changes were committed, the rest (without `full`) were rejected.
    std::unordered_set<uint64_t> committed;
    if (!s.full)
    {
        for (const auto& c : s.changes)
            if (c.txn.client == client_)
                committed.insert(c.txn.id);
    }
    for (auto it = pending_.begin(); it != pending_.end();)
    {
        if (it->txn.id > s.last_txn_id)
        {
            ++it;
            continue;
        }
        if (!s.full && !committed.count(it->txn.id))
            history_.forget(it->txn.id);
        it = pending_.erase(it);
    }

    reapply();
    std::vector<Transaction> out;
    out.reserve(pending_.size());
    for (const auto& p : pending_)
        out.push_back(p.txn);
    return out;
}

}   // namespace spectra::doc::ops