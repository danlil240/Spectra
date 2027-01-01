#include "series_ops.hpp"

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
#include <utility>

#include "core/data_binding.hpp"
#include "core/figure_lookup.hpp"
#include "core/mathtext.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/input/selection_context.hpp"
#include "ui/overlay/visibility_refit.hpp"

namespace spectra::series_ops
{

bool figure_owns_axes(Figure& fig, const AxesBase* axes)
{
    if (!axes)
        return false;
    for (auto& ax : fig.axes_mut())
    {
        // A twinx() twin (right Y axis) belongs to its host's figure.
        if (ax
            && (static_cast<const AxesBase*>(ax.get()) == axes
                || (ax->twin() && static_cast<const AxesBase*>(ax->twin()) == axes)))
            return true;
    }
    for (auto& ab : fig.all_axes_mut())
        if (ab.get() == axes)
            return true;
    return false;
}

bool axes_owns_series(const AxesBase& axes, const Series* series)
{
    if (!series)
        return false;
    for (const auto& s : axes.series())
        if (s.get() == series)
            return true;
    return false;
}

AxesBase* resolve(const Host& host, const AxesRef& ref)
{
    if (!ref.axes || !host.figure)
        return nullptr;
    Figure* fig = host.figure(ref.figure);
    if (!fig || !figure_owns_axes(*fig, ref.axes))
        return nullptr;
    return ref.axes;
}

AxesRef find_axes(const Host& host, const AxesBase* axes)
{
    if (!axes || !host.figure_ids || !host.figure)
        return {};
    for (FigureId id : host.figure_ids())
    {
        Figure* fig = host.figure(id);
        if (fig && figure_owns_axes(*fig, axes))
            return {id, const_cast<AxesBase*>(axes)};
    }
    return {};
}

bool can_snapshot(const Series& series)
{
    return dynamic_cast<const LineSeries*>(&series) || dynamic_cast<const ScatterSeries*>(&series)
           || dynamic_cast<const LineSeries3D*>(&series)
           || dynamic_cast<const ScatterSeries3D*>(&series)
           || dynamic_cast<const BarSeries*>(&series)
           || dynamic_cast<const HistogramSeries*>(&series)
           || dynamic_cast<const StateSeries*>(&series);
}

std::vector<SeriesRef> live_selection(const Host& host, const ui::SelectionContext& sel)
{
    std::vector<SeriesRef> out;
    if (sel.type != ui::SelectionType::Series)
        return out;
    auto consider = [&](Series* series, AxesBase* axes_base, Axes* axes)
    {
        if (!series)
            return;
        const AxesBase* owner = axes_base ? axes_base : static_cast<AxesBase*>(axes);
        const AxesRef   ref   = find_axes(host, owner);
        // The owner is alive: only now may it be read.
        if (!ref.axes || !axes_owns_series(*ref.axes, series))
            return;
        for (const SeriesRef& have : out)
            if (have.series == series)
                return;
        out.push_back({ref, series});
    };
    for (const auto& e : sel.selected_series)
        consider(e.series, e.axes_base, e.axes);
    if (out.empty())
        consider(sel.series, sel.axes_base, sel.axes);
    return out;
}

namespace
{

// The figure's plots in order, each with its right Y axis after it.
std::vector<AxesBase*> all_axes_of(Figure& fig)
{
    std::vector<AxesBase*> out;
    for (auto& ax : fig.axes_mut())
        if (ax)
        {
            out.push_back(ax.get());
            if (ax->twin())
                out.push_back(ax->twin());
        }
    for (auto& ab : fig.all_axes_mut())
        if (ab && std::find(out.begin(), out.end(), ab.get()) == out.end())
            out.push_back(ab.get());
    return out;
}

}   // namespace

Series* next_series(Figure& fig, const Series* current, const AxesBase* start, bool back)
{
    std::vector<Series*> list;
    size_t               from = 0;   // the series of `start` are list[from, to)
    size_t               to   = 0;
    const auto*          a2   = dynamic_cast<const Axes*>(start);
    for (AxesBase* axes : all_axes_of(fig))
    {
        const size_t before = list.size();
        for (auto& s : axes->series_mut())
            if (s && s->visible())
                list.push_back(s.get());
        if (axes == start)
            from = before;
        if (axes == start || (a2 && a2->twin() && axes == a2->twin()))
            to = list.size();
    }
    if (list.empty())
        return nullptr;
    const size_t n = list.size();
    if (const auto at = std::find(list.begin(), list.end(), current); at != list.end())
        return list[(static_cast<size_t>(at - list.begin()) + (back ? n - 1 : 1)) % n];
    if (from == to)
        return back ? list.back() : list.front();
    return list[back ? to - 1 : from];
}

AxesBase* paste_target(Figure&                          fig,
                       const ui::SelectionContext&      sel,
                       std::initializer_list<AxesBase*> then)
{
    if (sel.figure == &fig
        && (sel.type == ui::SelectionType::Series || sel.type == ui::SelectionType::Axes))
    {
        AxesBase* wanted =
            sel.axes_base.get() ? sel.axes_base.get() : static_cast<AxesBase*>(sel.axes.get());
        if (figure_owns_axes(fig, wanted))
            return wanted;
    }
    for (AxesBase* axes : then)
        if (figure_owns_axes(fig, axes))
            return axes;
    return first_axes(fig);
}

std::vector<const Series*> series_of_plot(const AxesBase& axes)
{
    std::vector<const Series*> out;
    const auto                 add = [&out](const AxesBase* a)
    {
        if (a)
            for (const auto& s : a->series())
                if (s)
                    out.push_back(s.get());
    };
    add(&axes);
    if (const auto* a2 = dynamic_cast<const Axes*>(&axes))
    {
        add(a2->twin());
        add(a2->twin_host());
    }
    return out;
}

int unused_color_slot(const std::vector<const Series*>& series)
{
    int slot = 0;
    while (std::any_of(series.begin(),
                       series.end(),
                       [&](const Series* s) { return s->auto_color_index() == slot; }))
        ++slot;
    return slot;
}

namespace
{

// "a (2)" for "a", the first number none of @p series has.
std::string numbered_name(const std::string& name, const std::vector<const Series*>& series)
{
    std::string base = name;
    // One that has a number already gets another, not a second one.
    if (const size_t open = name.rfind(" (");
        open != std::string::npos && open > 0 && name.back() == ')' && open + 3 < name.size()
        && std::all_of(name.begin() + static_cast<ptrdiff_t>(open) + 2,
                       name.end() - 1,
                       [](unsigned char c) { return std::isdigit(c) != 0; }))
        base = name.substr(0, open);
    for (int n = 2;; ++n)
    {
        std::string out = base + " (" + std::to_string(n) + ")";
        if (std::none_of(series.begin(),
                         series.end(),
                         [&](const Series* s) { return s->label() == out; }))
            return out;
    }
}

// Gives a series about to join @p plot a colour of its own when the plot has its
// automatic colour, and a @p copy with a name of the plot a number, and a colour
// when that series looks the same.
void make_distinct(SeriesSnapshot& snap, const std::vector<const Series*>& plot, bool copy)
{
    const auto same_name = [&](const Series* s)
    { return copy && !snap.label.empty() && s->label() == snap.label; };
    const auto same_color = [&](const Series* s)
    {
        if (snap.auto_color_index >= 0)
            return s->auto_color_index() == snap.auto_color_index;
        const Color& c = s->color();
        return same_name(s) && c.r == snap.color.r && c.g == snap.color.g && c.b == snap.color.b;
    };
    const bool numbered = std::any_of(plot.begin(), plot.end(), same_name);
    if (std::any_of(plot.begin(), plot.end(), same_color))
        snap.auto_color_index = unused_color_slot(plot);
    if (numbered)
        snap.label = numbered_name(snap.label, plot);
}

// One series of an operation.  `cell->live` is its current incarnation
// (nullptr while it is removed); `snap` restores it.
struct Item
{
    AxesRef                     owner;
    SeriesSnapshot              snap;
    std::shared_ptr<SeriesCell> cell = std::make_shared<SeriesCell>();
    // Position in the owner's series list (legend order): recorded when the
    // series is removed, restored when it is created again, so undo puts a
    // moved, cut or deleted series back where it was (X2) and a replacement
    // takes the place of the series it replaces.  It is the position in the
    // list before the step removed anything; restoring lowest first puts
    // every item back at it.  NO_PLACE (a new series): appended.
    static constexpr size_t NO_PLACE = static_cast<size_t>(-1);
    size_t                  index    = NO_PLACE;
    // The series' node ID, recorded when it is removed: the series created
    // again takes it, so it is the same node to a backend and in a file.
    uint64_t node_id = 0;
};

}   // namespace

// The cell of a live series: the one an earlier step made for it, or a new one.
std::shared_ptr<SeriesCell> cell_of(const Host& host, Series* series)
{
    if (host.cells)
    {
        if (auto it = host.cells->find(series); it != host.cells->end())
        {
            if (auto cell = it->second.lock(); cell && cell->live == series)
                return cell;
        }
    }
    auto cell  = std::make_shared<SeriesCell>();
    cell->live = series;
    if (host.cells)
        (*host.cells)[series] = cell;
    return cell;
}

namespace
{

void set_live(const Host& host, const std::shared_ptr<SeriesCell>& cell, Series* series)
{
    if (host.cells)
    {
        if (cell->live)
            host.cells->erase(cell->live);
        if (series)
            (*host.cells)[series] = cell;
        // Forget cells no undo step holds any more.
        if (host.cells->size() > 4096)
            std::erase_if(*host.cells, [](const auto& kv) { return kv.second.expired(); });
    }
    cell->live = series;
}

struct Transaction
{
    Host              host;
    std::vector<Item> items;
    // Both halves of a move between axes of one figure (Host::removed, added).
    bool move = false;
    // The items join other series: make_distinct(), as copies or not.
    enum class Joins
    {
        No,
        Moved,
        Copied
    } joins = Joins::No;
};

// Series a step has removed but that are still in their axes until the
// host's deferred removal runs (end of the frame): positions do not count
// them.
using Pending = std::vector<const Series*>;

std::optional<size_t> index_in(const AxesBase& axes, const Series* series)
{
    const auto& list = axes.series();
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].get() == series)
            return i;
    return std::nullopt;
}

