#include "ui/commands/doc_edit.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <string>
#include <unordered_map>
#include <utility>

#include "doc/doc_state.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/commands/undo_manager.hpp"

namespace spectra
{

namespace
{

// How FigureDoc buffers @p a and @p b differ beyond properties.
enum class Differs
{
    Properties,    // only properties: ipc::property_ops() sees every change
    Annotations,   // also an axes' annotation count (no op makes one)
    Structure,     // the grid, axes or series (node IDs, types, places)
};

Differs how_differs(std::span<const uint8_t> a, std::span<const uint8_t> b)
{
    const auto x = doc::decode<doc::fb::FigureDocT>(a);
    const auto y = doc::decode<doc::fb::FigureDocT>(b);
    if (!x || !y || !doc::same_structure(*x, *y))
        return Differs::Structure;
    // same_structure() checked that every axes entry is there.
    for (size_t i = 0; i < x->axes.size(); ++i)
        if (x->axes[i]->annotations.size() != y->axes[i]->annotations.size())
            return Differs::Annotations;
    return Differs::Properties;
}

}   // namespace

DataRevisions data_revisions(const Figure& fig, std::span<const Series* const> skip)
{
    DataRevisions out;
    for (const Series* s : ipc::figure_series(fig))
        if (s && s->node_id() != 0 && std::ranges::find(skip, s) == skip.end())
            out[s->node_id()] = s->data_revision();
    return out;
}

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

    std::vector<uint8_t> before = ipc::encode_figure_doc(fig);
    if (change)
        change();
    return record_edit(mgr, fig, std::move(before), std::move(label), owner);
}

void add_prop_keys(std::span<const ipc::SeriesOp> ops, PropKeys& keys)
{
    for (const ipc::SeriesOp& op : ops)
    {
        if (op.kind != ipc::SeriesOp::Kind::Set)
            continue;
        for (const uint16_t prop : op.props)
            keys.emplace(op.node, op.axes, op.series, op.annotation, prop);
    }
}

bool record_edit(UndoManager*         mgr,
                 Figure&              fig,
                 std::vector<uint8_t> before,
                 std::string          label,
                 const void*          owner,
                 const PropKeys*      only)
{
    if (!mgr || before.empty())
        return false;
    DocEdit e{fig, {}, {}, {}};
    e.before.doc = std::move(before);
    if (!ipc::property_ops(fig, e.before.doc, e.ops))
        return false;   // our own encoding: does not happen
    if (only)
    {
        // A Set op's state may hold more than its props: dropping a property
        // from props leaves it out of the op (and of its inverse).
        for (ipc::SeriesOp& op : e.ops)
            std::erase_if(
                op.props,
                [&](uint16_t prop)
                { return !only->contains({op.node, op.axes, op.series, op.annotation, prop}); });
        std::erase_if(e.ops, [](const ipc::SeriesOp& op) { return op.props.empty(); });
    }
    switch (how_differs(e.before.doc, ipc::encode_figure_doc(fig)))
    {
        case Differs::Structure:
            SPECTRA_LOG_WARN(
                "undo",
                "\"{}\" changed the figure's structure: only its property changes undo",
                label);
            break;
        case Differs::Annotations:
            // Annotations added or removed (a loaded workspace's) are no ops:
            // the step leaves them as they are.
            SPECTRA_LOG_DEBUG("undo",
                              "\"{}\" changed an axes' annotation count: not undone",
                              label);
            break;
        case Differs::Properties:
            break;
    }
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
    diff.created_samples = false;   // the inverse removes the series
    if (e.structure)
    {
        diff.leaving   = e.structure->leaving;
        diff.resampled = e.structure->resampled;
        diff.points    = e.structure->points;
    }
    inverse.clear();
    if (!ipc::structure_ops(e.figure, e.before, ops, diff, why))
        return false;
    return ops.empty()
           || (ipc::invert_ops(e.before, ops, inverse, why) && restores_samples(inverse, why));
}

