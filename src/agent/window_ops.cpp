// A window's structure changes as ops by node ID (see window_ops.hpp).

#include "agent/window_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <utility>

#include "doc/doc_state.hpp"
#include "ipc/figure_ops.hpp"

namespace spectra::agent
{

void WindowOps::deleted(uint64_t figure_id, const Series& series, const ipc::FigureDocument* cache)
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

void WindowOps::restored(uint64_t figure_id, const Figure& figure, const Series& series)
{
    const uint64_t id = series.node_id();
    if (!deleted_.count(id))
        return;
    ipc::SeriesOp op;
    if (!ipc::create_op_for(figure, series, op))
    {
        // The series stays local: no op to send.
        SPECTRA_LOG_WARN("window", "series {} stays local: its create op does not fit", id);
        return;
    }
    deleted_.erase(id);
    queued_.emplace_back(figure_id, std::move(op));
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
        else
            p.created.push_back(op.series);
    pending_[request] = std::move(p);
}

bool WindowOps::receive(const ipc::StateOpsPayload& p,
                        ipc::WindowId               self,
                        ipc::FigureDocument*        cache)
{
    bool rebuild = false;
    if (p.window_id == self)
    {
        const auto it = pending_.find(p.request_id);
        if (it != pending_.end())
        {
            rebuild = it->second.stale;
            pending_.erase(it);
        }
        else
        {
            // An own request not known here: the figures may differ.
            rebuild = true;
        }
    }
    else
    {
        rebuild = true;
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

bool WindowOps::refused(ipc::RequestId request)
{
    const auto it = pending_.find(request);
    if (it == pending_.end())
        return false;
    // The series it removed are no longer this window's to create again.
    for (const uint64_t id : it->second.removed)
        deleted_.erase(id);
    pending_.erase(it);
    return true;
}

}   // namespace spectra::agent