void fit_after_add(AxesBase& axes, bool was_empty, const ui::AutoFitState& before)
{
    if (auto* ax = dynamic_cast<Axes*>(&axes))
    {
        if (was_empty)
            ax->auto_fit();
        else
            ui::reapply_auto_fit(*ax, before);
    }
    else if (was_empty)
    {
        axes.auto_fit();
    }
}

// Where an item recorded at `index` goes in `axes` now: past `index` series,
// not counting the ones pending removal (and `made` itself, which was just
// appended).
size_t raw_position(const AxesBase& axes, size_t index, const Series* made, const Pending& pending)
{
    const auto& list = axes.series();
    if (index == Item::NO_PLACE)
        return list.size();
    size_t kept = 0;
    for (size_t i = 0; i < list.size(); ++i)
    {
        const Series* s = list[i].get();
        if (s == made || std::find(pending.begin(), pending.end(), s) != pending.end())
            continue;
        if (kept == index)
            return i;
        ++kept;
    }
    return list.size();
}

// The place of @p made among @p axes' series, not counting @p pending (the
// series this step removes, still listed until the end of the frame).
size_t place_without(const AxesBase& axes, const Series* made, const Pending& pending)
{
    size_t place = 0;
    for (const auto& s : axes.series())
    {
        if (s.get() == made)
            break;
        if (std::find(pending.begin(), pending.end(), s.get()) == pending.end())
            ++place;
    }
    return place;
}

