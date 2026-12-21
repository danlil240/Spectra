#include "ui/commands/ops_undo.hpp"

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

// True when @p fig is document @p doc again: the same structure and no
// property differs.
bool is_document(const Figure& fig, std::span<const uint8_t> doc)
{
    std::vector<ipc::SeriesOp> left;
    return same_structure(doc, ipc::encode_figure_doc(fig)) && ipc::property_ops(fig, doc, left)
           && left.empty();
}

// Puts @p fig back to document @p doc when only properties differ: the ops
// from it to the figure, inverted on it.  False (with @p why) when the
// structure differs or the ops do not apply.
bool restore_document(Figure& fig, std::span<const uint8_t> doc, std::string& why)
{
    if (!same_structure(doc, ipc::encode_figure_doc(fig)))
    {
        why = "its structure changed";
        return false;
    }
    std::vector<ipc::SeriesOp> done;   // doc -> the figure
    if (!ipc::property_ops(fig, doc, done))
    {
        why = "the document does not decode";
        return false;
    }
    if (done.empty())
        return true;
    ipc::FigureDocument before;
    before.doc.assign(doc.begin(), doc.end());
    std::vector<ipc::SeriesOp> back;
    return ipc::invert_ops(before, done, back, &why)
           && ipc::apply_ops(fig, back, ipc::OpsMode::Strict, &why);
}

}   // namespace

OpsUndo::OpsUndo(Figures figures) : figures_(std::move(figures)) {}

std::shared_ptr<OpsUndo> OpsUndo::install(UndoManager& mgr, Figures figures)
{
    auto undo = std::make_shared<OpsUndo>(std::move(figures));
    mgr.set_push_hook([undo](UndoAction& action) { undo->pushed(action); });
    return undo;
}

void OpsUndo::pushed(UndoAction& action)
{
    // Any action that does not ask stays as it is, and no figure is read: it
    // may come from another thread (a plugin's).
    if (!action.as_ops || !action.undo_fn || !action.redo_fn || !figures_.ids || !figures_.figure)
        return;

    // Each figure of the window as it is after the edit (A).
    struct Seen
    {
        FigureId             id  = 0;
        Figure*              fig = nullptr;
        std::vector<uint8_t> after;
    };
    std::vector<Seen> seen;
    for (const FigureId id : figures_.ids())
        if (Figure* fig = figures_.figure(id))
            seen.push_back({id, fig, ipc::encode_figure_doc(*fig)});
    if (seen.empty())
        return;

    // Before the edit (B), by the action's own undo: the property changes
    // A -> B are its undo ops, and nothing that changed without a push.
    action.undo_fn();
    std::vector<std::shared_ptr<Step>> steps;
    bool                               ok = true;
    for (const Seen& s : seen)
    {
        if (!same_structure(s.after, ipc::encode_figure_doc(*s.fig)))
        {
            ok = false;   // structure undo stays on the callbacks
            break;
        }
        auto step = std::make_shared<Step>();
        if (!ipc::property_ops(*s.fig, s.after, step->ops))
        {
            ok = false;
            break;
        }
        if (step->ops.empty())
            continue;
        step->figure = s.id;
        steps.push_back(std::move(step));
    }
    // Back to A.  A figure redo does not give back is put back to A here, so
    // the push leaves every figure as the edit did; the action then keeps
    // its callbacks.
    action.redo_fn();
    bool back = true;
    for (const Seen& s : seen)
    {
        if (is_document(*s.fig, s.after))
            continue;
        back = false;
        std::string why;
        if (restore_document(*s.fig, s.after, why))
            SPECTRA_LOG_WARN("undo",
                             "figure {}: \"{}\" does not redo to where it was; put back, it "
                             "keeps its callbacks",
                             s.id,
                             action.description);
        else
            SPECTRA_LOG_WARN("undo",
                             "figure {}: \"{}\" does not redo to where it was and cannot be "
                             "put back: {}",
                             s.id,
                             action.description,
                             why);
    }
    if (!back || !ok || steps.empty())
        return;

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
}

}   // namespace spectra
