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

// True when the inverse of @p ops needs samples: a Remove's (the Create that
// undoes it carries them), a Samples' or a Points' (the samples before).
bool has_remove(std::span<const ipc::SeriesOp> ops)
{
    return std::ranges::any_of(ops,
                               [](const ipc::SeriesOp& op)
                               {
                                   return op.kind == ipc::SeriesOp::Kind::Remove
                                          || op.kind == ipc::SeriesOp::Kind::Samples
                                          || op.kind == ipc::SeriesOp::Kind::Points;
                               });
}

// True when @p ops change the axes' set: a Layout op lists the whole set.
bool has_layout(std::span<const ipc::SeriesOp> ops)
{
    return std::ranges::any_of(ops,
                               [](const ipc::SeriesOp& op)
                               { return op.kind == ipc::SeriesOp::Kind::Layout; });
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
        step->bytes  = ipc::ops_bytes(step->ops);
        action.figures.push_back(id);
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
    action.bytes   = [steps]
    {
        size_t n = 0;
        for (const auto& step : steps)
            n += step->bytes.load();
        return n;
    };
    action.by_ops = true;
}

bool WindowUndo::edited(const DocEdit& edit, UndoAction& action)
{
    if (edit.dropped)
    {
        // An edit_structure() made no step after all: the ops queued for it
        // reach the backend in no step (the next push does not take them).
        ops_.mark();
        return true;
    }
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
    step->bytes    = ipc::ops_bytes(step->ops);
    action.bytes   = [step] { return step->bytes.load(); };
    action.by_ops  = true;
    action.figures.push_back(id);
    return true;
}

bool WindowUndo::structure_edited(uint64_t                   id,
                                  const ipc::FigureDocument& cache,
                                  const DocEdit&             edit,
                                  UndoAction&                action)
{
    // Never a step by pointer here: its flip would not reach the backend and
    // would destroy series mid-frame.  A failure leaves the edit without one.
    const auto refuse = [&edit]
    {
        edit.refused = true;
        return false;
    };
    const StructureChange& told = *edit.structure;
    // New nodes get this window's IDs (its series_ops host named its own).
    if (!name_nodes(edit.figure, told.leaving, [this](Figure& f) { return ops_.new_node_id(f); }))
    {
        SPECTRA_LOG_WARN("window",
                         "figure {}: \"{}\": no node IDs for new nodes",
                         id,
                         action.description);
        return refuse();
    }

    // The series_ops host queued the ops of the series it took out and put
    // in (unmarked); the rest are found against the document the figure
    // showed with them.  That is the shadow, unless flips wait: the figure
    // does not show theirs yet (they are queued), so the edit's ops are
    // found against what it showed before the edit, and queued after them
    // (by node ID, as the flips' are).
    const auto                 waiting = std::ranges::find(deferred_, id, &Deferred::figure);
    std::vector<ipc::SeriesOp> done    = ops_.unmarked(id);
    std::string                why;
    ipc::FigureDocument        base;
    if (waiting == deferred_.end())
        base = ops_.shadow_document(id, cache, !told.resampled.empty(), false);
    else
    {
        base = edit.before;
        if (!done.empty() && !ipc::apply_ops(base, done, &why))
        {
            SPECTRA_LOG_WARN("window",
                             "figure {}: \"{}\" does not apply to what it shows: {}",
                             id,
                             action.description,
                             why);
            return refuse();
        }
    }
    std::vector<ipc::SeriesOp> fresh;
    if (!ipc::structure_ops(edit.figure,
                            base,
                            fresh,
                            ipc::StructureDiff{told.leaving, told.resampled, told.points},
                            &why))
    {
        SPECTRA_LOG_WARN("window", "figure {}: no ops for \"{}\": {}", id, action.description, why);
        return refuse();
    }
    // A Layout op lists the whole axes set: found against the document before
    // the flips waiting, it would drop the axes they restore.  Refused before
    // any ops are queued.
    if (waiting != deferred_.end() && (has_layout(done) || has_layout(fresh)))
    {
        SPECTRA_LOG_WARN("window",
                         "figure {}: \"{}\" changes the layout while an undo waits: refused",
                         id,
                         action.description);
        return refuse();
    }

    // The step: the host's ops and these, on the document before them.
    done.insert(done.end(), fresh.begin(), fresh.end());
    if (done.empty())
        return true;   // nothing changed: no step
    auto step     = std::make_shared<Step>();
    bool inverted = false;
    if (waiting == deferred_.end() && points_alone(done))
    {
        // Points the edit kept (keep_points()): no copy of whole series.
        ipc::FigureDocument before = ops_.shadow_document(id, cache, false, true);
        before.points              = edit.before.points;
        inverted                   = ipc::invert_ops(before, done, step->ops, &why);
    }
    if (!inverted)
        inverted = ipc::invert_ops(
            waiting == deferred_.end() ? ops_.shadow_document(id, cache, true, true) : edit.before,
            done,
            step->ops,
            &why);
    if (!inverted || !restores_samples(step->ops, &why))
    {
        SPECTRA_LOG_WARN("window",
                         "figure {}: no undo ops for \"{}\": {}",
                         id,
                         action.description,
                         why);
        return refuse();
    }
    // The backend writes points only over those the edit overwrote: a stream
    // may move or drop them before the op arrives.  They are what the op's
    // inverse (the step lists them last to first) puts back.
    for (size_t i = 0; i < fresh.size() && i < step->ops.size(); ++i)
        if (ipc::SeriesOp& op = fresh[fresh.size() - 1 - i]; op.kind == ipc::SeriesOp::Kind::Points)
            op.was = step->ops[i].samples.front();
    // Unmarked: pushed() marks them with the other figures' of this step.
    ops_.queue(id, fresh, false);
    if (waiting != deferred_.end())
    {
        // The figure shows them already: applied after the flips at the
        // pass end, they are skipped (the figure then shows the shadow).
        waiting->ops.insert(waiting->ops.end(), done.begin(), done.end());
        waiting->after = ops_.shadow(id, cache);
    }
    step->figure = id;
    step->stamp  = touches_.stamp();

    const auto flip = [self = weak_from_this(), step]
    {
        if (const auto undo = self.lock())
            undo->flip(*step);
    };
    action.undo_fn = flip;
    action.redo_fn = flip;
    step->bytes    = ipc::ops_bytes(step->ops);
    action.bytes   = [step] { return step->bytes.load(); };
    action.by_ops  = true;
    action.figures.push_back(id);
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

    std::vector<ipc::SeriesOp> fresh = touches_.fresh(step.figure, step.stamp, step.ops);
    ipc::follow_points(*fig, fresh);
    // Points come from the figure, which shows the shadow unless flips wait:
    // no copy of whole series.
    const bool          alone = waiting == deferred_.end() && points_alone(fresh);
    ipc::FigureDocument before =
        ops_.shadow_document(step.figure, *cache, !alone && has_remove(fresh), false);
    if (alone)
        std::erase_if(fresh,
                      [&](const ipc::SeriesOp& op) {
                          return op.kind == ipc::SeriesOp::Kind::Points
                                 && !keep_op_points(*fig, op, before);
                      });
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
    step.bytes = ipc::ops_bytes(step.ops);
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