// How a pasted curve was computed, for the figure that @p to is in; "" when the one it was
// taken from is not open any more.
std::string computed_from_on(const Host& host, const AxesRef& to, const SeriesSnapshot& snap)
{
    const Figure* target = host.figure ? host.figure(to.figure) : nullptr;
    if (!target)
        return {};
    if (spectra::find_axes(*target, snap.axes))
        return snap.computed_from;
    for (const FigureId id : host.figure_ids ? host.figure_ids() : std::vector<FigureId>{})
        if (const Figure* from = host.figure(id); from && spectra::find_axes(*from, snap.axes))
            return computed_from_in(snap.computed_from, *from, *target);
    return {};
}

// Create every item that is not there, each at its recorded place: lowest
// place first, so every place counts the series restored before it.
void make_present(Transaction& t, const Pending& pending = {})
{
    std::vector<Item*> order;
    order.reserve(t.items.size());
    for (Item& it : t.items)
        order.push_back(&it);
    std::stable_sort(order.begin(),
                     order.end(),
                     [](const Item* a, const Item* b) { return a->index < b->index; });
    for (Item* itp : order)
    {
        Item& it = *itp;
        if (it.cell->live)
            continue;
        AxesBase* axes = resolve(t.host, it.owner);
        if (!axes)
            continue;
        const bool             was_empty = axes->series().empty();
        const auto*            ax2d      = dynamic_cast<Axes*>(axes);
        const ui::AutoFitState before =
            ax2d ? ui::capture_auto_fit_state(*ax2d) : ui::AutoFitState{};
        if (t.joins != Transaction::Joins::No)
        {
            auto plot = series_of_plot(*axes);
            std::erase_if(plot,
                          [&](const Series* s) {
                              return std::find(pending.begin(), pending.end(), s) != pending.end();
                          });
            make_distinct(it.snap, plot, t.joins == Transaction::Joins::Copied);
        }
        if (!it.snap.computed_from.empty())
            it.snap.computed_from = computed_from_on(t.host, it.owner, it.snap);
        Series* made = SeriesClipboard::paste_to(*axes, it.snap);
        if (made)
        {
            if (const auto at = index_in(*axes, made))
            {
                size_t to = raw_position(*axes, it.index, made, pending);
                if (to > *at)
                    --to;   // `made` leaves its slot first
                if (to < *at)
                    axes->move_series(*at, to);
            }
            made->set_node_id(it.node_id);
            set_live(t.host, it.cell, made);
            fit_after_add(*axes, was_empty, before);
            if (t.host.added)
                t.host.added(*axes, *made, t.move, place_without(*axes, made, pending));
        }
    }
}