bool restores_samples(std::span<const ipc::SeriesOp> inverse, std::string* why)
{
    for (const auto& op : inverse)
        if (op.kind == ipc::SeriesOp::Kind::Create && op.samples.empty())
        {
            if (why)
                *why = "the samples of series " + std::to_string(op.series)
                       + " were not kept (no keep_samples() before it went)";
            return false;
        }
    return true;
}

namespace
{

// The edit_structure() calls running on this thread, innermost last.  One
// inside another's change leaves the figures an enclosing one has to it (and
// tells it what it took out); it records only the others.
struct Running
{
    UndoManager*                      mgr     = nullptr;
    std::vector<Figure*>*             figures = nullptr;
    StructureChange*                  told    = nullptr;
    std::vector<ipc::FigureDocument>* befores = nullptr;   // per figure
    // Per figure, its series before the change in document order.
    std::vector<std::vector<const Series*>>* listed = nullptr;
};
thread_local std::vector<Running> running;

// Adds the samples @p s has now to @p d as those of its series @p k, unless
// @p d keeps that series' samples already.  False when they do not fit in
// messages.
bool store_samples(ipc::FigureDocument& d, const Series& s, size_t k)
{
    if (std::ranges::any_of(d.samples,
                            [k](const ipc::FigureSamples& b) { return b.series_index == k; }))
        return true;
    auto blocks = ipc::series_samples(s, static_cast<uint32_t>(k));
    if (blocks.empty())
        return false;
    for (auto& b : blocks)
        d.store(std::move(b));
    return true;
}

// Keeps @p s's samples in the document before of the figure of @p r that
// listed it before the change.  True when one listed it.
bool keep_in(const Running& r, const Series& s)
{
    for (size_t i = 0; i < r.figures->size() && i < r.listed->size(); ++i)
    {
        const auto& l  = (*r.listed)[i];
        const auto  it = std::ranges::find(l, &s);
        if (it == l.end())
            continue;
        if (!store_samples((*r.befores)[i], s, static_cast<size_t>(it - l.begin())))
            SPECTRA_LOG_WARN("undo",
                             "series {}: its samples do not fit in messages, its edit does not "
                             "undo",
                             s.node_id());
        return true;
    }
    return false;
}

// True when an edit_structure() of @p mgr running now has @p fig.
bool covered(const UndoManager* mgr, const Figure* fig)
{
    return std::ranges::any_of(
        running,
        [&](const Running& r)
        { return r.mgr == mgr && std::ranges::find(*r.figures, fig) != r.figures->end(); });
}

}   // namespace

void keep_samples(const Series& series)
{
    for (auto it = running.rbegin(); it != running.rend(); ++it)
        if (it->listed && keep_in(*it, series))
            return;
}

