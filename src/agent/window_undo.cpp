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
    // An edit()'s step (edited()): its ops are queued already, and the drift
    // before it is left to the bridge.
    if (action.by_ops)
        return;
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

void WindowUndo::flip(Step& step)
{
    Figure*                    fig   = figures_.figure ? figures_.figure(step.figure) : nullptr;
    const ipc::FigureDocument* cache = figures_.cache ? figures_.cache(step.figure) : nullptr;
    if (!fig || !cache)
        return;   // the figure is not in this window (now)

    // The user's edits so far go first, as their own ops.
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
    const bool                 structure = std::ranges::any_of(kept,
                                               [](const ipc::SeriesOp& op)
                                               { return op.kind != ipc::SeriesOp::Kind::Set; });
    const std::vector<uint8_t> after     = ops_.shadow(step.figure, *cache);
    const bool ok = structure ? apply_live(*fig, step.figure, kept, before.doc, after, &hooks_)
                              : ipc::update_figure(*fig, before.doc, after);
    if (!ok && std::ranges::find(rebuild_, step.figure) == rebuild_.end())
        rebuild_.push_back(step.figure);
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

}   // namespace spectra::agent
