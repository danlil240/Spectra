// A whole figure as a FigureDoc: its own state, the axes tree and the series
// (see doc_state.hpp).

#include <algorithm>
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
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"

namespace spectra::doc
{

namespace
{

constexpr int MAX_GRID_SIDE = 256;

void add_series_entries(fb::FigureDocT& doc, const AxesBase& axes, uint32_t axes_index)
{
    for (const auto& s : axes.series())
    {
        if (!s)
            continue;
        auto e    = std::make_unique<fb::SeriesEntryT>();
        e->axes   = axes_index;
        e->series = std::make_unique<fb::SeriesStateT>(capture(*s));
        e->kind   = capture_kind(*s);
        if (const auto* custom = dynamic_cast<const CustomSeries*>(s.get()))
            e->plugin_type = custom->type_name();
        doc.series.push_back(std::move(e));
    }
}

uint32_t add_axes_entry(fb::FigureDocT& doc, const AxesBase& axes, int cell, int twin_of)
{
    auto e     = std::make_unique<fb::AxesEntryT>();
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

void set_series_properties(const fb::SeriesEntryT& e, Series& s)
{
    if (e.series)
        apply(*e.series, s);
    else
        apply(fb::SeriesStateT{}, s);
    apply_kind(e.kind, s);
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

fb::FigureDocT capture_document(const Figure& figure)
{
    fb::FigureDocT doc;
    doc.figure    = std::make_unique<fb::FigureStateT>(capture(figure));
    doc.grid_rows = figure.grid_rows();
    doc.grid_cols = figure.grid_cols();

    for_each_axes(figure,
                  [&](const AxesBase& axes, int cell, int twin_of)
                  { add_axes_entry(doc, axes, cell, twin_of); });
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
        set_series_properties(*e, *series[i]);
    }

    figure.set_grid(rows, cols);
    if (doc.figure)
        apply(*doc.figure, figure);
    return series;
}

void finish_document(const fb::FigureDocT& doc, std::span<Series* const> series)
{
    for (size_t i = 0; i < doc.series.size() && i < series.size(); ++i)
        if (doc.series[i] && series[i])
            set_series_properties(*doc.series[i], *series[i]);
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
