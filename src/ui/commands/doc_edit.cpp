#include "ui/commands/doc_edit.hpp"

#include <memory>
#include <span>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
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

bool flip_ops(Figure& fig, std::vector<ipc::SeriesOp>& ops, std::string* why)
{
    // The ops that still apply, one by one, to the figure as it is now.
    ipc::FigureDocument before;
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
    if (!kept.empty() && !ipc::apply_ops(fig, kept, ipc::OpsMode::Strict, why))
        return false;
    ops = std::move(inverse);
    return true;
}

}   // namespace spectra
