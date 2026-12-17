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

    // By grid cell; a cell can hold a 3D axes and a 2D axes (with its twin).
    const size_t cells = std::max(figure.axes().size(), figure.all_axes().size());
    for (size_t i = 0; i < cells; ++i)
    {
        const int cell = static_cast<int>(i);
        if (i < figure.all_axes().size() && figure.all_axes()[i])
            add_axes_entry(doc, *figure.all_axes()[i], cell, -1);
        if (i < figure.axes().size() && figure.axes()[i])
        {
            const Axes&    host  = *figure.axes()[i];
            const uint32_t index = add_axes_entry(doc, host, cell, -1);
            if (const Axes* twin = host.twin())
                add_axes_entry(doc, *twin, -1, static_cast<int>(index));
        }
    }
    return doc;
}

bool apply_document(const fb::FigureDocT& doc, Figure& figure, const SeriesFill& fill)
{
    const int rows  = std::max(1, doc.grid_rows);
    const int cols  = std::max(1, doc.grid_cols);
    const int cells = rows * cols;

    std::vector<AxesBase*> axes;
    for (const auto& e : doc.axes)
    {
        if (!e)
            return false;
        AxesBase* made = nullptr;
        if (const auto* st = e->axes.AsAxes3DState())
        {
            if (e->cell < 0 || e->cell >= cells)
                return false;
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
                    return false;
                a = &h->twinx();
            }
            else
            {
                if (e->cell < 0 || e->cell >= cells)
                    return false;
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
            return false;
        axes.push_back(made);
    }

    for (size_t i = 0; i < doc.series.size(); ++i)
    {
        const auto& e = doc.series[i];
        if (!e || e->axes >= axes.size())
            return false;
        std::unique_ptr<Series> s = new_series(*e);
        if (!s)
            continue;   // a type this build does not know (a newer file)
        Series& ref = axes[e->axes]->adopt_series(std::move(s));
        // Samples first: some data setters reset properties (histogram bins,
        // an image's extent, contour levels).
        if (fill && !fill(i, ref))
            return false;
        if (e->series)
            apply(*e->series, ref);
        else
            apply(fb::SeriesStateT{}, ref);
        apply_kind(e->kind, ref);
    }

    figure.set_grid(rows, cols);
    if (doc.figure)
        apply(*doc.figure, figure);
    return true;
}

}   // namespace spectra::doc
