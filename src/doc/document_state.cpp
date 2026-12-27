// A whole figure as a FigureDoc: its own state, the axes tree and the series
// (see doc_state.hpp).

#include <algorithm>
#include <unordered_set>
#include <spectra/annotation.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"

namespace spectra::doc
{

namespace
{

void add_series_entries(fb::FigureDocT& doc, const AxesBase& axes, uint32_t axes_index)
{
    for (const auto& s : axes.series())
    {
        if (!s)
            continue;
        auto e  = std::make_unique<fb::SeriesEntryT>(capture_series_entry(*s));
        e->axes = axes_index;
        doc.series.push_back(std::move(e));
    }
}

uint32_t add_axes_entry(fb::FigureDocT& doc, const AxesBase& axes, int cell, int twin_of)
{
    auto e     = std::make_unique<fb::AxesEntryT>();
    e->id      = axes.node_id();
    e->cell    = cell;
    e->twin_of = twin_of;
    if (const auto* a3 = dynamic_cast<const Axes3D*>(&axes))
        e->axes.Set(capture(*a3));
    else if (const auto* a2 = dynamic_cast<const Axes*>(&axes))
    {
        e->axes.Set(capture(*a2));
        for (const auto& ann : a2->annotations())
            if (ann)
                e->annotations.push_back(std::make_unique<fb::AnnotationStateT>(capture(*ann)));
    }
    const auto index = static_cast<uint32_t>(doc.axes.size());
    doc.axes.push_back(std::move(e));
    add_series_entries(doc, axes, index);
    return index;
}

template <class T>
std::unique_ptr<Series> make_series(const fb::SeriesEntryT&)
{
    return std::make_unique<T>();
}

template <>
std::unique_ptr<Series> make_series<CustomSeries>(const fb::SeriesEntryT& e)
{
    return std::make_unique<CustomSeries>(e.plugin_type);
}

// Calls @p fn(axes, cell, twin_of) for every axes in document order: by grid
// cell, a cell's 3D axes, then its 2D axes followed by its twin.  twin_of is
// the host's position in that order.
template <class Fn>
void for_each_axes(const Figure& figure, Fn&& fn)
{
    int          next  = 0;
    const size_t cells = std::max(figure.axes().size(), figure.all_axes().size());
    for (size_t i = 0; i < cells; ++i)
    {
        const int cell = static_cast<int>(i);
        if (i < figure.all_axes().size() && figure.all_axes()[i])
        {
            fn(*figure.all_axes()[i], cell, -1);
            ++next;
        }
        if (i < figure.axes().size() && figure.axes()[i])
        {
            const Axes& host  = *figure.axes()[i];
            const int   index = next++;
            fn(host, cell, -1);
            if (const Axes* twin = host.twin())
            {
                fn(*twin, -1, index);
                ++next;
            }
        }
    }
}

// Position of the first of @p peers among @p seen (the axes of the entries so far), or -1.
int first_shared(const std::vector<const AxesBase*>& seen, const std::vector<Axes*>& peers)
{
    for (size_t i = 0; i < seen.size() && !peers.empty(); ++i)
        if (std::find(peers.begin(), peers.end(), seen[i]) != peers.end())
            return static_cast<int>(i);
    return -1;
}

// Joins the groups made with Axes::sharex() / sharey(), after the figure's share modes, which
// regroup every axes.
void link_shared_axes(const fb::FigureDocT& doc, const std::vector<AxesBase*>& axes)
{
    for (size_t i = 0; i < axes.size(); ++i)
    {
        const auto earlier = [&](int index) -> Axes*
        {
            return index >= 0 && static_cast<size_t>(index) < i
                       ? dynamic_cast<Axes*>(axes[static_cast<size_t>(index)])
                       : nullptr;
        };
        auto* a = dynamic_cast<Axes*>(axes[i]);
        if (!a)
            continue;
        if (Axes* x = earlier(doc.axes[i]->share_x))
            a->sharex(*x);
        if (Axes* y = earlier(doc.axes[i]->share_y))
            a->sharey(*y);
    }
}

void set_series_properties(const fb::SeriesEntryT& e, Series& s)
{
    if (e.series)
        apply(*e.series, s);
    else
        apply(fb::SeriesStateT{}, s);
    apply_kind(e.kind, s);
}

// The figure's axes in document order.
std::vector<AxesBase*> document_axes(Figure& figure)
{
    std::vector<AxesBase*> out;
    for_each_axes(figure,
                  [&](const AxesBase& axes, int, int)
                  { out.push_back(const_cast<AxesBase*>(&axes)); });
    return out;
}

// See capture_document().  The figure owns its axes and series as non-const
// objects; only this view of them is const.  New IDs follow the figure's
// mark, which keeps the largest ID given or met: a removed node's ID is not
// given again while the figure lives.
void assign_node_ids(const Figure& figure)
{
    auto&                        owner   = const_cast<Figure&>(figure);
    const std::vector<AxesBase*> axes    = document_axes(owner);
    uint64_t                     largest = figure.node_id_mark();
    auto                         note    = [&](uint64_t id)
    {
        if ((id >> NODE_COUNTER_BITS) == 0)
            largest = std::max(largest, id);
    };
    for (const AxesBase* a : axes)
    {
        note(a->node_id());
        for (const auto& s : a->series())
            if (s)
                note(s->node_id());
    }
    std::unordered_set<uint64_t> seen;
    auto                         give = [&](auto& node)
    {
        if (node.node_id() == 0 || !seen.insert(node.node_id()).second)
        {
            node.set_node_id(++largest);
            seen.insert(largest);
        }
    };
    for (AxesBase* a : axes)
    {
        give(*a);
        for (const auto& s : a->series())
            if (s)
                give(*s);
    }
    owner.set_node_id_mark(largest);
}

// Gives @p object the properties that differ between @p prev and @p next (an
// absent state is the defaults); the rest of @p object stays.
template <class S, class T>
void update_node(const S* prev, const S* next, T& object)
{
    const S    defaults{};
    const auto props = diff(prev ? *prev : defaults, next ? *next : defaults);
    if (props.empty())
        return;
    S live = capture(object);
    copy_props(live, next ? *next : defaults, props);
    apply(live, object);
}

bool structure_matches(const fb::FigureDocT& a, const fb::FigureDocT& b)
{
    if (a.grid_rows != b.grid_rows || a.grid_cols != b.grid_cols || a.axes.size() != b.axes.size()
        || a.series.size() != b.series.size())
        return false;
    for (size_t i = 0; i < a.axes.size(); ++i)
    {
        const auto& x = a.axes[i];
        const auto& y = b.axes[i];
        if (!x || !y || x->id != y->id || x->cell != y->cell || x->twin_of != y->twin_of
            || x->axes.type != y->axes.type)
            return false;
    }
    for (size_t i = 0; i < a.series.size(); ++i)
    {
        const auto& x = a.series[i];
        const auto& y = b.series[i];
        if (!x || !y || x->id != y->id || x->axes != y->axes || x->kind.type != y->kind.type
            || x->plugin_type != y->plugin_type)
            return false;
    }
    return true;
}

std::unique_ptr<Series> new_series(const fb::SeriesEntryT& e)
{
#define SPECTRA_NEW_KIND(State, Class) \
    if (e.kind.As##State())            \
        return make_series<Class>(e);
    SPECTRA_DOC_SERIES_KIND(SPECTRA_NEW_KIND)
#undef SPECTRA_NEW_KIND
    return nullptr;
}

}   // namespace

fb::SeriesEntryT capture_series_entry(const Series& series)
{
    fb::SeriesEntryT e;
    e.id     = series.node_id();
    e.series = std::make_unique<fb::SeriesStateT>(capture(series));
    e.kind   = capture_kind(series);
    if (const auto* custom = dynamic_cast<const CustomSeries*>(&series))
        e.plugin_type = custom->type_name();
    return e;
}

std::unique_ptr<Series> new_document_series(const fb::SeriesEntryT& entry)
{
    std::unique_ptr<Series> s = new_series(entry);
    if (s)
        s->set_node_id(entry.id);
    return s;
}

void apply_series_entry(const fb::SeriesEntryT& entry, Series& series)
{
    set_series_properties(entry, series);
}

fb::FigureDocT capture_document(const Figure& figure)
{
    assign_node_ids(figure);
    fb::FigureDocT doc;
    doc.figure    = std::make_unique<fb::FigureStateT>(capture(figure));
    doc.grid_rows = figure.grid_rows();
    doc.grid_cols = figure.grid_cols();

    std::vector<const AxesBase*> seen;
    for_each_axes(figure,
                  [&](const AxesBase& axes, int cell, int twin_of)
                  {
                      const uint32_t index = add_axes_entry(doc, axes, cell, twin_of);
                      // A twin has the x-axis of its host anyway, and the figure's share modes
                      // link every axes again.
                      const auto* a = dynamic_cast<const Axes*>(&axes);
                      if (a && twin_of < 0 && figure.share_x() == ShareAxes::None)
                          doc.axes[index]->share_x = first_shared(seen, a->shared_x_axes());
                      if (a && figure.share_y() == ShareAxes::None)
                          doc.axes[index]->share_y = first_shared(seen, a->shared_y_axes());
                      seen.push_back(&axes);
                  });
    return doc;
}

std::vector<const Series*> document_series(const Figure& figure)
{
    std::vector<const Series*> out;
    for_each_axes(figure,
                  [&](const AxesBase& axes, int, int)
                  {
                      for (const auto& s : axes.series())
                          if (s)
                              out.push_back(s.get());
                  });
    return out;
}

std::optional<std::vector<Series*>> build_document(const fb::FigureDocT& doc, Figure& figure)
{
    // A grid from a file or message sizes the axes list: bound it.
    if (doc.grid_rows > MAX_GRID_SIDE || doc.grid_cols > MAX_GRID_SIDE)
        return std::nullopt;
    const int rows  = std::max(1, doc.grid_rows);
    const int cols  = std::max(1, doc.grid_cols);
    const int cells = rows * cols;   // at most MAX_GRID_SIDE squared

    // Nodes keep their IDs.  A repeated one is dropped: capture_document()
    // then gives that node a new ID.
    std::unordered_set<uint64_t> ids;
    auto                         keep_id = [&](uint64_t id) -> uint64_t
    { return id != 0 && ids.insert(id).second ? id : 0; };

    std::vector<AxesBase*> axes;
    for (const auto& e : doc.axes)
    {
        if (!e)
            return std::nullopt;
        AxesBase* made = nullptr;
        if (const auto* st = e->axes.AsAxes3DState())
        {
            if (e->cell < 0 || e->cell >= cells)
                return std::nullopt;
            Axes3D& a = figure.subplot3d(rows, cols, e->cell + 1);
            apply(*st, a);
            made = &a;
        }
        else if (const auto* st2 = e->axes.AsAxesState())
        {
            Axes* a = nullptr;
            if (e->twin_of >= 0)
            {
                const auto host = static_cast<size_t>(e->twin_of);
                auto*      h    = host < axes.size() ? dynamic_cast<Axes*>(axes[host]) : nullptr;
                if (!h || h->is_twin())
                    return std::nullopt;
                a = &h->twinx();
            }
            else
            {
                if (e->cell < 0 || e->cell >= cells)
                    return std::nullopt;
                a = &figure.subplot(rows, cols, e->cell + 1);
            }
            apply(*st2, *a);
            a->clear_annotations();
            for (const auto& ann : e->annotations)
                if (ann)
                    apply(*ann, a->text(0.0f, 0.0f, ""));
            made = a;
        }
        else
            return std::nullopt;
        made->set_node_id(keep_id(e->id));
        axes.push_back(made);
    }

    std::vector<Series*> series(doc.series.size(), nullptr);
    for (size_t i = 0; i < doc.series.size(); ++i)
    {
        const auto& e = doc.series[i];
        if (!e || e->axes >= axes.size())
            return std::nullopt;
        std::unique_ptr<Series> s = new_series(*e);
        if (!s)
            continue;   // a type this build does not know (a newer file)
        series[i] = &axes[e->axes]->adopt_series(std::move(s));
        series[i]->set_node_id(keep_id(e->id));
        set_series_properties(*e, *series[i]);
    }

    figure.set_grid(rows, cols);
    if (doc.figure)
        apply(*doc.figure, figure);
    link_shared_axes(doc, axes);
    return series;
}

void finish_document(const fb::FigureDocT& doc, std::span<Series* const> series)
{
    for (size_t i = 0; i < doc.series.size() && i < series.size(); ++i)
        if (doc.series[i] && series[i])
            set_series_properties(*doc.series[i], *series[i]);
}

bool same_structure(const fb::FigureDocT& a, const fb::FigureDocT& b)
{
    return structure_matches(a, b);
}

bool update_document(const fb::FigureDocT& previous, const fb::FigureDocT& next, Figure& figure)
{
    if (!structure_matches(previous, next))
        return false;
    const std::vector<AxesBase*>     axes   = document_axes(figure);
    const std::vector<const Series*> series = document_series(figure);
    if (axes.size() != next.axes.size() || series.size() != next.series.size())
        return false;

    update_node(previous.figure.get(), next.figure.get(), figure);
    for (size_t i = 0; i < axes.size(); ++i)
    {
        const fb::AxesEntryT& p = *previous.axes[i];
        const fb::AxesEntryT& n = *next.axes[i];
        if (auto* a3 = dynamic_cast<Axes3D*>(axes[i]); a3 && n.axes.AsAxes3DState())
            update_node(p.axes.AsAxes3DState(), n.axes.AsAxes3DState(), *a3);
        else if (auto* a2 = dynamic_cast<Axes*>(axes[i]); a2 && n.axes.AsAxesState())
        {
            update_node(p.axes.AsAxesState(), n.axes.AsAxesState(), *a2);
            if (p.annotations.size() == n.annotations.size()
                && a2->annotations().size() == n.annotations.size())
            {
                for (size_t k = 0; k < n.annotations.size(); ++k)
                    if (a2->annotations()[k])
                        update_node(p.annotations[k].get(),
                                    n.annotations[k].get(),
                                    *a2->annotations()[k]);
            }
            else
            {
                a2->clear_annotations();
                for (const auto& ann : n.annotations)
                    if (ann)
                        apply(*ann, a2->text(0.0f, 0.0f, ""));
            }
        }
    }
    for (size_t i = 0; i < series.size(); ++i)
    {
        auto&                   s = const_cast<Series&>(*series[i]);
        const fb::SeriesEntryT& p = *previous.series[i];
        const fb::SeriesEntryT& n = *next.series[i];
        update_node(p.series.get(), n.series.get(), s);
#define SPECTRA_UPDATE_KIND(State, Class)           \
    if (const auto* nk = n.kind.As##State())        \
        if (auto* typed = dynamic_cast<Class*>(&s)) \
            update_node(p.kind.As##State(), nk, *typed);
        SPECTRA_DOC_SERIES_KIND(SPECTRA_UPDATE_KIND)
#undef SPECTRA_UPDATE_KIND
    }
    return true;
}

bool apply_document(const fb::FigureDocT& doc, Figure& figure, const SeriesFill& fill)
{
    const auto series = build_document(doc, figure);
    if (!series)
        return false;
    if (!fill)
        return true;
    for (size_t i = 0; i < series->size(); ++i)
        if ((*series)[i] && !fill(i, *(*series)[i]))
            return false;
    finish_document(doc, *series);
    return true;
}

}   // namespace spectra::doc
