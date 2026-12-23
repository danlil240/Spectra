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

void WindowOps::added(uint64_t                   figure_id,
                      Figure&                    figure,
                      Series&                    series,
                      bool                       moved,
                      size_t                     index,
                      const ipc::FigureDocument* cache)
{
    // The series' axes may be new (a move into a new subplot): its layout
    // goes first.
    if (cache && !local_figures_.count(figure_id))
        layout(figure_id, figure, shadow(figure_id, *cache), &series);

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
    const bool paired       = remove != queued_.end();
    const auto erase_remove = [&]
    {
        // A marked op taken out: the mark stays after the same ops.
        if (static_cast<size_t>(remove - queued_.begin()) < marked_)
            --marked_;
        queued_.erase(remove);
    };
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
            erase_remove();
            deleted_.erase(id);
        }
        return;
    }
    op.index = static_cast<uint32_t>(index);
    deleted_.erase(id);
    if (move)
        erase_remove();   // the Move takes its place, at the end
    queued_.emplace_back(figure_id, std::move(op));
}

std::vector<uint8_t> WindowOps::shadow(uint64_t figure_id, const ipc::FigureDocument& cache) const
{
    return shadow_document(figure_id, cache, false, false).doc;
}

std::vector<ipc::SeriesOp> WindowOps::unmarked(uint64_t figure_id) const
{
    std::vector<ipc::SeriesOp> out;
    for (size_t i = marked_; i < queued_.size(); ++i)
        if (queued_[i].first == figure_id)
            out.push_back(queued_[i].second);
    return out;
}

void WindowOps::queue(uint64_t figure_id, std::span<const ipc::SeriesOp> ops, bool marks)
{
    for (const auto& op : ops)
        queued_.emplace_back(figure_id, op);
    if (marks)
        mark();
}

ipc::FigureDocument WindowOps::shadow_document(uint64_t                   figure_id,
                                               const ipc::FigureDocument& cache,
                                               bool                       samples,
                                               bool                       marked_only) const
{
    ipc::FigureDocument out;
    out.doc = cache.doc;
    if (samples)
        out.samples = cache.samples;
    // @p ops all or none.
    std::vector<uint8_t>            next;
    std::vector<ipc::FigureSamples> next_samples;
    const auto                      apply = [&](std::span<const ipc::SeriesOp> ops)
    {
        next = out.doc;
        if (samples)
            next_samples = out.samples;
        if (!ipc::apply_ops(next, samples ? &next_samples : nullptr, ops))
            return;
        out.doc.swap(next);
        if (samples)
            out.samples.swap(next_samples);
    };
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
    std::vector<ipc::SeriesOp> sets;
    for (const auto& [request, p] : mine)
    {
        if (p->stale)
        {
            sets.clear();
            for (const auto& op : p->ops)
                if (op.kind == ipc::SeriesOp::Kind::Set)
                    sets.push_back(op);
            if (!sets.empty())
                apply(sets);
        }
        else
            apply(p->ops);
    }
    std::vector<ipc::SeriesOp> queued;
    const size_t               end = marked_only ? marked_ : queued_.size();
    for (size_t i = 0; i < end; ++i)
        if (queued_[i].first == figure_id)
            queued.push_back(queued_[i].second);
    if (!queued.empty())
        apply(queued);
    return out;
}

size_t WindowOps::layout(uint64_t                 figure_id,
                         Figure&                  figure,
                         std::span<const uint8_t> base,
                         const Series*            adding)
{
    if (local_figures_.count(figure_id))
        return 0;
    for (const auto& a : figure.all_axes())
        if (a)
            return 0;   // 3D axes: the layout stays local

    // The figure's 2D axes; the ones made here get node IDs of this window's.
    std::vector<Axes*> axes;
    for (const auto& a : figure.axes())
        if (a)
        {
            axes.push_back(a.get());
            if (Axes* twin = a->twin())
                axes.push_back(twin);
        }
    for (Axes* a : axes)
        if (a->node_id() == 0)
        {
            const uint64_t id = new_node_id(figure);
            if (id == 0)
                return 0;
            a->set_node_id(id);
        }

    ipc::SeriesOp op;
    if (!ipc::layout_op(figure, base, op))
        return 0;   // the same layout
    const auto before = doc::decode<doc::fb::FigureDocT>(base);
    if (!before)
        return 0;

    std::unordered_set<uint64_t> now;   // the figure's axes
    for (const Axes* a : axes)
        now.insert(a->node_id());
    std::unordered_set<uint64_t> known;   // base's axes
    for (const auto& e : before->axes)
        if (e)
            known.insert(e->id);
    // Series this step took out, not put back yet: added() pairs them.
    std::unordered_set<uint64_t> waiting;
    for (const auto& [fig, q] : queued_)
        if (fig == figure_id && q.kind == ipc::SeriesOp::Kind::Remove)
            waiting.insert(q.series);

    // Series on axes the layout drops leave first; the others stay.
    size_t                       n = 0;
    std::unordered_set<uint64_t> kept, dropped;
    for (const auto& s : before->series)
    {
        if (!s || s->id == 0)
            continue;
        const bool on_kept = s->axes < before->axes.size() && before->axes[s->axes]
                             && now.count(before->axes[s->axes]->id);
        if (on_kept)
        {
            kept.insert(s->id);
            continue;
        }
        ipc::SeriesOp remove;
        remove.kind   = ipc::SeriesOp::Kind::Remove;
        remove.series = s->id;
        queued_.emplace_back(figure_id, std::move(remove));
        deleted_.insert(s->id);   // an undo puts it back with a Create
        dropped.insert(s->id);
        ++n;
    }
    queued_.emplace_back(figure_id, std::move(op));
    ++n;

    // Then the series of new axes, and dropped ones the figure shows on an
    // axes it keeps: moved there when the backend has them, else created.
    for (Axes* a : axes)
    {
        const bool fresh = !known.count(a->node_id());
        size_t     index = 0;
        for (auto& s : a->series_mut())
        {
            const size_t at = index++;
            if (!s || s.get() == adding)
                continue;
            uint64_t      id = s->node_id();
            ipc::SeriesOp put;
            if (id != 0 && kept.count(id))
            {
                if (!fresh || !ipc::move_op_for(figure, *s, put))
                    continue;   // the series ops' business
            }
            else
            {
                if (id != 0 && waiting.count(id))
                    continue;   // its added() comes
                if (!fresh && !dropped.count(id))
                    continue;   // only this window has it
                if (id == 0)
                {
                    id = new_node_id(figure);
                    if (id == 0)
                        continue;
                    s->set_node_id(id);
                }
                if (!ipc::create_op_for(figure, *s, put))
                {
                    SPECTRA_LOG_WARN("window",
                                     "series {} stays local: it does not fit in one message",
                                     id);
                    continue;
                }
                deleted_.erase(id);
            }
            put.index = static_cast<uint32_t>(at);
            queued_.emplace_back(figure_id, std::move(put));
            ++n;
        }
    }
    return n;
}

