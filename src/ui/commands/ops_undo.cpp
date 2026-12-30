#include "ui/commands/ops_undo.hpp"

#include <algorithm>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <string>
#include <unordered_map>
#include <utility>

#include "ipc/figure_ops.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

namespace
{

// True when @p ops change the axes' set: a Layout op lists the whole set.
bool has_layout(std::span<const ipc::SeriesOp> ops)
{
    return std::ranges::any_of(ops,
                               [](const ipc::SeriesOp& op)
                               { return op.kind == ipc::SeriesOp::Kind::Layout; });
}

}   // namespace

OpsUndo::OpsUndo(Figures figures) : figures_(std::move(figures)) {}

std::shared_ptr<OpsUndo> OpsUndo::install(UndoManager& mgr, Figures figures)
{
    auto undo = std::make_shared<OpsUndo>(std::move(figures));
    mgr.set_edit_hook([undo](const DocEdit& edit, UndoAction& action)
                      { return undo->edited(edit, action); });
    // One structure undo or redo per frame: the next waits for the flips.
    mgr.set_wait_check(
        [weak = std::weak_ptr(undo)]
        {
            const auto u = weak.lock();
            return u && u->deferred();
        });
    return undo;
}

bool OpsUndo::edited(const DocEdit& edit, UndoAction& action)
{
    if (edit.dropped)
        return true;   // nothing kept for a step
    if (!figures_.ids || !figures_.figure)
        return false;
    auto step  = std::make_shared<Step>();
    bool found = false;
    for (const FigureId id : figures_.ids())
        if (figures_.figure(id) == &edit.figure)
        {
            step->figure = id;
            found        = true;
            break;
        }
    if (!found)
        return false;
    if (edit.structure)
    {
        // edit_structure(): the ops by the figure's own node IDs.
        std::vector<ipc::SeriesOp> ops;
        std::string                why;
        if (!name_nodes(edit.figure, edit.structure->leaving)
            || !structure_edit_ops(edit, ops, step->ops, &why))
        {
            SPECTRA_LOG_WARN("undo",
                             "figure {}: \"{}\" is not undoable: {}",
                             step->figure,
                             action.description,
                             why);
            edit.refused = true;   // a step by pointer would fail the same way
            return false;
        }
        if (ops.empty())
            return true;   // nothing changed: no step
        // A Layout op lists the whole axes set: computed against the figure
        // without the flips waiting, it would drop the axes they restore.
        const bool waiting =
            std::ranges::any_of(waiting_,
                                [id = step->figure](const auto& s) { return s->figure == id; });
        if (waiting && has_layout(step->ops))
        {
            SPECTRA_LOG_WARN("undo",
                             "figure {}: \"{}\" changes the layout while an undo waits: refused",
                             step->figure,
                             action.description);
            edit.refused = true;   // a step by pointer would drop the axes too
            return false;
        }
        step->revisions = {data_revisions(edit.figure, edit.structure->leaving), edit.revisions};
    }
    else
        step->ops = edit.inverse;

    step->owner     = weak_from_this();
    const auto flip = [step]
    {
        if (const auto undo = step->owner.lock())
            undo->flip_or_wait(step);
    };
    action.undo_fn = flip;
    action.redo_fn = flip;
    step->bytes    = ipc::ops_bytes(step->ops);
    action.bytes   = [step] { return step->bytes.load(); };
    action.by_ops  = true;
    action.op_steps.push_back(step);
    action.figures.push_back(step->figure);
    return true;
}

OpsUndo::FigureSteps OpsUndo::take_figure(UndoManager&  mgr,
                                          FigureId      id,
                                          const Figure* key,
                                          bool          comes_back)
{
    mgr.remove_owned(key);
    FigureSteps out;
    out.actions = mgr.take_if(
        [id, comes_back](const UndoAction& a)
        { return (a.by_ops || comes_back) && !a.op_steps.empty() && a.only_about(id); });
    mgr.remove_if([id](const UndoAction& a) { return a.only_about(id); });
    for (const auto& step : waiting_)
        if (step->figure == id)
            out.waiting.push_back(step);
    std::erase_if(waiting_, [id](const auto& s) { return s->figure == id; });
    return out;
}

void OpsUndo::adopt_figure(UndoManager& mgr, FigureSteps steps, FigureId id)
{
    for (auto* actions : {&steps.actions.undo, &steps.actions.redo})
        for (auto& action : *actions)
        {
            for (const auto& step : action.op_steps)
            {
                step->owner = weak_from_this();
                if (id != INVALID_FIGURE_ID)
                    step->figure = id;
            }
            if (id != INVALID_FIGURE_ID)
                action.figures = {id};
        }
    waiting_.insert(waiting_.end(), steps.waiting.begin(), steps.waiting.end());
    mgr.put(std::move(steps.actions));
}

void OpsUndo::flip_or_wait(const std::shared_ptr<Step>& step)
{
    const bool structure = std::ranges::any_of(step->ops,
                                               [](const ipc::SeriesOp& op)
                                               { return op.kind != ipc::SeriesOp::Kind::Set; });
    if (deferring_ && (structure || !waiting_.empty()))
        waiting_.push_back(step);   // in order, after the ones waiting
    else
        flip(*step);
}

bool OpsUndo::apply_deferred()
{
    const auto steps = std::exchange(waiting_, {});
    for (const auto& step : steps)
        flip(*step);
    return !steps.empty();
}

void OpsUndo::flip(Step& step)
{
    Figure* fig = figures_.figure ? figures_.figure(step.figure) : nullptr;
    if (!fig)
        return;   // the figure is closed
    // The series it has, with their node IDs and axes: a series made at the
    // address of one destroyed is told apart by them (a Move to other axes
    // makes its series again with the same ID: what pointed at it with its
    // old axes, a selection entry, must let go too).
    using Where          = std::pair<uint64_t, const AxesBase*>;
    const auto series_of = [](Figure& f)
    {
        std::unordered_map<const Series*, Where> out;
        f.for_each_axes(
            [&](AxesBase* a)
            {
                for (const auto& s : a->series())
                    if (s)
                        out.emplace(s.get(), Where{s->node_id(), a});
            });
        return out;
    };
    const auto had =
        figures_.dropped ? series_of(*fig) : std::unordered_map<const Series*, Where>{};

    std::string                            why;
    std::vector<std::unique_ptr<AxesBase>> dropped;
    if (!flip_ops(*fig, step.ops, &why, &dropped, &step.revisions))
        SPECTRA_LOG_WARN("undo", "figure {}: undo step does not flip: {}", step.figure, why);
    step.bytes = ipc::ops_bytes(step.ops);
    if (!figures_.dropped)
        return;
    std::vector<const Series*> gone_series;
    const auto                 now = series_of(*fig);
    for (const auto& [s, where] : had)
        if (const auto it = now.find(s); it == now.end() || it->second != where)
            gone_series.push_back(s);
    std::vector<AxesBase*> gone_axes;
    for (const auto& axes : dropped)
        if (axes)
        {
            gone_axes.push_back(axes.get());
            if (auto* host = dynamic_cast<Axes*>(axes.get()); host && host->twin())
                gone_axes.push_back(host->twin());
        }
    if (!gone_series.empty() || !gone_axes.empty())
        figures_.dropped(step.figure, gone_series, gone_axes);
}

}   // namespace spectra
