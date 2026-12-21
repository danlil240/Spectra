#include "ui/commands/doc_edit.hpp"

#include <algorithm>
#include <memory>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <utility>

#include "doc/doc_state.hpp"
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

bool edit(UndoManager*                 mgr,
          Figure&                      fig,
          std::string                  label,
          const std::function<void()>& change,
          const void*                  owner)
{
    if (!mgr)
    {
        if (change)
            change();
        return false;
    }

    DocEdit e{fig, {}, {}, {}};
    e.before.doc = ipc::encode_figure_doc(fig);
    if (change)
        change();
    if (!ipc::property_ops(fig, e.before.doc, e.ops))
        return false;   // our own encoding: does not happen
    if (!same_structure(e.before.doc, ipc::encode_figure_doc(fig)))
        SPECTRA_LOG_WARN("undo",
                         "\"{}\" changed the figure's structure: only its property changes undo",
                         label);
    if (e.ops.empty())
        return false;
    std::string why;
    if (!ipc::invert_ops(e.before, e.ops, e.inverse, &why))
    {
        SPECTRA_LOG_WARN("undo", "\"{}\" is not undoable: {}", label, why);
        return false;
    }

    UndoAction action;
    action.description               = std::move(label);
    action.owner                     = owner;
    const UndoManager::EditHook hook = mgr->edit_hook();
    if (!hook || !hook(e, action))
    {
        // By pointer, as the callbacks this replaces: no hook knows the figure.
        auto       ops  = std::make_shared<std::vector<ipc::SeriesOp>>(std::move(e.inverse));
        Figure*    ptr  = &fig;
        const auto flip = [ptr, ops]
        {
            std::string why;
            if (!flip_ops(*ptr, *ops, &why))
                SPECTRA_LOG_WARN("undo", "undo step does not flip: {}", why);
        };
        action.undo_fn = flip;
        action.redo_fn = flip;
        action.by_ops  = false;
    }
    mgr->push(std::move(action));
    return true;
}

bool name_nodes(Figure&                                 fig,
                std::span<const Series* const>          skip,
                const std::function<uint64_t(Figure&)>& new_id)
{
    // The figure's own IDs follow its mark and the largest it has (as
    // doc::assign_node_ids()): a removed node's ID is not given again.
    uint64_t   last = fig.node_id_mark();
    const auto note = [&last](uint64_t id)
    {
        if ((id >> doc::NODE_COUNTER_BITS) == 0)
            last = std::max(last, id);
    };
    fig.for_each_axes(
        [&](AxesBase* a)
        {
            note(a->node_id());
            for (const auto& s : a->series())
                if (s)
                    note(s->node_id());
        });
    bool       ok   = true;
    bool       gave = false;
    const auto give = [&](auto& node)
    {
        if (node.node_id() != 0)
            return;
        const uint64_t id = new_id ? new_id(fig) : ++last;
        if (id == 0)
            ok = false;
        else
        {
            node.set_node_id(id);
            gave = true;
        }
    };
    fig.for_each_axes(
        [&](AxesBase* a)
        {
            give(*a);
            for (const auto& s : a->series())
                if (s && std::ranges::find(skip, s.get()) == skip.end())
                    give(*s);
        });
    if (gave && !new_id)
        fig.set_node_id_mark(last);
    return ok;
}

bool structure_edit_ops(const DocEdit&              e,
                        std::vector<ipc::SeriesOp>& ops,
                        std::vector<ipc::SeriesOp>& inverse,
                        std::string*                why)
{
    ipc::StructureDiff diff;
    if (e.structure)
    {
        diff.leaving   = e.structure->leaving;
        diff.resampled = e.structure->resampled;
    }
    inverse.clear();
    if (!ipc::structure_ops(e.figure, e.before, ops, diff, why))
        return false;
    return ops.empty() || ipc::invert_ops(e.before, ops, inverse, why);
}

namespace
{

// The edit_structure() calls running on this thread, innermost last.  One
// inside another's change leaves the figures an enclosing one has to it (and
// tells it what it took out); it records only the others.
struct Running
{
    UndoManager*          mgr     = nullptr;
    std::vector<Figure*>* figures = nullptr;
    StructureChange*      told    = nullptr;
};
thread_local std::vector<Running> running;

// True when an edit_structure() of @p mgr running now has @p fig.
bool covered(const UndoManager* mgr, const Figure* fig)
{
    return std::ranges::any_of(
        running,
        [&](const Running& r)
        { return r.mgr == mgr && std::ranges::find(*r.figures, fig) != r.figures->end(); });
}

}   // namespace