size_t WindowOps::bridge(uint64_t figure_id, Figure& figure, const ipc::FigureDocument& cache)
{
    if (local_figures_.count(figure_id))
        return 0;
    // Most passes have nothing of this window's in flight: the cache is the
    // shadow, no copy needed.
    auto ours = [&]
    {
        for (const auto& [fig, op] : queued_)
            if (fig == figure_id)
                return true;
        for (const auto& [request, p] : pending_)
            if (p.figure == figure_id)
                return true;
        return false;
    };
    const size_t               laid = ours() ? layout(figure_id, figure, shadow(figure_id, cache))
                                             : layout(figure_id, figure, cache.doc);
    std::vector<ipc::SeriesOp> ops;
    const bool ok = ours() ? ipc::property_ops(figure, shadow(figure_id, cache), ops)
                           : ipc::property_ops(figure, cache.doc, ops);
    if (!ok)
        return laid;
    for (auto& op : ops)
        queued_.emplace_back(figure_id, std::move(op));
    return laid + ops.size();
}

std::vector<ipc::ReqApplyOpsPayload> WindowOps::take()
{
    std::vector<ipc::ReqApplyOpsPayload> out;
    // The backend may refuse an op that names the points it overwrites.
    const auto alone = [](const ipc::SeriesOp& op) { return !op.was.empty(); };
    for (const auto& [fig, op] : queued_)
    {
        // One payload per figure, in the order the figures were first named;
        // an op that goes alone splits its figure's.
        const auto last =
            std::find_if(out.rbegin(),
                         out.rend(),
                         [fig](const ipc::ReqApplyOpsPayload& p) { return p.figure_id == fig; });
        if (last != out.rend() && !alone(op) && !alone(last->ops.back()))
            last->ops.push_back(op);
        else
            out.push_back(ipc::ReqApplyOpsPayload{fig, {op}});
    }
    queued_.clear();
    marked_ = 0;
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

WindowOps::Received WindowOps::receive(const ipc::StateOpsPayload& p,
                                       ipc::WindowId               self,
                                       ipc::FigureDocument*        cache)
{
    // Property sets apply in place (from the shadow before to the shadow
    // after); structure ops the built figure does not show yet apply to it
    // as they are.
    const bool structure =
        std::any_of(p.ops.begin(),
                    p.ops.end(),
                    [](const ipc::SeriesOp& op) { return op.kind != ipc::SeriesOp::Kind::Set; });
    bool live = false;
    if (p.window_id == self)
    {
        const auto it = pending_.find(p.request_id);
        if (it != pending_.end())
        {
            live = structure && it->second.stale;
            pending_.erase(it);
        }
        else
        {
            // An own request not known here: the figure may not show it
            // (an op it shows already is skipped).
            live = structure;
        }
    }
    else
    {
        live = structure;
    }
    Received out = live ? Received::ApplyLive : Received::InPlace;
    if (cache)
    {
        std::string err;
        if (!ipc::apply_ops(*cache, p.ops, &err))
        {
            SPECTRA_LOG_WARN("window", "figure {}: the ops did not apply: {}", p.figure_id, err);
            out = Received::CacheFailed;
        }
    }
    // The backend has these series again.
    for (const auto& op : p.ops)
        if (op.kind == ipc::SeriesOp::Kind::Create)
            deleted_.erase(op.series);
    return out;
}

void WindowOps::rebuilt()
{
    for (auto& [request, p] : pending_)
        p.stale = true;
}

void WindowOps::rebuilt(uint64_t figure_id)
{
    for (auto& [request, p] : pending_)
        if (p.figure == figure_id)
            p.stale = true;
}

bool WindowOps::refused(ipc::RequestId request, uint32_t code, uint64_t* figure)
{
    const auto it = pending_.find(request);
    if (it == pending_.end())
        return false;
    if (figure)
        *figure = it->second.figure;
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