void keep_points(const Series& series, size_t first, size_t count)
{
    auto data = first <= std::numeric_limits<uint32_t>::max()
                    ? doc::encode_points(series, first, count)
                    : std::vector<uint8_t>{};
    if (data.empty())
        return keep_samples(series);
    for (auto it = running.rbegin(); it != running.rend(); ++it)
        for (size_t i = 0; it->listed && i < it->listed->size(); ++i)
        {
            if (std::ranges::find((*it->listed)[i], &series) == (*it->listed)[i].end())
                continue;
            auto& points = (*it->befores)[i].points;
            // Kept already: as they were before the change.
            if (std::ranges::none_of(points,
                                     [&](const ipc::FigurePoints& p) {
                                         return p.series == series.node_id() && p.first == first
                                                && doc::points_in(p.data) == count;
                                     }))
                points.push_back({series.node_id(), static_cast<uint32_t>(first), std::move(data)});
            return;
        }
}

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
    // document before the change: no samples but those the change names
    // (keep_samples() during it, `leaving` after it).
    std::vector<Figure*>                    figs;
    std::vector<ipc::FigureDocument>        befores;
    std::vector<std::vector<const Series*>> listed;
    std::vector<DataRevisions>              revisions;
    // Every series of them with its node ID and axes before the change.
    using Where = std::pair<uint64_t, const AxesBase*>;
    std::unordered_map<const Series*, Where> was;
    for (Figure* f : figures)
    {
        if (!f || std::ranges::find(figs, f) != figs.end() || covered(mgr, f))
            continue;
        ipc::FigureDocument d;
        d.doc = ipc::encode_figure_doc(*f);   // names every node first
        figs.push_back(f);
        befores.push_back(std::move(d));
        listed.push_back(ipc::figure_series(*f));
        revisions.push_back(data_revisions(*f));
        f->for_each_axes(
            [&](AxesBase* a)
            {
                for (const auto& s : a->series())
                    if (s)
                        was.emplace(s.get(), Where{s->node_id(), a});
            });
    }
    if (change)
    {
        running.push_back({mgr, &figs, &told, &befores, &listed});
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
            r.told->points.insert(r.told->points.end(), told.points.begin(), told.points.end());
        }
    if (figs.empty())
        return false;
    // The leaving series are still there, their samples as before.
    const Running self{mgr, &figs, &told, &befores, &listed};
    for (const Series* s : told.leaving)
        if (s)
            keep_in(self, *s);
    // So is a series that changed axes: its ops may be a Remove and a Create
    // (its old axes goes in a Layout between them), whose undo needs them.
    // Matched by node ID too: another series may be at a destroyed one's
    // address.
    for (Figure* f : figs)
        f->for_each_axes(
            [&](AxesBase* a)
            {
                for (const auto& s : a->series())
                    if (const auto it = was.find(s.get());
                        s && it != was.end() && it->second.first == s->node_id()
                        && it->second.first != 0 && it->second.second != a)
                        keep_in(self, *s);
            });
    return record_structure(mgr,
                            figs,
                            std::move(befores),
                            std::move(label),
                            told,
                            owner,
                            std::move(revisions));
}

