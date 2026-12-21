#include "ui/commands/ops_undo.hpp"

#include <algorithm>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <string>
#include <utility>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

OpsUndo::OpsUndo(Figures figures) : figures_(std::move(figures)) {}

std::shared_ptr<OpsUndo> OpsUndo::install(UndoManager& mgr, Figures figures)
{
    auto undo = std::make_shared<OpsUndo>(std::move(figures));
    mgr.set_edit_hook([undo](const DocEdit& edit, UndoAction& action)
                      { return undo->edited(edit, action); });
    return undo;
}

bool OpsUndo::edited(const DocEdit& edit, UndoAction& action)
{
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
            return false;
        }
        if (ops.empty())
            return true;   // nothing changed: no step
    }
    else
        step->ops = edit.inverse;

    const auto flip = [self = weak_from_this(), step]
    {
        if (const auto undo = self.lock())
            undo->flip_or_wait(step);
    };
    action.undo_fn = flip;
    action.redo_fn = flip;
    action.by_ops  = true;
    return true;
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

void OpsUndo::apply_deferred()
{
    for (const auto& step : std::exchange(waiting_, {}))
        flip(*step);
}

void OpsUndo::flip(Step& step)
{
    Figure* fig = figures_.figure ? figures_.figure(step.figure) : nullptr;
    if (!fig)
        return;   // the figure is closed
    std::string                        why;
    std::vector<std::unique_ptr<Axes>> dropped;
    if (!flip_ops(*fig, step.ops, &why, &dropped))
        SPECTRA_LOG_WARN("undo", "figure {}: undo step does not flip: {}", step.figure, why);
    if (figures_.axes_dropped)
        for (const auto& axes : dropped)
            if (axes)
            {
                figures_.axes_dropped(step.figure, axes.get());
                if (Axes* twin = axes->twin())
                    figures_.axes_dropped(step.figure, twin);
            }
}

}   // namespace spectra