// Remove every item that is there, keeping its latest data and style.
// Returns the removed series that the host has not taken out yet (deferred).
Pending make_absent(Transaction& t)
{
    // Places first, all against the list before this step: a host that
    // removes at once would otherwise shift the later ones.
    for (Item& it : t.items)
    {
        AxesBase* axes = it.cell->live ? resolve(t.host, it.owner) : nullptr;
        if (axes)
            if (const auto at = index_in(*axes, it.cell->live))
                it.index = *at;
    }

    Pending pending;
    for (Item& it : t.items)
    {
        if (!it.cell->live)
            continue;
        AxesBase* axes = resolve(t.host, it.owner);
        Series*   live = it.cell->live;
        set_live(t.host, it.cell, nullptr);
        if (!axes || !axes_owns_series(*axes, live))
            continue;
        it.snap    = SeriesClipboard::snapshot(*live);
        it.node_id = live->node_id();
        // The undo step's Create needs its samples (the step's
        // edit_structure() keeps only those it is told of).
        keep_samples(*live);
        if (t.host.removed)
            t.host.removed(*axes, *live, t.move);
        // Hidden first: an auto-fitted view re-fits to what remains even
        // though the removal itself is deferred to the end of the frame.
        ui::change_visibility_refit(axes, [&]() { live->visible(false); });
        if (t.host.remove)
            t.host.remove(axes, live);
        if (axes_owns_series(*axes, live))
            pending.push_back(live);
    }
    return pending;
}

// The open figures of @p ids, once each.
std::vector<Figure*> figures_of(const Host& host, const std::vector<FigureId>& ids)
{
    std::vector<Figure*> out;
    for (FigureId id : ids)
    {
        Figure* fig = host.figure ? host.figure(id) : nullptr;
        if (fig && std::find(out.begin(), out.end(), fig) == out.end())
            out.push_back(fig);
    }
    return out;
}