bool record_structure(UndoManager*                     mgr,
                      std::span<Figure* const>         figures,
                      std::vector<ipc::FigureDocument> documents,
                      std::string                      label,
                      const StructureChange&           told,
                      const void*                      owner,
                      std::vector<DataRevisions>       revisions)
{
    if (!mgr || figures.empty() || documents.size() != figures.size())
        return false;
    revisions.resize(figures.size());
    // The figures an enclosing edit_structure() has are in its step.
    std::vector<Figure*>             figs;
    std::vector<ipc::FigureDocument> befores;
    std::vector<DataRevisions>       there;
    for (size_t i = 0; i < figures.size(); ++i)
        if (figures[i] && !covered(mgr, figures[i]))
        {
            there.push_back(std::move(revisions[i]));
            figs.push_back(figures[i]);
            befores.push_back(std::move(documents[i]));
        }
    if (figs.empty())
        return false;

    // A step per figure: the hook's (by ID), else by pointer.
    const UndoManager::EditHook hook = mgr->edit_hook();
    // No step after all: what the hook kept for the figures before (a
    // window's queued ops) must not go into the next step.
    const auto drop = [&]
    {
        if (!hook)
            return;
        DocEdit d{*figs.front(), {}, {}, {}, &told};
        d.dropped = true;
        UndoAction none;
        hook(d, none);
    };
    std::vector<UndoAction> parts;
    bool                    by_ops = true;
    for (size_t i = 0; i < figs.size(); ++i)
    {
        if (!figs[i])
            continue;
        DocEdit e{*figs[i], std::move(befores[i]), {}, {}, &told};
        e.revisions = std::move(there[i]);
        UndoAction part;
        part.description = label;
        part.owner       = owner;
        if (!hook || !hook(e, part))
        {
            if (e.refused)
            {
                // The hook has the figure (it logged why): no step by pointer.
                drop();
                return false;
            }
            std::vector<ipc::SeriesOp> ops;
            std::vector<ipc::SeriesOp> inverse;
            std::string                why;
            if (!name_nodes(*figs[i], told.leaving) || !structure_edit_ops(e, ops, inverse, &why))
            {
                SPECTRA_LOG_WARN("undo", "\"{}\" is not undoable: {}", label, why);
                drop();
                return false;
            }
            if (ops.empty())
                continue;
            struct Held
            {
                std::vector<ipc::SeriesOp> ops;
                std::atomic<size_t>        bytes = 0;
                StepRevisions              revisions;
            };
            auto held       = std::make_shared<Held>();
            held->ops       = std::move(inverse);
            held->bytes     = ipc::ops_bytes(held->ops);
            held->revisions = {data_revisions(*figs[i], told.leaving), std::move(e.revisions)};
            Figure*    ptr  = figs[i];
            const auto flip = [ptr, held]
            {
                std::string why;
                if (!flip_ops(*ptr, held->ops, &why, nullptr, &held->revisions))
                    SPECTRA_LOG_WARN("undo", "undo step does not flip: {}", why);
                held->bytes = ipc::ops_bytes(held->ops);
            };
            part.undo_fn = flip;
            part.redo_fn = flip;
            part.bytes   = [held] { return held->bytes.load(); };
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
        action.bytes = [all]
        {
            size_t n = 0;
            for (const auto& part : *all)
                n += part.bytes ? part.bytes() : 0;
            return n;
        };
    }
    action.by_ops = by_ops;
    mgr->push(std::move(action));
    return true;
}

namespace
{

// The series whose samples flipping @p ops needs whole: all with a Remove,
// Samples or Points op but those whose only such ops rewrite points, each
// range once or apart from the others.
std::set<uint64_t> resampled_series(std::span<const ipc::SeriesOp> ops)
{
    std::set<uint64_t>                                           whole;
    std::map<uint64_t, std::vector<std::pair<uint64_t, size_t>>> ranges;
    for (const auto& op : ops)
    {
        if (op.kind == ipc::SeriesOp::Kind::Remove || op.kind == ipc::SeriesOp::Kind::Samples
            || op.kind == ipc::SeriesOp::Kind::Create)
            whole.insert(op.series);
        if (op.kind != ipc::SeriesOp::Kind::Points || op.samples.empty())
            continue;
        const size_t n    = doc::points_in(op.samples.front()).value_or(0);
        auto&        mine = ranges[op.series];
        for (const auto& [first, count] : mine)
            if (op.index < first + count && first < op.index + n)
                whole.insert(op.series);
        mine.emplace_back(op.index, n);
    }
    return whole;
}

}   // namespace

namespace
{

// After a flip of @p ops: the data revisions of @p fig's series, which had
// @p was before it (see flip_ops()).
void restore_revisions(Figure&                        fig,
                       const DataRevisions&           was,
                       std::span<const ipc::SeriesOp> ops,
                       const StepRevisions*           step)
{
    std::set<uint64_t> resampled;
    for (const auto& op : ops)
        if (op.kind == ipc::SeriesOp::Kind::Remove || op.kind == ipc::SeriesOp::Kind::Create
            || op.kind == ipc::SeriesOp::Kind::Samples || op.kind == ipc::SeriesOp::Kind::Points)
            resampled.insert(op.series);
    const auto find = [](const DataRevisions& r, uint64_t id) -> std::optional<uint64_t>
    {
        const auto it = r.find(id);
        return it == r.end() ? std::nullopt : std::optional(it->second);
    };
    fig.for_each_axes(
        [&](AxesBase* a)
        {
            for (const auto& s : a->series())
            {
                if (!s)
                    continue;
                const uint64_t id    = s->node_id();
                const auto     had   = find(was, id);
                const auto     there = step ? find(step->there, id) : std::nullopt;
                if (there && had == find(step->here, id))
                    s->restore_data_revision(*there);
                else if (had && !resampled.contains(id))
                    s->restore_data_revision(*had);
            }
        });
}

}   // namespace

bool points_alone(std::span<const ipc::SeriesOp> ops)
{
    return resampled_series(ops).empty();
}

bool keep_op_points(const Figure& fig, const ipc::SeriesOp& op, ipc::FigureDocument& before)
{
    const auto listed = ipc::figure_series(fig);
    const auto s      = std::ranges::find(listed, op.series, &Series::node_id);
    const auto n      = op.samples.empty() ? std::nullopt : doc::points_in(op.samples.front());
    if (s == listed.end() || !n)
        return false;
    auto points = doc::encode_points(**s, op.index, *n);
    if (points.empty())
        return false;
    before.points.push_back({op.series, op.index, std::move(points)});
    return true;
}

bool flip_ops(Figure&                                 fig,
              std::vector<ipc::SeriesOp>&             ops,
              std::string*                            why,
              std::vector<std::unique_ptr<AxesBase>>* dropped,
              StepRevisions*                          revisions)
{
    // The ops that still apply, one by one, to the figure as it is now; with
    // the samples of the series whose inverse needs them: one a Remove takes
    // out (the Create that undoes it), a Samples' or a Points'.
    ipc::follow_points(fig, ops);
    ipc::FigureDocument before;
    before.doc        = ipc::encode_figure_doc(fig);
    const auto listed = ipc::figure_series(fig);
    const auto whole  = resampled_series(ops);
    // Points ops on points the series does not have now.
    std::set<const ipc::SeriesOp*> past;
    for (const auto& op : ops)
    {
        if (op.kind != ipc::SeriesOp::Kind::Remove && op.kind != ipc::SeriesOp::Kind::Samples
            && op.kind != ipc::SeriesOp::Kind::Points)
            continue;
        if (!whole.count(op.series))
        {
            // Only its points: no copy of the rest of the series.
            if (!keep_op_points(fig, op, before))
                past.insert(&op);
            continue;
        }
        for (size_t k = 0; k < listed.size(); ++k)
            if (listed[k]->node_id() == op.series)
            {
                if (!store_samples(before, *listed[k], k))
                {
                    if (why)
                        *why = "the samples of series " + std::to_string(op.series)
                               + " do not fit in messages";
                    ops.clear();
                    return false;
                }
                break;
            }
    }
    // The ops can hold all samples of large series: they are copied only when
    // some do not apply, and no copy stays longer than it is needed.
    std::vector<ipc::SeriesOp> some;
    bool                       all = true;
    {
        ipc::FigureDocument cur = before;
        for (size_t i = 0; i < ops.size(); ++i)
        {
            const auto& op     = ops[i];
            std::string reason = "the points are not there any more";
            const bool  applies =
                !past.count(&op) && ipc::apply_ops(cur, std::span(&op, 1), &reason);
            if (!applies && op.kind == ipc::SeriesOp::Kind::Points)
                SPECTRA_LOG_WARN("undo", "a point edit does not undo: {}", reason);
            if (!applies && all)
                some.assign(ops.begin(), ops.begin() + static_cast<std::ptrdiff_t>(i));
            all = all && applies;
            if (applies && !all)
                some.push_back(op);
        }
    }
    const std::vector<ipc::SeriesOp>& kept = all ? ops : some;

    std::vector<ipc::SeriesOp> inverse;
    if (!kept.empty() && !ipc::invert_ops(before, kept, inverse, why))
    {
        ops.clear();
        return false;
    }
    before            = {};
    DataRevisions was = data_revisions(fig);
    // They applied to the figure's own document: a refusal should not happen.
    if (!kept.empty() && !ipc::apply_ops(fig, kept, ipc::OpsMode::Strict, why, dropped))
        return false;
    restore_revisions(fig, was, kept, kept.size() == ops.size() ? revisions : nullptr);
    if (revisions)
        *revisions = {data_revisions(fig), std::move(was)};
    ops = std::move(inverse);
    return true;
}

}   // namespace spectra
