// A window's figures as live replicas of the backend's (see window_replica.hpp).

#include "agent/window_replica.hpp"

#include <algorithm>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>

#include "agent/window_ops.hpp"
#include "doc/doc_state.hpp"
#include "ipc/figure_ops.hpp"

namespace spectra::agent
{

bool figure_shows(const Figure& figure, std::span<const uint8_t> bytes)
{
    const auto d = doc::decode<doc::fb::FigureDocT>(bytes);
    if (!d || static_cast<int64_t>(figure.grid_rows()) != static_cast<int64_t>(d->grid_rows)
        || static_cast<int64_t>(figure.grid_cols()) != static_cast<int64_t>(d->grid_cols))
        return false;

    // The figure's axes in document order (doc::document_axes()): by cell,
    // a cell's 3D axes, then its 2D axes followed by its twin.
    size_t     axes   = 0;   // next axes of the document
    size_t     series = 0;   // next series of the document
    bool       same   = true;
    const auto check  = [&](const AxesBase& a, int64_t cell, int64_t twin_of)
    {
        if (!same)
            return;
        const size_t at = axes++;
        if (at >= d->axes.size() || !d->axes[at] || a.node_id() == 0
            || d->axes[at]->id != a.node_id() || static_cast<int64_t>(d->axes[at]->cell) != cell
            || static_cast<int64_t>(d->axes[at]->twin_of) != twin_of)
        {
            same = false;
            return;
        }
        for (const auto& s : a.series())
        {
            if (!s)
                continue;
            const size_t k = series++;
            if (k >= d->series.size() || !d->series[k] || s->node_id() == 0
                || d->series[k]->id != s->node_id() || d->series[k]->axes != at)
            {
                same = false;
                return;
            }
        }
    };
    int64_t      next  = 0;
    const size_t cells = std::max(figure.axes().size(), figure.all_axes().size());
    for (size_t i = 0; i < cells && same; ++i)
    {
        const auto cell = static_cast<int64_t>(i);
        if (i < figure.all_axes().size() && figure.all_axes()[i])
        {
            check(*figure.all_axes()[i], cell, -1);
            ++next;
        }
        if (i < figure.axes().size() && figure.axes()[i])
        {
            const Axes&   host  = *figure.axes()[i];
            const int64_t index = next++;
            check(host, cell, -1);
            if (const Axes* twin = host.twin())
            {
                check(*twin, -1, index);
                ++next;
            }
        }
    }
    return same && axes == d->axes.size() && series == d->series.size();
}

bool apply_live(Figure&                        live,
                uint64_t                       figure_id,
                std::span<const ipc::SeriesOp> ops,
                std::span<const uint8_t>       before,
                std::span<const uint8_t>       after,
                const StructureHooks*          hooks)
{
    // What the figure shows once the ops are on it: the ops on @p before,
    // as the backend applied them (all or none).
    std::vector<uint8_t> prev(before.begin(), before.end());
    std::string          why;
    if (!ipc::apply_ops(prev, nullptr, ops, &why))
    {
        SPECTRA_LOG_DEBUG("window",
                          "figure {}: the ops do not apply to what it shows: {}",
                          figure_id,
                          why);
        return false;
    }
    if (!ipc::same_document_structure(prev, after))
        return false;

    bool takes = false, layout = false;
    for (const auto& op : ops)
    {
        layout = layout || op.kind == ipc::SeriesOp::Kind::Layout;
        takes  = takes || layout || op.kind == ipc::SeriesOp::Kind::Remove
                || op.kind == ipc::SeriesOp::Kind::Move;
    }
    if (takes && hooks && hooks->before)
        hooks->before(figure_id, live, layout);
    // An op the figure shows already (this window's own) is skipped.
    const bool applied = ipc::apply_ops(live, ops, ipc::OpsMode::Lenient, &why);
    if (takes && hooks && hooks->after)
        hooks->after(figure_id, live, layout);
    if (!applied)
    {
        SPECTRA_LOG_DEBUG("window", "figure {}: the ops do not apply to it: {}", figure_id, why);
        return false;
    }
    if (!figure_shows(live, after))
        return false;
    return prev == std::vector<uint8_t>(after.begin(), after.end())
           || ipc::update_figure(live, prev, after);
}

bool receive_ops(WindowOps&                  ops,
                 const ipc::StateOpsPayload& p,
                 ipc::WindowId               self,
                 ipc::FigureDocument*        cache,
                 Figure*                     live,
                 const StructureHooks*       hooks)
{
    // Property sets apply in place, under this window's unanswered edits.
    const std::vector<uint8_t> before =
        cache && live ? ops.shadow(p.figure_id, *cache) : std::vector<uint8_t>{};
    const WindowOps::Received r = ops.receive(p, self, cache);
    if (!cache)
        return false;
    if (!live)
        // Not built (its document did not build): try again.
        return r != WindowOps::Received::InPlace;
    if (r == WindowOps::Received::CacheFailed)
        return true;
    // Unchanged for this window's own answered requests.
    const std::vector<uint8_t> after = ops.shadow(p.figure_id, *cache);
    if (r == WindowOps::Received::InPlace)
        return after != before && !ipc::update_figure(*live, before, after);
    return !apply_live(*live, p.figure_id, p.ops, before, after, hooks);
}

DocumentTaken take_document(ipc::FigureDocument&           cache,
                            bool                           cached,
                            ipc::DocumentReceiver::Event&& e,
                            Figure*                        live,
                            const WindowOps*               ops)
{
    using Kind        = ipc::DocumentReceiver::Event::Kind;
    const uint64_t id = e.document.figure_id;
    DocumentTaken  out;
    if (e.kind == Kind::Full)
    {
        if (e.series_from && (!cached || !ipc::keep_samples(cache, e.document, *e.series_from)))
        {
            // Only the backend's own mistake gets here: the series that
            // kept their samples are empty in this window.
            SPECTRA_LOG_WARN("window",
                             "figure {}: the series map does not fit what this window has",
                             id);
            out.map_fits = false;
        }
        const std::vector<uint8_t> before =
            cached && live ? (ops ? ops->shadow(id, cache) : cache.doc) : std::vector<uint8_t>{};
        cache = std::move(e.document);
        if (!cached || !live)
        {
            out.rebuild = true;   // a new figure, or one not built
            return out;
        }
        // The same structure: in place, with the samples (this window's
        // unanswered changes on top).
        std::optional<ipc::FigureDocument> shadowed;
        if (ops)
            shadowed = ops->shadow_document(id, cache, true, false);
        const ipc::FigureDocument& after = shadowed ? *shadowed : cache;
        if (!ipc::same_document_structure(before, after.doc) || !figure_shows(*live, after.doc)
            || (before != after.doc && !ipc::update_figure(*live, before, after.doc)))
        {
            out.rebuild = true;
            return out;
        }
        for (const ipc::FigureSamples& s : after.samples)
            if (!ipc::apply_figure_samples(*live, s))
            {
                out.rebuild = true;
                return out;
            }
        return out;
    }
    if (!cached)
        return out;   // a change for a figure this window does not have
    if (e.kind == Kind::Properties)
    {
        if (!ops)
        {
            const bool updated = !live || ipc::update_figure(*live, cache.doc, e.document.doc);
            cache.doc          = std::move(e.document.doc);
            out.rebuild        = !updated;
            return out;
        }
        const std::vector<uint8_t> before = ops->shadow(id, cache);
        cache.doc                         = std::move(e.document.doc);
        out.rebuild = live && !ipc::update_figure(*live, before, ops->shadow(id, cache));
        return out;
    }
    const bool applied = !live || ipc::apply_figure_samples(*live, e.samples);
    cache.store(std::move(e.samples));
    out.rebuild = !applied;
    return out;
}

std::unique_ptr<Figure> build_again(uint64_t                   figure_id,
                                    const ipc::FigureDocument& cache,
                                    WindowOps&                 ops)
{
    auto fig = ipc::build_figure(cache);
    if (!fig)
    {
        SPECTRA_LOG_WARN("window", "figure {} does not build from its document", figure_id);
        return nullptr;
    }
    ops.rebuilt(figure_id);
    // The cache is the backend's state; this window's unanswered property
    // edits go back on top (the backend applies them yet).
    const std::vector<uint8_t> shadow = ops.shadow(figure_id, cache);
    if (shadow != cache.doc && !ipc::update_figure(*fig, cache.doc, shadow))
        SPECTRA_LOG_WARN("window", "figure {}: this window's edits do not apply again", figure_id);
    return fig;
}

}   // namespace spectra::agent
