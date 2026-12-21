#include "ui/commands/ops_undo.hpp"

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
    step->ops = edit.inverse;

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

void OpsUndo::flip(Step& step)
{
    Figure* fig = figures_.figure ? figures_.figure(step.figure) : nullptr;
    if (!fig)
        return;   // the figure is closed
    std::string why;
    if (!flip_ops(*fig, step.ops, &why))
        SPECTRA_LOG_WARN("undo", "figure {}: undo step does not flip: {}", step.figure, why);
}

}   // namespace spectra
