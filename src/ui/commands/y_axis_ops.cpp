#include "y_axis_ops.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/visibility_refit.hpp"

namespace spectra::y_axis_ops
{

Side side_of(const AxesBase* owner)
{
    const auto* ax = dynamic_cast<const Axes*>(owner);
    return ax && ax->is_twin() ? Side::Right : Side::Left;
}

namespace
{

constexpr size_t NO_INDEX = std::numeric_limits<size_t>::max();

// The host (left) axes of a 2D series' owner.
Axes* host_of(AxesBase* owner)
{
    auto* ax = dynamic_cast<Axes*>(owner);
    if (!ax)
        return nullptr;
    return ax->is_twin() ? ax->twin_host() : ax;
}

// One host axes of the operation.  `parked` holds its right axis once the
// move left it empty, until move_to_side() returns.
struct HostEntry
{
    series_ops::AxesRef   ref;
    std::unique_ptr<Axes> parked;
};

struct Item
{
    std::shared_ptr<series_ops::SeriesCell> cell;
    size_t                                  host = 0;   // index into State::hosts
    // Position on each side when the series last left it (NO_INDEX: never),
    // so an undo puts it back in its old place in the legend.
    size_t index[2] = {NO_INDEX, NO_INDEX};
};

struct State
{
    series_ops::Host       host;
    std::vector<HostEntry> hosts;
    std::vector<Item>      items;
    MovedFn                on_moved;
};

size_t side_index(Side s)
{
    return s == Side::Right ? 1 : 0;
}

ptrdiff_t index_of(const AxesBase& axes, const Series* s)
{
    const auto& list = axes.series();
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].get() == s)
            return static_cast<ptrdiff_t>(i);
    return -1;
}

// Move every item of `st` to side `to`.  Returns the number moved.
size_t relocate(State& st, Side to)
{
    const Side from = to == Side::Right ? Side::Left : Side::Right;

    struct Live
    {
        Axes*            axes = nullptr;
        ui::AutoFitState left;
        ui::AutoFitState right;
        bool             had_twin = false;
    };
    std::vector<Live> live(st.hosts.size());
    for (size_t h = 0; h < st.hosts.size(); ++h)
    {
        auto* ax = dynamic_cast<Axes*>(series_ops::resolve(st.host, st.hosts[h].ref));
        if (!ax || ax->is_twin())
            continue;
        live[h].axes     = ax;
        live[h].left     = ui::capture_auto_fit_state(*ax);
        live[h].had_twin = ax->twin() != nullptr;
        if (ax->twin())
            live[h].right = ui::capture_auto_fit_state(*ax->twin());
    }

    // Take the series out of their current side.
    struct Taken
    {
        Item*                   item;
        std::unique_ptr<Series> series;
        Axes*                   from_axes;
    };
    std::vector<Taken> taken;
    for (Item& it : st.items)
    {
        Axes*   host = it.host < live.size() ? live[it.host].axes : nullptr;
        Series* s    = it.cell ? it.cell->live : nullptr;
        if (!host || !s)
            continue;
        Axes* src = from == Side::Right ? host->twin() : host;
        if (!src)
            continue;
        const ptrdiff_t i = index_of(*src, s);
        if (i < 0)
            continue;
        it.index[side_index(from)] = static_cast<size_t>(i);
        auto& list                 = src->series_mut();
        auto  ptr                  = std::move(list[static_cast<size_t>(i)]);
        list.erase(list.begin() + i);
        taken.push_back({&it, std::move(ptr), src});
    }

    // The right axis exists before the first series lands on it: the one this
    // step removed before (undo / redo), else a new one.
    if (to == Side::Right)
    {
        for (size_t h = 0; h < live.size(); ++h)
        {
            Axes* host = live[h].axes;
            if (!host || host->twin())
                continue;
            const bool needed = std::any_of(taken.begin(),
                                            taken.end(),
                                            [&](const Taken& t) { return t.item->host == h; });
            if (!needed)
                continue;
            if (!st.hosts[h].parked || !host->restore_twin(st.hosts[h].parked))
                host->twinx();
        }
    }

    // Put them on the other side: back in their old place when they were
    // there before (reverse order undoes the forward-order removal), else at
    // the end, in order.
    const size_t       ti = side_index(to);
    std::vector<Taken> placed;
    auto               insert = [&](Taken& t, bool at_old)
    {
        Axes* host = live[t.item->host].axes;
        Axes* dst  = to == Side::Right ? host->twin() : host;
        if (!dst)
        {
            // Nowhere to go: back where it came from.
            t.from_axes->series_mut().push_back(std::move(t.series));
            return;
        }
        auto&        list = dst->series_mut();
        const size_t at   = at_old ? std::min(t.item->index[ti], list.size()) : list.size();
        Series*      raw  = t.series.get();
        raw->set_event_context(dst->event_system(), dst);
        list.insert(list.begin() + static_cast<ptrdiff_t>(at), std::move(t.series));
        placed.push_back({t.item, nullptr, t.from_axes});
        if (st.on_moved)
            st.on_moved(raw, t.from_axes, dst);
    };
    for (auto it = taken.rbegin(); it != taken.rend(); ++it)
        if (it->item->index[ti] != NO_INDEX)
            insert(*it, true);
    for (Taken& t : taken)
        if (t.series && t.item->index[ti] == NO_INDEX)
            insert(t, false);

    // Fitted views follow what they now hold; the left axis' own refit must
    // not drag the right one along (Axes::sync_twin_y).  A right axis left
    // empty is removed.
    for (size_t h = 0; h < live.size(); ++h)
    {
        Axes* host = live[h].axes;
        if (!host)
            continue;
        ui::reapply_auto_fit(*host, live[h].left);
        if (Axes* twin = host->twin())
        {
            if (live[h].had_twin)
                ui::reapply_auto_fit(*twin, live[h].right);
            if (twin->series().empty())
                st.hosts[h].parked = host->release_twin();
        }
        host->mark_twin_y_synced();
    }
    return placed.size();
}

}   // namespace