// The figures of a transaction's items, and @p also.
std::vector<FigureId> figure_ids_of(const Transaction& t, FigureId also = INVALID_FIGURE_ID)
{
    std::vector<FigureId> ids;
    for (const Item& it : t.items)
        ids.push_back(it.owner.figure);
    if (also != INVALID_FIGURE_ID)
        ids.push_back(also);
    return ids;
}

// The undo step (edit_structure()) of series just put into their axes, the
// figures' documents now without them before.  Returns the number recorded.
size_t record_new(const Host&                   host,
                  const std::vector<SeriesRef>& made,
                  const std::string&            description)
{
    if (!host.undo || made.empty())
        return 0;
    std::vector<FigureId> ids;
    for (const SeriesRef& ref : made)
        ids.push_back(ref.owner.figure);
    const std::vector<Figure*>       figs = figures_of(host, ids);
    std::vector<ipc::FigureDocument> befores;
    for (Figure* fig : figs)
    {
        // Encoded, every node has an ID (a window's host named its own).  No
        // samples: the step's ops are Creates, undone by Removes.
        ipc::FigureDocument d;
        d.doc = ipc::encode_figure_doc(*fig);
        std::vector<ipc::SeriesOp> removes;
        for (const SeriesRef& ref : made)
            if (host.figure(ref.owner.figure) == fig)
            {
                ipc::SeriesOp op;
                op.kind   = ipc::SeriesOp::Kind::Remove;
                op.series = ref.series->node_id();
                removes.push_back(std::move(op));
            }
        if (!ipc::apply_ops(d, removes))
            return 0;
        befores.push_back(std::move(d));
    }
    return record_structure(host.undo, figs, std::move(befores), description) ? made.size() : 0;
}

// The live series of @p series, to be taken out.  Out of the document any type
// can go and come back (its samples are kept as they are); only one that is
// created elsewhere again has to be one a snapshot can hold.
std::shared_ptr<Transaction> removal_of(const Host&                   host,
                                        const std::vector<SeriesRef>& series,
                                        bool                          any_type = false)
{
    auto t  = std::make_shared<Transaction>();
    t->host = host;
    for (const SeriesRef& ref : series)
    {
        AxesBase* axes = resolve(host, ref.owner);
        if (!axes || !axes_owns_series(*axes, ref.series)
            || (!any_type && !can_snapshot(*ref.series)))
            continue;
        Item it;
        it.owner = ref.owner;
        it.cell  = cell_of(host, ref.series);
        t->items.push_back(std::move(it));
    }
    return t;
}

}   // namespace

std::vector<Series*> add_series(const Host&                        host,
                                const AxesRef&                     target,
                                const std::vector<SeriesSnapshot>& snaps,
                                const std::string&                 description)
{
    std::vector<Series*> created;
    if (snaps.empty() || !resolve(host, target))
        return created;
    auto t   = std::make_shared<Transaction>();
    t->host  = host;
    t->joins = Transaction::Joins::Copied;
    for (const SeriesSnapshot& snap : snaps)
    {
        Item it;
        it.owner = target;
        it.snap  = snap;
        t->items.push_back(std::move(it));
    }
    const std::vector<Figure*> figs = figures_of(host, {target.figure});
    edit_structure(host.undo, figs, description, [&](StructureChange&) { make_present(*t); });
    for (const Item& it : t->items)
        if (it.cell->live)
            created.push_back(it.cell->live);
    return created;
}

void record_added(const Host&                 host,
                  const AxesRef&              owner,
                  const std::vector<Series*>& created,
                  const std::string&          description)
{
    AxesBase* axes = resolve(host, owner);
    if (!axes)
        return;
    std::vector<SeriesRef> made;
    for (Series* s : created)
    {
        if (!axes_owns_series(*axes, s))
            continue;
        // Every new series reaches the figure's other copies, and the step.
        if (host.added)
            host.added(*axes, *s, false, place_without(*axes, s, {}));
        made.push_back({owner, s});
    }
    record_new(host, made, description);
}