bool edit_structure(UndoManager*                                 mgr,
                    std::span<Figure* const>                     figures,
                    std::string                                  label,
                    const std::function<void(StructureChange&)>& change,
                    const void*                                  owner)
{
    StructureChange told;
    if (!mgr)
    {
        if (change)
            change(told);
        return false;
    }

    // Each figure once that no enclosing edit_structure() has, with its
    // document and samples before the change (none when they do not fit in
    // messages: only a hook that does not need them, a window's, makes a
    // step then).
    std::vector<Figure*>             figs;
    std::vector<ipc::FigureDocument> befores;
    for (Figure* f : figures)
    {
        if (!f || std::ranges::find(figs, f) != figs.end() || covered(mgr, f))
            continue;
        auto d = ipc::capture_figure_document(*f, 0);
        figs.push_back(f);
        befores.push_back(d ? std::move(*d) : ipc::FigureDocument{});
    }
    if (change)
    {
        running.push_back({mgr, &figs, &told});
        struct Pop
        {
            ~Pop() { running.pop_back(); }
        } pop;
        change(told);
    }
    // The enclosing ones' steps need to know what left their figures.
    for (Running& r : running)
        if (r.mgr == mgr)
        {
            r.told->leaving.insert(r.told->leaving.end(), told.leaving.begin(), told.leaving.end());
            r.told->resampled.insert(r.told->resampled.end(),
                                     told.resampled.begin(),
                                     told.resampled.end());
        }
    if (figs.empty())
        return false;
    return record_structure(mgr, figs, std::move(befores), std::move(label), told, owner);
}

bool record_structure(UndoManager*                     mgr,
                      std::span<Figure* const>         figures,
                      std::vector<ipc::FigureDocument> documents,
                      std::string                      label,
                      const StructureChange&           told,
                      const void*                      owner)
{
    if (!mgr || figures.empty() || documents.size() != figures.size())
        return false;
    // The figures an enclosing edit_structure() has are in its step.
    std::vector<Figure*>             figs;
    std::vector<ipc::FigureDocument> befores;
    for (size_t i = 0; i < figures.size(); ++i)
        if (figures[i] && !covered(mgr, figures[i]))
        {
            figs.push_back(figures[i]);
            befores.push_back(std::move(documents[i]));
        }
    if (figs.empty())
        return false;

    // A step per figure: the hook's (by ID), else by pointer.
    const UndoManager::EditHook hook = mgr->edit_hook();
    std::vector<UndoAction>     parts;
    bool                        by_ops = true;
    for (size_t i = 0; i < figs.size(); ++i)
    {
        if (!figs[i])
            continue;
        DocEdit    e{*figs[i], std::move(befores[i]), {}, {}, &told};
        UndoAction part;
        part.description = label;
        part.owner       = owner;
        if (!hook || !hook(e, part))
        {
            std::vector<ipc::SeriesOp> ops;
            std::vector<ipc::SeriesOp> inverse;
            std::string                why;
            if (!name_nodes(*figs[i], told.leaving) || !structure_edit_ops(e, ops, inverse, &why))
            {
                SPECTRA_LOG_WARN("undo", "\"{}\" is not undoable: {}", label, why);
                return false;
            }
            if (ops.empty())
                continue;
            auto       held = std::make_shared<std::vector<ipc::SeriesOp>>(std::move(inverse));
            Figure*    ptr  = figs[i];
            const auto flip = [ptr, held]
            {
                std::string why;
                if (!flip_ops(*ptr, *held, &why))
                    SPECTRA_LOG_WARN("undo", "undo step does not flip: {}", why);
            };
            part.undo_fn = flip;
            part.redo_fn = flip;
            part.by_ops  = false;
        }
        if (!part.undo_fn)
            continue;   // nothing changed in this figure
        by_ops = by_ops && part.by_ops;
        parts.push_back(std::move(part));
    }
    if (parts.empty())
        return false;

    UndoAction action;
    if (parts.size() == 1)
        action = std::move(parts.front());
    else
    {
        // Each figure's flip reaches only its own figure: undo in reverse.
        auto all           = std::make_shared<std::vector<UndoAction>>(std::move(parts));
        action.description = label;
        action.owner       = owner;
        action.undo_fn     = [all]
        {
            for (auto it = all->rbegin(); it != all->rend(); ++it)
                it->undo_fn();
        };
        action.redo_fn = [all]
        {
            for (auto& part : *all)
                part.redo_fn();
        };
    }
    action.by_ops = by_ops;
    mgr->push(std::move(action));
    return true;
}

bool flip_ops(Figure&                             fig,
              std::vector<ipc::SeriesOp>&         ops,
              std::string*                        why,
              std::vector<std::unique_ptr<Axes>>* dropped)
{
    // The ops that still apply, one by one, to the figure as it is now; with
    // its samples when one removes a series (the Create that undoes it).
    const bool          removes = std::ranges::any_of(ops,
                                             [](const ipc::SeriesOp& op)
                                             { return op.kind == ipc::SeriesOp::Kind::Remove; });
    ipc::FigureDocument before;
    if (removes)
    {
        auto d = ipc::capture_figure_document(fig, 0);
        if (!d)
        {
            if (why)
                *why = "the figure's samples do not fit in messages";
            ops.clear();
            return false;
        }
        before = std::move(*d);
    }
    else
        before.doc = ipc::encode_figure_doc(fig);
    std::vector<ipc::SeriesOp> kept;
    ipc::FigureDocument        cur = before;
    for (const auto& op : ops)
        if (ipc::apply_ops(cur, std::span(&op, 1)))
            kept.push_back(op);

    std::vector<ipc::SeriesOp> inverse;
    if (!kept.empty() && !ipc::invert_ops(before, kept, inverse, why))
    {
        ops.clear();
        return false;
    }
    // They applied to the figure's own document: a refusal should not happen.
    if (!kept.empty() && !ipc::apply_ops(fig, kept, ipc::OpsMode::Strict, why, dropped))
        return false;
    ops = std::move(inverse);
    return true;
}

}   // namespace spectra
