// A window's structure changes as ops by node ID (see window_ops.hpp).

#include "agent/window_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <unordered_set>
#include <utility>

#include "doc/doc_state.hpp"
#include "ipc/figure_ops.hpp"

namespace spectra::agent
{

void WindowOps::removed(uint64_t figure_id, const Series& series, const ipc::FigureDocument* cache)
{
    const uint64_t id = series.node_id();
    if (id == 0)
        return;
    // Only what the backend has (its node ID is in the cache's document) or
    // will have (this window's Create, not answered yet).
    bool known = false;
    for (const auto& [fig, op] : queued_)
        known = known
                || (fig == figure_id && op.kind == ipc::SeriesOp::Kind::Create && op.series == id);
    for (const auto& [request, p] : pending_)
        known = known
                || (p.figure == figure_id
                    && std::find(p.created.begin(), p.created.end(), id) != p.created.end());
    if (!known && cache)
    {
        if (const auto d = doc::decode<doc::fb::FigureDocT>(cache->doc))
            for (const auto& s : d->series)
                known = known || (s && s->id == id);
    }
    if (!known)
        return;
    ipc::SeriesOp op;
    op.kind   = ipc::SeriesOp::Kind::Remove;
    op.series = id;
    queued_.emplace_back(figure_id, std::move(op));
    deleted_.insert(id);
}

uint64_t WindowOps::new_node_id(const Figure& figure)
{
    constexpr uint64_t counter_mask = (uint64_t{1} << doc::NODE_COUNTER_BITS) - 1;
    if (client_ == 0 || (client_ >> (64 - doc::NODE_COUNTER_BITS)) != 0)
        return 0;
    std::unordered_set<uint64_t> taken;
    for (const Series* s : ipc::figure_series(figure))
        if (s)
            taken.insert(s->node_id());
    for (const auto& a : figure.all_axes())
        if (a)
            taken.insert(a->node_id());
    for (const auto& a : figure.axes())
        if (a)
        {
            taken.insert(a->node_id());
            if (const Axes* twin = a->twin())
                taken.insert(twin->node_id());
        }
    const uint64_t prefix = static_cast<uint64_t>(client_) << doc::NODE_COUNTER_BITS;
    for (;;)
    {
        counter_ = (counter_ + 1) & counter_mask;
        if (counter_ == 0)
            continue;
        if (!taken.count(prefix | counter_))
            return prefix | counter_;
    }
}

void WindowOps::added(uint64_t      figure_id,
                      const Figure& figure,
                      Series&       series,
                      bool          moved,
                      size_t        index)
{
    uint64_t id = series.node_id();
    // This step's Remove of the series, not sent yet: it came back (a move
    // or a replacement).
    auto remove = queued_.end();
    if (id != 0)
        remove = std::find_if(queued_.begin(),
                              queued_.end(),
                              [&](const std::pair<uint64_t, ipc::SeriesOp>& q)
                              {
                                  return q.first == figure_id
                                         && q.second.kind == ipc::SeriesOp::Kind::Remove
                                         && q.second.series == id;
                              });
    const bool paired = remove != queued_.end();
    if (id == 0)
    {
        id = new_node_id(figure);
        if (id == 0)
            return;   // no client id: the series stays local
        series.set_node_id(id);
    }
    else if (!paired && !deleted_.count(id))
    {
        return;   // the backend has it already, or never had it
    }

    ipc::SeriesOp op;
    const bool    move = moved && paired;
    if (!(move ? ipc::move_op_for(figure, series, op) : ipc::create_op_for(figure, series, op)))
    {
        // The series stays local; the backend keeps the one this replaces.
        SPECTRA_LOG_WARN("window",
                         "series {} stays local: no op for it (its axes has no node ID, "
                         "or it does not fit in one message)",
                         id);
        if (paired)
        {
            queued_.erase(remove);
            deleted_.erase(id);
        }
        return;
    }
    op.index = static_cast<uint32_t>(index);
    deleted_.erase(id);
    if (move)
        queued_.erase(remove);   // the Move takes its place, at the end
    queued_.emplace_back(figure_id, std::move(op));
}

std::vector<uint8_t> WindowOps::shadow(uint64_t figure_id, const ipc::FigureDocument& cache) const
{
    std::vector<uint8_t> doc = cache.doc;
    // Each request all or none, as the backend applies it, in the order sent
    // (request ids grow).  Of a request sent before the last rebuild only
    // its Set ops: the backend applies them all the same, and the caller
    // puts them back on the rebuilt figure; its structure changes are gone
    // from the figure until the answer builds it again.
    std::vector<std::pair<ipc::RequestId, const Pending*>> mine;
    for (const auto& [request, p] : pending_)
        if (p.figure == figure_id)
            mine.emplace_back(request, &p);
    std::sort(mine.begin(),
              mine.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<uint8_t>       next;
    std::vector<ipc::SeriesOp> sets;
    for (const auto& [request, p] : mine)
    {
        next = doc;
        bool ok;
        if (p->stale)
        {
            sets.clear();
            for (const auto& op : p->ops)
                if (op.kind == ipc::SeriesOp::Kind::Set)
                    sets.push_back(op);
            ok = !sets.empty() && ipc::apply_ops(next, nullptr, sets);
        }
        else
            ok = ipc::apply_ops(next, nullptr, p->ops);
        if (ok)
            doc.swap(next);
    }
    std::vector<ipc::SeriesOp> queued;
    for (const auto& [fig, op] : queued_)
        if (fig == figure_id)
            queued.push_back(op);
    if (!queued.empty())
    {
        next = doc;
        if (ipc::apply_ops(next, nullptr, queued))
            doc.swap(next);
    }
    return doc;
}

size_t WindowOps::bridge(uint64_t figure_id, const Figure& figure, const ipc::FigureDocument& cache)
{
    if (local_figures_.count(figure_id))
        return 0;
    // Most passes have nothing of this window's in flight: the cache is the
    // shadow, no copy needed.
    bool ours = false;
    for (const auto& [fig, op] : queued_)
        ours = ours || fig == figure_id;
    for (const auto& [request, p] : pending_)
        ours = ours || p.figure == figure_id;
    std::vector<ipc::SeriesOp> ops;
    const bool                 ok = ours ? ipc::property_ops(figure, shadow(figure_id, cache), ops)
                                         : ipc::property_ops(figure, cache.doc, ops);
    if (!ok)
        return 0;
    for (auto& op : ops)
        queued_.emplace_back(figure_id, std::move(op));
    return ops.size();
}

std::vector<ipc::ReqApplyOpsPayload> WindowOps::take()
{
    std::vector<ipc::ReqApplyOpsPayload> out;
    for (const auto& [fig, op] : queued_)
    {
        // One payload per figure, in the order the figures were first named.
        auto it =
            std::find_if(out.begin(),
                         out.end(),
                         [fig](const ipc::ReqApplyOpsPayload& p) { return p.figure_id == fig; });
        if (it == out.end())
        {
            out.push_back(ipc::ReqApplyOpsPayload{fig, {}});
            it = std::prev(out.end());
        }
        it->ops.push_back(op);
    }
    queued_.clear();
    return out;
}

void WindowOps::sent(ipc::RequestId request, const ipc::ReqApplyOpsPayload& payload)
{
    Pending p;
    p.figure = payload.figure_id;
    for (const auto& op : payload.ops)
        if (op.kind == ipc::SeriesOp::Kind::Remove)
            p.removed.push_back(op.series);
        else if (op.kind == ipc::SeriesOp::Kind::Create)
            p.created.push_back(op.series);
    p.ops             = payload.ops;
    pending_[request] = std::move(p);
}

bool WindowOps::receive(const ipc::StateOpsPayload& p,
                        ipc::WindowId               self,
                        ipc::FigureDocument*        cache)
{
    // Property sets never build the figure again: the caller applies them in
    // place (from the shadow before to the shadow after).
    const bool structure =
        std::any_of(p.ops.begin(),
                    p.ops.end(),
                    [](const ipc::SeriesOp& op) { return op.kind != ipc::SeriesOp::Kind::Set; });
    bool rebuild = false;
    if (p.window_id == self)
    {
        const auto it = pending_.find(p.request_id);
        if (it != pending_.end())
        {
            rebuild = structure && it->second.stale;
            pending_.erase(it);
        }
        else
        {
            // An own request not known here: the figures may differ.
            rebuild = structure;
        }
    }
    else
    {
        rebuild = structure;
    }
    if (cache)
    {
        std::string err;
        if (!ipc::apply_ops(*cache, p.ops, &err))
        {
            SPECTRA_LOG_WARN("window", "figure {}: the ops did not apply: {}", p.figure_id, err);
            rebuild = true;
        }
    }
    // The backend has these series again.
    for (const auto& op : p.ops)
        if (op.kind == ipc::SeriesOp::Kind::Create)
            deleted_.erase(op.series);
    return rebuild;
}

void WindowOps::rebuilt()
{
    for (auto& [request, p] : pending_)
        p.stale = true;
}

bool WindowOps::refused(ipc::RequestId request, uint32_t code)
{
    const auto it = pending_.find(request);
    if (it == pending_.end())
        return false;
    // The series it removed are no longer this window's to create again.
    for (const uint64_t id : it->second.removed)
        deleted_.erase(id);
    bool rebuild = true;
    if (code == 403)
    {
        // Its property edits stay here, as before windows sent them.
        local_figures_.insert(it->second.figure);
        rebuild = std::any_of(it->second.ops.begin(),
                              it->second.ops.end(),
                              [](const ipc::SeriesOp& op)
                              { return op.kind != ipc::SeriesOp::Kind::Set; });
    }
    pending_.erase(it);
    return rebuild;
}

}   // namespace spectra::agent