size_t remove_series(const Host&                   host,
                     const std::vector<SeriesRef>& series,
                     const std::string&            description)
{
    auto t = removal_of(host, series, true);
    if (t->items.empty())
        return 0;
    const size_t               n    = t->items.size();
    const std::vector<Figure*> figs = figures_of(host, figure_ids_of(*t));
    edit_structure(host.undo,
                   figs,
                   description,
                   [&](StructureChange& c)
                   {
                       const Pending pending = make_absent(*t);
                       c.leaving.insert(c.leaving.end(), pending.begin(), pending.end());
                   });
    return n;
}

bool change_visibility(const Host&                  host,
                       AxesBase*                    owner,
                       std::string                  label,
                       const std::function<void()>& change)
{
    const AxesRef r   = find_axes(host, owner);
    Figure*       fig = r.axes && host.figure ? host.figure(r.figure) : nullptr;
    if (!fig)
    {
        ui::change_visibility_refit(owner, change);
        return false;
    }
    return edit(host.undo,
                *fig,
                std::move(label),
                [&]() { ui::change_visibility_refit(owner, change); });
}

bool set_visible(const Host&                 host,
                 Figure&                     fig,
                 const std::vector<Series*>& series,
                 bool                        visible,
                 std::string                 label)
{
    std::vector<AxesBase*> axes;
    fig.for_each_axes(
        [&](AxesBase* ax)
        {
            if (std::ranges::any_of(series, [&](Series* s) { return axes_owns_series(*ax, s); }))
                axes.push_back(ax);
        });
    const auto change = [&]
    {
        ui::change_visibility_refit(axes,
                                    [&]
                                    {
                                        for (Series* s : series)
                                            s->visible(visible);
                                    });
    };
    return edit(host.undo, fig, std::move(label), change);
}

std::vector<Series*> replace_series(const Host&                     host,
                                    const std::vector<Replacement>& replacements,
                                    const std::string&              description)
{
    std::vector<Series*> created;
    auto                 removed = std::make_shared<Transaction>();
    auto                 added   = std::make_shared<Transaction>();
    removed->host = added->host = host;
    for (const Replacement& r : replacements)
    {
        AxesBase* axes = resolve(host, r.series.owner);
        if (!axes || !axes_owns_series(*axes, r.series.series) || !can_snapshot(*r.series.series))
            continue;
        Item old;
        old.owner = r.series.owner;
        old.cell  = cell_of(host, r.series.series);
        removed->items.push_back(std::move(old));
        Item made;
        made.owner = r.series.owner;
        made.snap  = r.with;
        added->items.push_back(std::move(made));
    }
    if (removed->items.empty())
        return created;
    const std::vector<Figure*> figs = figures_of(host, figure_ids_of(*removed));
    edit_structure(host.undo,
                   figs,
                   description,
                   [&](StructureChange& c)
                   {
                       const Pending pending = make_absent(*removed);
                       for (size_t k = 0; k < added->items.size(); ++k)
                       {
                           // A replacement takes the place and node ID of the
                           // series it replaces.
                           added->items[k].index   = removed->items[k].index;
                           added->items[k].node_id = removed->items[k].node_id;
                       }
                       make_present(*added, pending);
                       c.leaving.insert(c.leaving.end(), pending.begin(), pending.end());
                   });
    for (const Item& it : added->items)
        if (it.cell->live)
            created.push_back(it.cell->live);
    return created;
}