bool can_move(const series_ops::Host& host, const series_ops::SeriesRef& ref)
{
    AxesBase* owner = series_ops::resolve(host, ref.owner);
    return owner && host_of(owner) && series_ops::axes_owns_series(*owner, ref.series)
           && !dynamic_cast<const StateSeries*>(ref.series);
}

size_t move_to_side(const series_ops::Host&                   host,
                    const std::vector<series_ops::SeriesRef>& series,
                    Side                                      side,
                    const std::string&                        description,
                    MovedFn                                   on_moved)
{
    auto st      = std::make_shared<State>();
    st->host     = host;
    st->on_moved = std::move(on_moved);
    for (const series_ops::SeriesRef& ref : series)
    {
        if (!can_move(host, ref))
            continue;
        AxesBase* owner = ref.owner.axes;
        if (side_of(owner) == side)
            continue;
        Axes* h = host_of(owner);
        if (std::any_of(st->items.begin(),
                        st->items.end(),
                        [&](const Item& it) { return it.cell->live == ref.series; }))
            continue;
        size_t hi = 0;
        while (hi < st->hosts.size() && st->hosts[hi].ref.axes != h)
            ++hi;
        if (hi == st->hosts.size())
            st->hosts.push_back({{ref.owner.figure, h}, nullptr});
        Item it;
        it.cell = series_ops::cell_of(host, ref.series);
        it.host = hi;
        st->items.push_back(std::move(it));
    }
    if (st->items.empty())
        return 0;

    // One undo step by node ID (edit_structure()): Moves between the sides,
    // a Layout op for a right axis made or removed, the views fitted.
    std::vector<Figure*> figs;
    for (const HostEntry& h : st->hosts)
    {
        Figure* fig = host.figure ? host.figure(h.ref.figure) : nullptr;
        if (fig && std::find(figs.begin(), figs.end(), fig) == figs.end())
            figs.push_back(fig);
    }
    size_t n = 0;
    edit_structure(host.undo,
                   figs,
                   description,
                   [&](StructureChange&) { n = relocate(*st, side); });
    // A right axis left empty is gone: nothing may keep pointing at it.
    for (HostEntry& h : st->hosts)
        if (h.parked && host.axes_detached)
            host.axes_detached(h.ref.figure, h.parked.get());
    return n;
}

}   // namespace spectra::y_axis_ops
