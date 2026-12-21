#include "ui/commands/ops_undo.hpp"

#include <algorithm>
#include <span>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <string>
#include <utility>

#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

namespace
{

// True when FigureDoc buffers @p a and @p b have the same grid, axes, series
// (node IDs, types and places) and annotation counts: only properties
// differ, and ipc::property_ops() sees every change between them.
bool same_structure(std::span<const uint8_t> a, std::span<const uint8_t> b)
{
    const auto x = doc::decode<doc::fb::FigureDocT>(a);
    const auto y = doc::decode<doc::fb::FigureDocT>(b);
    if (!x || !y || !doc::same_structure(*x, *y))
        return false;
    // same_structure() checked that every axes entry is there.
    for (size_t i = 0; i < x->axes.size(); ++i)
        if (x->axes[i]->annotations.size() != y->axes[i]->annotations.size())
            return false;
    return true;
}

}   // namespace

OpsUndo::OpsUndo(Figures figures) : figures_(std::move(figures))
{
    rebaseline_all();
}

std::shared_ptr<OpsUndo> OpsUndo::install(UndoManager& mgr, Figures figures)
{
    auto undo = std::make_shared<OpsUndo>(std::move(figures));
    mgr.set_push_hook([undo](UndoAction& action) { undo->pushed(action); });
    return undo;
}

void OpsUndo::pushed(UndoAction& action)
{
    const std::vector<FigureId> ids       = figures_.ids ? figures_.ids() : std::vector<FigureId>{};
    const auto                  figure_of = [this](FigureId id) -> Figure*
    { return figures_.figure ? figures_.figure(id) : nullptr; };

    // A plugin's action (an owner that is no figure of this window's) keeps
    // its callbacks: they may reach the plugin's own state.  So does one
    // that asks to.
    const auto is_figure = [&](const void* token)
    { return std::ranges::any_of(ids, [&](FigureId id) { return figure_of(id) == token; }); };
    if (action.keep_callbacks || (action.owner && !is_figure(action.owner))
        || !std::ranges::all_of(action.owners, is_figure))
    {
        rebaseline_all();
        keep(action);
        return;
    }

    // Each figure against its baseline.  Every figure is captured again,
    // also when the action stays as it is: the next step starts here.
    std::unordered_map<FigureId, std::vector<uint8_t>> now;
    std::vector<std::shared_ptr<Step>>                 steps;
    bool                                               ok = true;
    for (const FigureId id : ids)
    {
        const Figure* fig = figure_of(id);
        if (!fig)
            continue;
        now[id]         = ipc::encode_figure_doc(*fig);
        const auto base = baseline_.find(id);
        if (!ok || base == baseline_.end())
            continue;   // new to the window: its baseline starts now
        if (!same_structure(base->second, now[id]))
        {
            ok = false;   // structure undo stays on the callbacks
            continue;
        }
        std::vector<ipc::SeriesOp> done;
        if (!ipc::property_ops(*fig, base->second, done))
        {
            ok = false;
            continue;
        }
        if (done.empty())
            continue;
        ipc::FigureDocument before;
        before.doc       = base->second;
        auto        step = std::make_shared<Step>();
        std::string why;
        if (!ipc::invert_ops(before, done, step->ops, &why))
        {
            SPECTRA_LOG_WARN("undo",
                             "figure {}: no undo ops for \"{}\": {}",
                             id,
                             action.description,
                             why);
            ok = false;
            continue;
        }
        step->figure = id;
        steps.push_back(std::move(step));
    }
    baseline_ = std::move(now);
    if (!ok || steps.empty())
    {
        keep(action);
        return;
    }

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

void OpsUndo::flip(Step& step)
{
    Figure* fig = figures_.figure ? figures_.figure(step.figure) : nullptr;
    if (!fig)
        return;   // the figure is closed

    // The ops that still apply, one by one, to the figure as it is now.
    ipc::FigureDocument before;
    before.doc = ipc::encode_figure_doc(*fig);
    std::vector<ipc::SeriesOp> kept;
    ipc::FigureDocument        cur = before;
    for (const auto& op : step.ops)
        if (ipc::apply_ops(cur, std::span(&op, 1)))
            kept.push_back(op);

    std::vector<ipc::SeriesOp> inverse;
    std::string                why;
    if (!kept.empty() && !ipc::invert_ops(before, kept, inverse, &why))
    {
        SPECTRA_LOG_WARN("undo", "figure {}: undo step does not invert: {}", step.figure, why);
        kept.clear();
        inverse.clear();
    }
    if (!kept.empty() && !ipc::apply_ops(*fig, kept, ipc::OpsMode::Strict, &why))
    {
        // They applied to the figure's own document: should not happen.
        SPECTRA_LOG_WARN("undo", "figure {}: undo step does not apply: {}", step.figure, why);
        return;
    }
    step.ops = std::move(inverse);

    // What the flip changed is no edit of the user's: the next step starts
    // after it.
    if (const auto base = baseline_.find(step.figure); base != baseline_.end())
        base->second = ipc::encode_figure_doc(*fig);
}

void OpsUndo::rebaseline_all()
{
    std::unordered_map<FigureId, std::vector<uint8_t>> now;
    if (figures_.ids && figures_.figure)
        for (const FigureId id : figures_.ids())
            if (const Figure* fig = figures_.figure(id))
                now[id] = ipc::encode_figure_doc(*fig);
    baseline_ = std::move(now);
}

void OpsUndo::keep(UndoAction& action)
{
    // What the callbacks change is not a step's: the baselines follow it, so
    // the next step does not undo it (or redo it back).
    const auto follow = [self = weak_from_this()](std::function<void()>& fn)
    {
        if (!fn)
            return;
        fn = [self, inner = std::move(fn)]
        {
            inner();
            if (const auto undo = self.lock())
                undo->rebaseline_all();
        };
    };
    follow(action.undo_fn);
    follow(action.redo_fn);
}

}   // namespace spectra