size_t transfer_series(const Host&                   host,
                       const std::vector<SeriesRef>& series,
                       const AxesRef&                target,
                       bool                          copy,
                       const std::string&            description)
{
    if (!resolve(host, target))
        return 0;
    auto source = removal_of(host, series);
    if (source->items.empty())
        return 0;
    auto added   = std::make_shared<Transaction>();
    added->host  = host;
    added->joins = copy ? Transaction::Joins::Copied : Transaction::Joins::Moved;
    for (const Item& src : source->items)
    {
        Item it;
        it.owner = target;
        it.snap  = SeriesClipboard::snapshot(*src.cell->live);
        // Moved within its figure, a series stays the same node; moved to
        // another figure, or copied, it is a new one there.
        if (!copy && src.owner.figure == target.figure)
            it.node_id = src.cell->live->node_id();
        added->items.push_back(std::move(it));
    }
    if (!copy)
    {
        bool one_figure = true;
        for (const Item& src : source->items)
            one_figure = one_figure && src.owner.figure == target.figure;
        source->move = added->move = one_figure;
    }
    const std::vector<Figure*> figs = figures_of(host, figure_ids_of(*source, target.figure));
    edit_structure(host.undo,
                   figs,
                   description,
                   [&](StructureChange& c)
                   {
                       Pending pending;
                       if (!copy)
                           pending = make_absent(*source);
                       make_present(*added, pending);
                       c.leaving.insert(c.leaving.end(), pending.begin(), pending.end());
                   });
    return added->items.size();
}

Axes* fill_new_subplot(const Host&                       host,
                       FigureId                          figure,
                       const Axes*                       near,
                       const std::string&                description,
                       const std::function<bool(Axes&)>& fill)
{
    Figure* fig = host.figure ? host.figure(figure) : nullptr;
    if (!fig || !fill)
        return nullptr;

    // One undo step (X3) that also takes the new subplot away again: its
    // undo removes the contents, then the subplot (a Layout op), by node ID.
    // What fill() changes in this figure is in the step; a step it pushes of
    // its own (another figure, a property) is grouped with it.
    Axes*                      made   = nullptr;
    bool                       filled = false;
    const std::vector<Figure*> figs{fig};
    if (host.undo)
        host.undo->begin_group(description);
    edit_structure(host.undo,
                   figs,
                   description,
                   [&](StructureChange&)
                   {
                       const int rows_before = fig->grid_rows();
                       made                  = add_subplot(*fig, near, false);
                       if (!made)
                           return;
                       filled = fill(*made);
                       if (!filled)
                       {
                           // Nothing went in: no empty subplot is left behind.
                           // It was made just now, so nothing holds it yet.
                           size_t slot = 0;
                           detach_subplot(*fig, made, slot, rows_before);
                       }
                   });
    if (host.undo)
        host.undo->end_group();
    return filled ? made : nullptr;
}

namespace
{

// Whether the y label of @p axes is for @p moved as well: not when it is the name of
// another curve there ("speed (rpm)", the first column that was plotted).
bool y_label_is_for(const Axes& axes, const Series& moved)
{
    const auto named = [&label = axes.ylabel()](const Series& s)
    {
        const auto is = [&label](const std::string& name)
        {
            if (name.empty() || !label.starts_with(name))
                return false;
            const std::string_view unit = std::string_view(label).substr(name.size());
            return unit.empty() || unit.starts_with(" (") || unit.starts_with(" [");
        };
        const auto from = parse_data_binding(s.data_binding());
        return is(s.label()) || is(mathtext::literal(s.label()))
               || (from && is(mathtext::literal(from->field)));
    };
    return named(moved)
           || std::ranges::none_of(axes.series(), [&](const auto& s) { return s && named(*s); });
}

}   // namespace

Axes* transfer_to_new_subplot(const Host&        host,
                              const SeriesRef&   series,
                              bool               copy,
                              const std::string& description)
{
    auto* owner = dynamic_cast<Axes*>(resolve(host, series.owner));
    if (!owner || !axes_owns_series(*owner, series.series) || !can_snapshot(*series.series))
        return nullptr;
    Axes&             plot   = owner->is_twin() ? *owner->twin_host() : *owner;
    const std::string ylabel = y_label_is_for(*owner, *series.series) ? owner->ylabel() : "";
    return fill_new_subplot(
        host,
        series.owner.figure,
        &plot,
        description,
        [&](Axes& made)
        {
            const bool moves = ui::capture_auto_fit_state(plot).x   // with its data
                               || plot.is_presented_buffer_following();
            const auto view = moves ? std::nullopt : plot.explicit_xlim();
            made.xlabel(plot.xlabel());
            made.ylabel(ylabel);
            made.xscale(plot.xscale());
            made.grid(plot.grid_enabled());
            // The same x: linked before the series comes, as Host::added sends the axes.  A
            // share mode of the figure has its own say.
            if (host.figure(series.owner.figure)->share_x() == ShareAxes::None)
                made.sharex(plot);
            if (transfer_series(host, {series}, {series.owner.figure, &made}, copy, description)
                == 0)
                return false;
            // The first series of an axes fits it, and with it the ones that share its x.
            if (view && made.x_shared())
                plot.xlim(view->min, view->max);
            return true;
        });
}

