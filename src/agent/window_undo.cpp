#include "agent/window_undo.hpp"

#include <algorithm>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <string>
#include <utility>

#include "agent/window_ops.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra::agent
{

namespace
{

bool has_remove(std::span<const ipc::SeriesOp> ops)
{
    return std::ranges::any_of(ops,
                               [](const ipc::SeriesOp& op)
                               { return op.kind == ipc::SeriesOp::Kind::Remove; });
}

}   // namespace

WindowUndo::WindowUndo(WindowOps& ops, Figures figures) : ops_(ops), figures_(std::move(figures)) {}

void WindowUndo::pushed(UndoAction& action)
{
    // An edit()'s or edit_structure()'s step (edited()): its ops are queued
    // already (a structure edit's unmarked, with its host's), and the drift
    // before it is left to the bridge.
    if (action.by_ops)
    {
        ops_.mark();
        return;
    }
    const std::vector<uint64_t> ids = figures_.ids ? figures_.ids() : std::vector<uint64_t>{};

    // A plugin's action (an owner that is no figure of this window's) keeps
    // its callbacks: they may reach the plugin's own state.
    const auto is_figure = [&](const void* token)
    { return std::ranges::any_of(ids, [&](uint64_t id) { return figures_.figure(id) == token; }); };
    if ((action.owner && !is_figure(action.owner))
        || !std::ranges::all_of(action.owners, is_figure))
    {
        ops_.mark();
        return;
    }

    std::vector<std::shared_ptr<Step>> steps;
    bool                               ok = true;
    for (const uint64_t id : ids)
    {
        Figure*                    fig   = figures_.figure(id);
        const ipc::FigureDocument* cache = figures_.cache(id);
        if (!fig || !cache)
            continue;
        // A figure with flips waiting does not show the shadow yet: the
        // bridge would take them back (its ops queued directly still count).
        if (!deferred(id))
            ops_.bridge(id, *fig, *cache);
        const std::vector<ipc::SeriesOp> done = ops_.unmarked(id);
        if (done.empty())
            continue;
        // A Remove's inverse needs the series' samples; else none are copied.
        const ipc::FigureDocument before = ops_.shadow_document(id, *cache, has_remove(done), true);
        auto                      step   = std::make_shared<Step>();
        std::string               why;
        if (!ipc::invert_ops(before, done, step->ops, &why))
        {
            SPECTRA_LOG_WARN("window",
                             "figure {}: no undo ops for \"{}\": {}",
                             id,
                             action.description,
                             why);
            ok = false;
            break;
        }
        step->figure = id;
        step->stamp  = touches_.stamp();
        steps.push_back(std::move(step));
    }
    ops_.mark();
    if (!ok || steps.empty())
        return;   // the callbacks stay

    const auto flip = [self = weak_from_this(), steps]
    {
        if (const auto undo = self.lock())
            for (const auto& step : steps)
                undo->flip(*step);
    };
    action.undo_fn = flip;
    action.redo_fn = flip;
    action.by_ops  = true;
}

bool WindowUndo::edited(const DocEdit& edit, UndoAction& action)
{
    if (!figures_.ids || !figures_.figure || !figures_.cache)
        return false;
    uint64_t                   id    = 0;
    const ipc::FigureDocument* cache = nullptr;
    for (const uint64_t i : figures_.ids())
        if (figures_.figure(i) == &edit.figure)
        {
            id    = i;
            cache = figures_.cache(i);
            break;
        }
    if (!cache || ops_.is_local(id))
        return false;
    if (edit.structure)
        return structure_edited(id, *cache, edit, action);

    // The step undoes to what the figure showed before the edit
    // (edit.inverse, on edit.before), not to the backend's state: a gesture's
    // values (a drag, a colour picker, typed text) reached the backend
    // frame by frame through the bridge, so the shadow may hold the final
    // value already.  The shadow only checks that the ops' nodes are there.
    ipc::FigureDocument shadow = ops_.shadow_document(id, *cache, false, false);
    std::string         why;
    if (!ipc::apply_ops(shadow, edit.ops, &why))
    {
        SPECTRA_LOG_WARN("window",
                         "figure {}: \"{}\" does not apply to the backend's state: {}",
                         id,
                         action.description,
                         why);
        return false;
    }
    ops_.queue(id, edit.ops);
    auto step    = std::make_shared<Step>();
    step->figure = id;
    step->stamp  = touches_.stamp();
    step->ops    = edit.inverse;

    const auto flip = [self = weak_from_this(), step]
    {
        if (const auto undo = self.lock())
            undo->flip(*step);
    };
    action.undo_fn = flip;
    action.redo_fn = flip;
    action.by_ops  = true;
    return true;
}

bool WindowUndo::structure_edited(uint64_t                   id,
                                  const ipc::FigureDocument& cache,
                                  const DocEdit&             edit,
                                  UndoAction&                action)
{
    // Flips waiting: the figure does not show the shadow, which has them.
    // The bridge and pushed() take the edit's ops instead.
    if (deferred(id))
        return false;
    const StructureChange& told = *edit.structure;
    // New nodes get this window's IDs (its series_ops host named its own).
    if (!name_nodes(edit.figure, told.leaving, [this](Figure& f) { return ops_.new_node_id(f); }))
    {
        SPECTRA_LOG_WARN("window",
                         "figure {}: \"{}\": no node IDs for new nodes",
                         id,
                         action.description);
        return false;
    }

    // What is not queued yet: the series_ops host queued the ops of the
    // series it took out and put in, which the shadow has.
    const ipc::FigureDocument  shadow = ops_.shadow_document(id, cache, true, false);
    std::vector<ipc::SeriesOp> fresh;
    std::string                why;
    if (!ipc::structure_ops(edit.figure,
                            shadow,
                            fresh,
                            ipc::StructureDiff{told.leaving, told.resampled},
                            &why))
    {
        SPECTRA_LOG_WARN("window", "figure {}: no ops for \"{}\": {}", id, action.description, why);
        return false;
    }

    // The step: the host's ops and these, on the document before them.
    std::vector<ipc::SeriesOp> done = ops_.unmarked(id);
    done.insert(done.end(), fresh.begin(), fresh.end());
    if (done.empty())
        return true;   // nothing changed: no step
    const ipc::FigureDocument before = ops_.shadow_document(id, cache, true, true);
    auto                      step   = std::make_shared<Step>();
    if (!ipc::invert_ops(before, done, step->ops, &why))
    {
        SPECTRA_LOG_WARN("window",
                         "figure {}: no undo ops for \"{}\": {}",
                         id,
                         action.description,
                         why);
        return false;
    }
    // Unmarked: pushed() marks them with the other figures' of this step.
    ops_.queue(id, fresh, false);
    step->figure = id;
    step->stamp  = touches_.stamp();

    const auto flip = [self = weak_from_this(), step]
    {
        if (const auto undo = self.lock())
            undo->flip(*step);
    };
    action.undo_fn = flip;
    action.redo_fn = flip;
    action.by_ops  = true;
    return true;
}

void WindowUndo::flip(Step& step)
{
    Figure*                    fig   = figures_.figure ? figures_.figure(step.figure) : nullptr;
    const ipc::FigureDocument* cache = figures_.cache ? figures_.cache(step.figure) : nullptr;
    if (!fig || !cache)
        return;   // the figure is not in this window (now)

    // The user's edits so far go first, as their own ops (not while earlier
    // flips wait: the figure does not show them, and the user cannot edit
    // within one undo).
    const auto waiting = std::ranges::find(deferred_, step.figure, &Deferred::figure);
    if (waiting == deferred_.end())
        ops_.bridge(step.figure, *fig, *cache);
    ops_.mark();

    const std::vector<ipc::SeriesOp> fresh = touches_.fresh(step.figure, step.stamp, step.ops);
    const ipc::FigureDocument        before =
        ops_.shadow_document(step.figure, *cache, has_remove(fresh), false);
    // Those that still apply, one by one, as the window knows the figure.
    std::vector<ipc::SeriesOp> kept;
    ipc::FigureDocument        cur = before;
    for (const auto& op : fresh)
        if (ipc::apply_ops(cur, std::span(&op, 1)))
            kept.push_back(op);

    std::vector<ipc::SeriesOp> inverse;
    std::string                why;
    if (!kept.empty() && !ipc::invert_ops(before, kept, inverse, &why))
    {
        SPECTRA_LOG_WARN("window", "figure {}: undo step does not invert: {}", step.figure, why);
        kept.clear();
        inverse.clear();
    }
    step.ops   = std::move(inverse);
    step.stamp = touches_.stamp();
    if (kept.empty())
        return;

    ops_.queue(step.figure, kept);
    std::vector<uint8_t> after = ops_.shadow(step.figure, *cache);
    if (waiting != deferred_.end())
    {
        // After the flips waiting, in order.
        waiting->ops.insert(waiting->ops.end(), kept.begin(), kept.end());
        waiting->after = std::move(after);
        return;
    }
    const bool structure = std::ranges::any_of(kept,
                                               [](const ipc::SeriesOp& op)
                                               { return op.kind != ipc::SeriesOp::Kind::Set; });
    if (structure)
        // Mid-frame: the series and axes they destroy wait for the pass end.
        deferred_.push_back({step.figure, before.doc, std::move(kept), std::move(after)});
    else if (!ipc::update_figure(*fig, before.doc, after))
        rebuild(step.figure);
}

void WindowUndo::apply_deferred()
{
    for (const Deferred& d : std::exchange(deferred_, {}))
    {
        Figure* fig = figures_.figure ? figures_.figure(d.figure) : nullptr;
        if (fig && !apply_live(*fig, d.figure, d.ops, d.before, d.after, &hooks_))
            rebuild(d.figure);
    }
}

bool WindowUndo::deferred(uint64_t figure_id) const
{
    return std::ranges::find(deferred_, figure_id, &Deferred::figure) != deferred_.end();
}

void WindowUndo::rebuild(uint64_t figure_id)
{
    if (std::ranges::find(rebuild_, figure_id) == rebuild_.end())
        rebuild_.push_back(figure_id);
}

void WindowUndo::received(const ipc::StateOpsPayload& p, ipc::WindowId self)
{
    if (p.window_id != self)
        touches_.note(p.figure_id, p.ops);
}

std::vector<uint64_t> WindowUndo::take_rebuild()
{
    return std::exchange(rebuild_, {});
}

void WindowUndo::forget(uint64_t figure_id)
{
    touches_.forget(figure_id);
    std::erase_if(deferred_, [figure_id](const Deferred& d) { return d.figure == figure_id; });
}

}   // namespace spectra::agent