std::vector<TransferTarget> transfer_targets(const Host& host, const SeriesRef& series)
{
    std::vector<TransferTarget> out;
    if (!host.figure_ids || !host.figure || !series.series)
        return out;
    const bool want_3d = dynamic_cast<const LineSeries3D*>(series.series)
                         || dynamic_cast<const ScatterSeries3D*>(series.series);
    for (FigureId id : host.figure_ids())
    {
        Figure* fig = host.figure(id);
        if (!fig)
            continue;
        std::vector<AxesBase*> list;
        if (want_3d)
        {
            for (auto& ab : fig->all_axes_mut())
                if (dynamic_cast<Axes3D*>(ab.get()))
                    list.push_back(ab.get());
        }
        else
        {
            for (auto& ax : fig->axes_mut())
                if (ax)
                    list.push_back(ax.get());
        }
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i] != series.owner.axes)
                out.push_back({{id, list[i]}, i, list.size()});
    }
    return out;
}

SeriesCounts count_series(const Host& host)
{
    SeriesCounts out;
    if (!host.figure_ids || !host.figure)
        return out;
    for (FigureId id : host.figure_ids())
    {
        Figure* fig = host.figure(id);
        if (!fig)
            continue;
        for (auto& ax : fig->axes_mut())
            if (ax)
                out.counts.push_back({{id, ax.get()}, ax->series().size()});
        for (auto& ab : fig->all_axes_mut())
            if (ab)
                out.counts.push_back({{id, ab.get()}, ab->series().size()});
    }
    return out;
}

std::vector<SeriesRef> added_since(const Host& host, const SeriesCounts& before)
{
    std::vector<SeriesRef> out;
    const SeriesCounts     now = count_series(host);
    for (const auto& [ref, count] : now.counts)
    {
        size_t old = 0;
        for (const auto& [bref, bcount] : before.counts)
        {
            if (bref.figure == ref.figure && bref.axes == ref.axes)
            {
                old = bcount;
                break;
            }
        }
        const auto& list = ref.axes->series();
        for (size_t i = old; i < list.size(); ++i)
        {
            Series* s = list[i].get();
            if (!s)
                continue;
            // An axes can be listed as 2D and in all_axes(): once is enough.
            if (std::none_of(out.begin(),
                             out.end(),
                             [s](const SeriesRef& r) { return r.series == s; }))
                out.push_back({ref, s});
        }
    }
    return out;
}

size_t record_added_since(const Host&         host,
                          const SeriesCounts& before,
                          const std::string&  description)
{
    const auto added = added_since(host, before);
    if (added.empty() || !host.undo)
        return 0;
    // A file has one shift in time, for what is plotted from it later as well.
    std::vector<Figure*> figures;
    for (const FigureId id : host.figure_ids())
        if (Figure* fig = host.figure(id))
            figures.push_back(fig);
    for (const SeriesRef& ref : added)
        if (auto* axes = dynamic_cast<Axes*>(ref.owner.axes))
            take_shift_of_file(figures, *axes, *ref.series);
    // Every new series reaches the figure's other copies (one named already
    // is left alone), then the step.
    if (host.added)
        for (const SeriesRef& ref : added)
            host.added(*ref.owner.axes,
                       *ref.series,
                       false,
                       place_without(*ref.owner.axes, ref.series, {}));
    return record_new(host, added, description);
}

}   // namespace spectra::series_ops
