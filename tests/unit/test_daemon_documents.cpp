// The backend's figures reach the windows as documents (protocol 1.2).  The
// backend keeps one copy of a figure, a core Figure that each request changes
// in place.  Every request must leave three figures equal: a reference Figure
// changed directly through the C++ API, the backend's Figure, and a window's
// figure built from the documents and samples the backend sends (and again
// from the window's cache).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <span>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include "agent/window_replica.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/annotation_state.hpp"
#include "ipc/axes_format_state.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "model_edits.hpp"
#include "support/series_samples.hpp"
#include "ui/figures/figure_registry.hpp"

using namespace spectra;

namespace
{

// A window's copy of one figure, fed the messages the model sends the way
// spectra-window takes them (agent::take_document()): it also keeps the
// messages in a cache, from which it builds the figure again when a change
// does not apply in place.
struct Window
{
    std::unique_ptr<Figure> figure;
    std::vector<uint8_t>    doc;
    ipc::FigureDocument     cache;
    ipc::DocumentReceiver   receiver;
    int                     full = 0, properties = 0, samples = 0, rebuilds = 0;
    // Whole documents for the figure shown: taken in place (the structure it
    // shows), or built again (a structure change).
    int    full_in_place = 0, full_rebuilds = 0;
    size_t sample_bytes = 0;

    void feed(const std::vector<ipc::Message>& messages)
    {
        for (const auto& m : messages)
        {
            auto event = receiver.receive(m);
            if (!event)
                continue;
            using Kind      = ipc::DocumentReceiver::Event::Kind;
            const Kind kind = event->kind;
            switch (kind)
            {
                case Kind::Full:
                    for (const auto& s : event->document.samples)
                        sample_bytes += s.data.size();
                    // A structure change keeps the samples the window has,
                    // moved by the map.
                    if (event->series_from)
                    {
                        ASSERT_TRUE(figure) << "a kept-samples document for a new figure";
                    }
                    ++full;
                    break;
                case Kind::Properties:
                    ASSERT_TRUE(figure);
                    ++properties;
                    break;
                case Kind::Samples:
                    ASSERT_TRUE(figure);
                    sample_bytes += event->samples.data.size();
                    ++samples;
                    break;
            }
            const bool                 shown = figure != nullptr;
            const agent::DocumentTaken taken =
                agent::take_document(cache, shown, std::move(*event), figure.get(), nullptr);
            ASSERT_TRUE(taken.map_fits) << "the series map does not fit";
            doc = cache.doc;
            if (kind == Kind::Full)
            {
                // A new figure is built; one shown is built again only when
                // the structure changed (spectra-window rebuilds that
                // figure alone).
                if (shown && taken.rebuild)
                    ++full_rebuilds;
                else if (shown)
                    ++full_in_place;
                tally().full_shown += shown ? 1 : 0;
                tally().full_rebuilt += shown && taken.rebuild ? 1 : 0;
                if (!shown || taken.rebuild)
                {
                    figure = ipc::build_figure(cache);
                    ASSERT_TRUE(figure);
                }
            }
            else if (taken.rebuild)
                // What does not apply in place is built again from the cache.
                rebuild();
        }
    }

    // Over every window of the run: whole documents for a figure shown, and
    // those of them that built it again (before live replicas: all of them).
    struct Tally
    {
        int full_shown = 0, full_rebuilt = 0;
    };
    static Tally& tally()
    {
        static Tally t;
        return t;
    }

    void rebuild()
    {
        figure = ipc::build_figure(cache);
        ASSERT_TRUE(figure);
        ++rebuilds;
    }
};

// Prints Window::tally() when the run ends.
struct TallyReport : ::testing::Environment
{
    void TearDown() override
    {
        const auto& t = Window::tally();
        std::printf("[ tally    ] whole documents for a figure shown: %d, built again: %d, "
                    "in place: %d\n",
                    t.full_shown,
                    t.full_rebuilt,
                    t.full_shown - t.full_rebuilt);
    }
};
[[maybe_unused]] ::testing::Environment* const tally_report =
    ::testing::AddGlobalTestEnvironment(new TallyReport);

// Document and samples of @p f, for comparing two figures.
std::pair<std::vector<uint8_t>, std::vector<std::vector<uint8_t>>> state_of(const Figure& f)
{
    auto d = ipc::capture_figure_document(f, 1);
    EXPECT_TRUE(d);
    if (!d)
        return {};
    std::vector<std::vector<uint8_t>> s;
    for (auto& x : d->samples)
        s.push_back(x.data.take());
    return {std::move(d->doc), std::move(s)};
}

// Which properties of two FigureDoc buffers differ.
std::string explain(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    const auto x = doc::decode<doc::fb::FigureDocT>(a);
    const auto y = doc::decode<doc::fb::FigureDocT>(b);
    if (!x || !y)
        return "a document does not decode";
    std::string out;
    if (x->figure && y->figure)
        out +=
            "figure: " + doc::prop_names<doc::fb::FigureStateT>(doc::diff(*x->figure, *y->figure));
    if (x->grid_rows != y->grid_rows || x->grid_cols != y->grid_cols)
        out += "; grid";
    if (x->axes.size() != y->axes.size())
        return out + "; axes count";
    for (size_t i = 0; i < x->axes.size(); ++i)
    {
        const auto* p = x->axes[i]->axes.AsAxesState();
        const auto* q = y->axes[i]->axes.AsAxesState();
        if (p && q)
        {
            const auto names = doc::prop_names<doc::fb::AxesStateT>(doc::diff(*p, *q));
            if (!names.empty())
                out += "; axes " + std::to_string(i) + ": " + names;
        }
        const auto* p3 = x->axes[i]->axes.AsAxes3DState();
        const auto* q3 = y->axes[i]->axes.AsAxes3DState();
        if (p3 && q3)
        {
            const auto names = doc::prop_names<doc::fb::Axes3DStateT>(doc::diff(*p3, *q3));
            if (!names.empty())
                out += "; axes " + std::to_string(i) + ": " + names;
        }
        if (x->axes[i]->annotations.size() != y->axes[i]->annotations.size())
            out += "; axes " + std::to_string(i) + ": annotation count";
    }
    if (x->series.size() != y->series.size())
        return out + "; series count";
    for (size_t i = 0; i < x->series.size(); ++i)
    {
        const auto& p = *x->series[i];
        const auto& q = *y->series[i];
        if (p.axes != q.axes)
            out += "; series " + std::to_string(i) + ": axes";
        if (p.kind.type != q.kind.type)
            out += "; series " + std::to_string(i) + ": type";
        if (p.series && q.series)
        {
            const auto names =
                doc::prop_names<doc::fb::SeriesStateT>(doc::diff(*p.series, *q.series));
            if (!names.empty())
                out += "; series " + std::to_string(i) + ": " + names;
        }
        auto kind = [&](auto* a, auto* b)
        {
            if (!a || !b)
                return;
            using T          = std::remove_cv_t<std::remove_pointer_t<decltype(a)>>;
            const auto names = doc::prop_names<T>(doc::diff(*a, *b));
            if (!names.empty())
                out += "; series " + std::to_string(i) + ": " + names;
        };
        kind(p.kind.AsLineState(), q.kind.AsLineState());
        kind(p.kind.AsScatterState(), q.kind.AsScatterState());
        kind(p.kind.AsBarState(), q.kind.AsBarState());
    }
    return out;
}

// A figure with every kind of axes and series the old snapshot carries,
// built through the model's API.
uint64_t load_rich_figure(daemon::FigureStore& model)
{
    const uint64_t           id = model.create_figure("rich");
    const std::vector<float> x{0.f, 1.f, 2.f, 3.f, 4.f};
    const std::vector<float> y{1.f, 3.f, 2.f, 5.f, 4.f};
    const std::vector<float> z{0.f, 1.f, 0.f, 1.f, 0.f};

    model.set_grid(id, 2, 2);
    const uint32_t a0 = model.add_axes(id);                     // cell 0, 2D
    const uint32_t a1 = model.add_axes(id, 0, 1, 0, 1, true);   // cell 1, 3D
    const uint32_t a2 = model.add_axes(id);                     // cell 2, 2D

    std::string why;
    uint32_t    s = 0;
    model.add_series_with_diff(id, "line", "line", a0, s);
    EXPECT_TRUE(model.set_series_samples(id,
                                         s,
                                         test::samples_of<LineSeries>(
                                             [&](auto& l)
                                             {
                                                 l.set_x(x);
                                                 l.set_y(y);
                                             }),
                                         &why))
        << why;
    model.add_series_with_diff(id, "scatter", "scatter", a0, s);
    EXPECT_TRUE(model.set_series_samples(id,
                                         s,
                                         test::samples_of<ScatterSeries>(
                                             [&](auto& p)
                                             {
                                                 p.set_x(x);
                                                 p.set_y(z);
                                             }),
                                         &why))
        << why;
    model.add_series_with_diff(id, "", "bar", a0, s);
    EXPECT_TRUE(
        model.set_series_samples(id,
                                 s,
                                 test::samples_of<BarSeries>([&](auto& b) { b.set_data(x, y); }),
                                 &why))
        << why;
    EXPECT_TRUE(test::set_axis_title(model, id, a0, "first"));
    EXPECT_TRUE(test::add_annotation(model, id, a0, 1.f, 2.f, "note"));
    bool          created = false;
    const int32_t tw      = model.add_twin_axes(id, a0, &created);
    EXPECT_TRUE(created);
    model.add_series_with_diff(id, "on twin", "line", uint32_t(tw), s);
    EXPECT_TRUE(model.set_series_samples(id,
                                         s,
                                         test::samples_of<LineSeries>(
                                             [&](auto& l)
                                             {
                                                 l.set_x(x);
                                                 l.set_y(z);
                                             }),
                                         &why))
        << why;

    model.add_series_with_diff(id, "", "line3d", a1, s);
    EXPECT_TRUE(model.set_series_samples(id,
                                         s,
                                         test::samples_of<LineSeries3D>(
                                             [&](auto& l)
                                             {
                                                 l.set_x(x);
                                                 l.set_y(y);
                                                 l.set_z(z);
                                             }),
                                         &why))
        << why;
    model.add_series_with_diff(id, "", "scatter3d", a1, s);
    EXPECT_TRUE(model.set_series_samples(id,
                                         s,
                                         test::samples_of<ScatterSeries3D>(
                                             [&](auto& p)
                                             {
                                                 p.set_x(x);
                                                 p.set_y(z);
                                                 p.set_z(y);
                                             }),
                                         &why))
        << why;

    const std::vector<float> values{1.f, 2.f, 2.f, 3.f, 7.f, 4.f, 5.f, 6.f};
    model.add_series_with_diff(id, "", "box", a2, s);
    EXPECT_TRUE(model.set_series_samples(
        id,
        s,
        test::samples_of<BoxPlotSeries>([&](auto& b) { b.add_box(1.f, values); }),
        &why))
        << why;
    model.add_series_with_diff(id, "", "histogram", a2, s);
    EXPECT_TRUE(model.set_series_samples(
        id,
        s,
        test::samples_of<HistogramSeries>([&](auto& h) { h.set_data(values, 4); }),
        &why))
        << why;
    model.add_series_with_diff(id, "late line", "line", a2, s);
    EXPECT_TRUE(model.set_series_samples(id,
                                         s,
                                         test::samples_of<LineSeries>(
                                             [&](auto& l)
                                             {
                                                 l.set_x(y);
                                                 l.set_y(x);
                                             }),
                                         &why))
        << why;
    return id;
}

// The model's numbering of axes and series: one entry per axes and per
// series, in the order the model's clients number them (creation order).
struct LayoutAxes
{
    uint64_t    id      = 0;
    bool        is_3d   = false;
    int32_t     twin_of = -1;
    std::string title;
};
struct LayoutSeries
{
    uint64_t    id         = 0;
    uint32_t    axes_index = 0;
    std::string name;
    std::string type;
    size_t      point_count = 0;
    bool        visible     = true;
};
struct Layout
{
    std::vector<LayoutAxes>   axes;
    std::vector<LayoutSeries> series;
};

// The type name a document series entry carries to clients (a chunked line
// is a line to clients).
std::string series_type_name(const doc::fb::SeriesEntryT& e)
{
    if (e.kind.AsLineState() || e.kind.AsChunkedLineState())
        return "line";
    if (e.kind.AsScatterState())
        return "scatter";
    if (e.kind.AsBarState())
        return "bar";
    if (e.kind.AsBoxPlotState())
        return "box";
    if (e.kind.AsViolinState())
        return "violin";
    if (e.kind.AsHistogramState())
        return "histogram";
    if (e.kind.AsBandState())
        return "band";
    if (e.kind.AsStemState())
        return "stem";
    if (e.kind.AsLine3DState())
        return "line3d";
    if (e.kind.AsScatter3DState())
        return "scatter3d";
    if (e.kind.AsSurfaceState())
        return "surface";
    if (e.kind.AsImageState())
        return "image";
    if (e.kind.AsContourState())
        return "contour";
    return "";
}

// The points of a line or scatter; 0 for the other kinds.
size_t point_count_of(const Series& s)
{
    if (const auto* l = dynamic_cast<const LineSeries*>(&s))
        return l->point_count();
    if (const auto* p = dynamic_cast<const ScatterSeries*>(&s))
        return p->point_count();
    return 0;
}

// A model figure, a window that shows it, and the reference Figure.
struct Harness
{
    daemon::FigureStore&    model;
    daemon::WindowFeed&     feed;
    uint64_t                id = 0;
    Window                  window;
    std::unique_ptr<Figure> ref;                    // changed through the C++ API only
    int                     allowed_rebuilds = 0;   // for the next step only

    Harness(daemon::FigureStore& m, daemon::WindowFeed& f, uint64_t figure_id)
        : model(m), feed(f), id(figure_id)
    {
        const auto docs = feed.documents({id});
        EXPECT_EQ(docs.size(), 1u);
        if (docs.empty())
            return;
        window.feed(ipc::document_messages(docs[0], 1, 1, 1));
        ref = ipc::build_figure(docs[0]);
    }

    // Publishes @p ops and the figures @p changed (a request that changed
    // them without an op, set_properties()) the way publish_to_windows() does.
    ipc::StateDiffPayload publish(std::vector<ipc::DiffOp> ops, std::vector<uint64_t> changed = {})
    {
        ipc::StateDiffPayload diff, rest;
        diff.ops = std::move(ops);
        for (auto& u : feed.window_updates(diff, 1, rest, [](uint64_t) { return true; }, changed))
        {
            EXPECT_EQ(u.figure_id, id);
            window.feed(u.messages);
        }
        return rest;
    }

    void expect_same(const std::string& what)
    {
        ASSERT_TRUE(ref && window.figure) << what;
        const Figure* backend = model.live_figure(id);
        ASSERT_TRUE(backend) << what;
        const auto want = state_of(*ref);
        auto       same = [&](const auto& got, const char* whose)
        {
            EXPECT_TRUE(want.first == got.first) << what << ": " << whose << " document differs ("
                                                 << explain(want.first, got.first) << ")";
            EXPECT_EQ(want.second.size(), got.second.size()) << what << ": " << whose;
            if (want.second.size() != got.second.size())
                return;
            for (size_t i = 0; i < want.second.size(); ++i)
            {
                EXPECT_TRUE(want.second[i] == got.second[i])
                    << what << ": " << whose << " samples of series " << i << " differ";
            }
        };
        same(state_of(*backend), "the backend's");
        same(state_of(*window.figure), "the window's");
        auto rebuilt = ipc::build_figure(window.cache);
        ASSERT_TRUE(rebuilt) << what << ": the window's cache does not build";
        same(state_of(*rebuilt), "the window cache's");

        // The window took the change in place: spectra-window rebuilds every
        // figure it shows from the cache otherwise (losing their pan and zoom).
        EXPECT_EQ(window.rebuilds, allowed_rebuilds) << what << ": the window had to rebuild";
        window.rebuilds  = 0;
        allowed_rebuilds = 0;
    }

    // The request's ops and the figures @p changed (a request that changed
    // them without an op) go to the window; @p mirror makes the same change to
    // the reference through the C++ API.
    void step(const std::string&           what,
              std::vector<ipc::DiffOp>     ops,
              const std::function<void()>& mirror,
              std::vector<uint64_t>        changed = {})
    {
        mirror();
        publish(std::move(ops), changed);
        expect_same(what);
    }

    // The axes in the order the model's clients number them (creation order).
    // The document orders them by grid cell, so the fixture's order is seeded
    // from its known creation order and the add wrappers below append what
    // they make.
    std::vector<uint64_t> axes_order;

    void ensure_axes_order(const doc::fb::FigureDocT& d)
    {
        if (!axes_order.empty())
            return;
        const doc::fb::AxesEntryT* host = nullptr;
        const doc::fb::AxesEntryT* t3d  = nullptr;
        const doc::fb::AxesEntryT* a2   = nullptr;
        const doc::fb::AxesEntryT* twin = nullptr;
        for (const auto& e : d.axes)
        {
            if (e->twin_of >= 0)
                twin = e.get();
            else if (e->axes.AsAxesState() == nullptr)
                t3d = e.get();
            else if (e->cell == 0)
                host = e.get();
            else
                a2 = e.get();
        }
        for (const doc::fb::AxesEntryT* e : {host, t3d, a2, twin})
            if (e)
                axes_order.push_back(e->id);
    }

    // Adds through the model and tracks the new axes in the client order.
    uint32_t add_axes(double x_min = 0.0,
                      double x_max = 1.0,
                      double y_min = 0.0,
                      double y_max = 1.0,
                      bool   is_3d = false)
    {
        const uint32_t i = model.add_axes(id, x_min, x_max, y_min, y_max, is_3d);
        track_axes();
        return i;
    }
    int32_t add_twin_axes(uint32_t host, bool* created)
    {
        const int32_t i = model.add_twin_axes(id, host, created);
        track_axes();
        return i;
    }

    // Appends the axes made since the last call (one per model add call).
    void track_axes()
    {
        const auto d = test::doc_of(model, id);
        EXPECT_TRUE(d);
        if (!d)
            return;
        ensure_axes_order(*d);
        for (const auto& e : d->axes)
            if (std::find(axes_order.begin(), axes_order.end(), e->id) == axes_order.end())
                axes_order.push_back(e->id);
    }

    // The model's numbering of axes and series (creation order).  The
    // document orders axes by grid cell and groups each axes' series, so the
    // order is tracked, not read: the axes by axes_order above; the series by
    // node ID, which creation order hands out (the first capture gives the
    // fixture's IDs in document order, which for it is its creation order,
    // and every later node takes the largest).  A series a window removed is
    // not in the document, so after a removal series().at(i) is slot i only
    // for slots before it: the tests remove the last slot.
    Layout layout()
    {
        Layout     out;
        const auto d = test::doc_of(model, id);
        EXPECT_TRUE(d);
        if (!d)
            return out;
        ensure_axes_order(*d);
        std::vector<const Series*> series;
        if (const Figure* live = model.live_figure(id))
            series = ipc::figure_series(*live);
        for (const uint64_t aid : axes_order)
        {
            const doc::fb::AxesEntryT* e = nullptr;
            for (const auto& x : d->axes)
                if (x->id == aid)
                    e = x.get();
            if (!e)
                continue;
            LayoutAxes a;
            a.id      = e->id;
            a.is_3d   = e->axes.AsAxesState() == nullptr;
            a.twin_of = e->twin_of;
            if (const auto* st = e->axes.AsAxesState())
                a.title = st->title;
            else if (const auto* st = e->axes.AsAxes3DState())
                a.title = st->title;
            out.axes.push_back(a);
        }
        std::vector<const doc::fb::SeriesEntryT*> entries;
        for (const auto& e : d->series)
            entries.push_back(e.get());
        std::sort(entries.begin(),
                  entries.end(),
                  [](const auto* a, const auto* b) { return a->id < b->id; });
        for (const auto* e : entries)
        {
            LayoutSeries s;
            s.id   = e->id;
            s.type = series_type_name(*e);
            if (e->series)
            {
                s.name    = e->series->label;
                s.visible = e->series->visible;
            }
            // The series' axes, in the client order.
            if (e->axes < d->axes.size())
            {
                const uint64_t aid = d->axes[e->axes]->id;
                for (uint32_t k = 0; k < axes_order.size(); ++k)
                    if (axes_order[k] == aid)
                        s.axes_index = k;
            }
            for (const Series* x : series)
                if (x->node_id() == e->id)
                    s.point_count = point_count_of(*x);
            out.series.push_back(s);
        }
        return out;
    }
    AxesBase& rax(uint32_t i)
    {
        const auto l = layout();
        AxesBase*  a = nullptr;
        if (i < l.axes.size())
            ref->for_each_axes(
                [&](AxesBase* ax)
                {
                    if (!a && ax->node_id() == l.axes.at(i).id)
                        a = ax;
                });
        EXPECT_TRUE(a) << "no axes " << i;
        return *a;
    }
    Axes&   r2(uint32_t i) { return dynamic_cast<Axes&>(rax(i)); }
    Axes3D& r3(uint32_t i) { return dynamic_cast<Axes3D&>(rax(i)); }
    Series& rs(uint32_t i)
    {
        const auto  l  = layout();
        const auto& e  = l.series.at(i);
        AxesBase&   ax = rax(e.axes_index);
        Series*     s  = nullptr;
        for (const auto& p : ax.series())
            if (p && p->node_id() == e.id)
                s = p.get();
        EXPECT_TRUE(s) << "no series " << i;
        return *s;
    }
    template <class T>
    T& rs_as(uint32_t i)
    {
        return dynamic_cast<T&>(rs(i));
    }
    // Removes @p s from the reference.
    void remove(Series& s)
    {
        bool removed = false;
        ref->for_each_axes(
            [&](AxesBase* ax)
            {
                auto& v = ax->series_mut();
                for (size_t k = 0; !removed && k < v.size(); ++k)
                    if (v[k].get() == &s)
                    {
                        ax->remove_series(k);
                        removed = true;
                    }
            });
        EXPECT_TRUE(removed) << "the series is not in the reference";
    }

    // The first series of @p type / named @p name in the model's numbering.
    uint32_t index_of_type(const std::string& type)
    {
        const auto& series = layout().series;
        for (uint32_t i = 0; i < series.size(); ++i)
            if (series[i].type == type)
                return i;
        ADD_FAILURE() << "no series of type " << type;
        return 0;
    }
    uint32_t index_of(const std::string& name)
    {
        const auto& series = layout().series;
        for (uint32_t i = 0; i < series.size(); ++i)
            if (series[i].name == name)
                return i;
        ADD_FAILURE() << "no series " << name;
        return 0;
    }
};

struct DaemonDocuments : ::testing::Test
{
    daemon::FigureStore      model;
    daemon::WindowFeed       feed{model};
    std::unique_ptr<Harness> h;

    void SetUp() override
    {
        h = std::make_unique<Harness>(model, feed, load_rich_figure(model));
        ASSERT_TRUE(h->window.figure);
        h->expect_same("the first document");
    }
};

}   // namespace

TEST_F(DaemonDocuments, PropertyChangesSendOnlyProperties)
{
    auto&          H    = *h;
    const auto     id   = H.id;
    const uint32_t LINE = H.index_of("line"), SCATTER = H.index_of("scatter"),
                   TWIN_LINE = H.index_of("on twin"), BAR = LINE + 2;
    const int full = H.window.full;
    H.step("axis limits",
           {model.set_axis_limits(id, 0, -1, 9, -2, 8)},
           [&]
           {
               H.r2(0).xlim(-1, 9);
               H.r2(0).ylim(-2, 8);
           });
    H.step("3D limits", {model.set_axis_zlimits(id, 1, -3, 3)}, [&] { H.r3(1).zlim(-3, 3); });
    H.step("grid", {model.set_grid_visible(id, 0, false)}, [&] { H.r2(0).grid(false); });
    ASSERT_TRUE(test::set_colorbar_visible(model, id, 2, true));
    H.step("colorbar", {}, [&] { H.r2(2).show_colorbar(true); }, {id});
    ASSERT_TRUE(test::set_colorbar_label(model, id, 2, "units"));
    H.step("colorbar label", {}, [&] { H.r2(2).set_colorbar_label("units"); }, {id});
    ASSERT_TRUE(test::set_axis_xlabel(model, id, 0, "time"));
    H.step("x label", {}, [&] { H.r2(0).xlabel("time"); }, {id});
    ASSERT_TRUE(test::set_axis_ylabel(model, id, 2, "value"));
    H.step("y label", {}, [&] { H.r2(2).ylabel("value"); }, {id});
    // The 3D axes take their title through the 3D property IDs.
    doc::fb::Axes3DStateT st;
    st.title = "space";
    ASSERT_TRUE(test::set_props(model,
                                id,
                                ipc::PropertyNode::Axes,
                                1,
                                {static_cast<uint16_t>(doc::Axes3DProp::Title)},
                                doc::encode(st)));
    H.step("axes title", {}, [&] { H.rax(1).title("space"); }, {id});
    ASSERT_TRUE(test::set_figure_title(model, id, "renamed"));
    H.step("figure title", {}, [&] { H.ref->set_tab_title("renamed"); }, {id});
    ASSERT_TRUE(test::set_figure_suptitle(model, id, "over all"));
    H.step("suptitle", {}, [&] { H.ref->suptitle("over all"); }, {id});
    ASSERT_TRUE(test::set_figure_layout(model, id, false, ShareAxes::None, ShareAxes::None));
    H.step("layout", {}, [&] { H.ref->style().constrained_layout = false; }, {id});
    ASSERT_TRUE(test::set_series_color(model, id, LINE, 0.2f, 0.4f, 0.6f, 1.f));
    H.step("colour", {}, [&] { H.rs(LINE).color(Color(0.2f, 0.4f, 0.6f, 1.f)); }, {id});
    ASSERT_TRUE(test::set_series_color_letter(model, id, SCATTER, 'r'));
    H.step("colour letter", {}, [&] { H.rs(SCATTER).set_color_letter('r'); }, {id});
    ASSERT_TRUE(test::set_series_palette_index(model, id, TWIN_LINE, 3));
    H.step("palette slot", {}, [&] { H.rs(TWIN_LINE).set_auto_color_index(3); }, {id});
    ASSERT_TRUE(test::set_series_visible(model, id, SCATTER, false));
    H.step("visible", {}, [&] { H.rs(SCATTER).visible(false); }, {id});
    ASSERT_TRUE(test::set_line_width(model, id, LINE, 4.f));
    H.step("width", {}, [&] { H.rs_as<LineSeries>(LINE).width(4.f); }, {id});
    ASSERT_TRUE(test::set_marker_size(model, id, SCATTER, 9.f));
    H.step("marker size", {}, [&] { H.rs_as<ScatterSeries>(SCATTER).size(9.f); }, {id});
    ASSERT_TRUE(test::set_series_line_style(model, id, LINE, 2));
    H.step("line style", {}, [&] { H.rs(LINE).line_style(LineStyle::Dashed); }, {id});
    ASSERT_TRUE(test::set_series_marker_style(model, id, SCATTER, 3));
    H.step("marker style", {}, [&] { H.rs(SCATTER).marker_style(MarkerStyle::Plus); }, {id});
    ASSERT_TRUE(test::set_opacity(model, id, BAR, 0.5f));
    H.step("opacity", {}, [&] { H.rs(BAR).opacity(0.5f); }, {id});
    ASSERT_TRUE(test::set_series_label(model, id, TWIN_LINE, "right"));
    H.step("label", {}, [&] { H.rs(TWIN_LINE).label("right"); }, {id});

    ASSERT_TRUE(test::set_axis_format(model, id, 0, 1, 0, -1, -1));
    H.step("log scale", {}, [&] { H.r2(0).xscale(ScaleType::Log10); }, {id});
    ASSERT_TRUE(test::set_axis_ticks(model, id, 0, 0, true, {0, 2, 4}, {"a", "b", "c"}));
    H.step("ticks", {}, [&] { H.r2(0).xticks({0, 2, 4}, {"a", "b", "c"}); }, {id});

    EXPECT_EQ(H.window.full, full) << "a property change resent the document";
    EXPECT_EQ(H.window.samples, 0) << "a property change resent samples";
}

TEST_F(DaemonDocuments, AnnotationsChangeInPlace)
{
    auto&      H  = *h;
    const auto id = H.id;
    ASSERT_TRUE(test::add_annotation(model, id, 2, 2.f, 3.f, "added"));
    H.step("add", {}, [&] { H.r2(2).text(2.f, 3.f, "added"); }, {id});
    ASSERT_TRUE(test::set_annotation(model, id, 0, 0, 2.f, 3.f, "edited"));
    H.step("set",
           {},
           [&] { H.r2(0).annotations().at(0)->position(2.f, 3.f).text("edited"); },
           {id});
    ipc::DiffOp op;
    ASSERT_TRUE(model.clear_annotations(id, 2, &op));
    H.step("clear", {op}, [&] { H.r2(2).clear_annotations(); });
    EXPECT_EQ(H.window.samples, 0);
    // A 3D axes takes no text annotations.
    std::string why;
    EXPECT_FALSE(model.add_annotation(id, 1, {}, {}, &why));
}

TEST_F(DaemonDocuments, DataReplacesOneSeries)
{
    auto&          H    = *h;
    const auto     id   = H.id;
    const uint32_t LINE = H.index_of("line"), SCATTER = H.index_of("scatter"),
                   TWIN_LINE = H.index_of("on twin");
    const auto line_data     = test::samples_of<LineSeries>(
        [&](auto& s)
        {
            s.set_x(std::vector<float>{0.f, 1.f, 2.f});
            s.set_y(std::vector<float>{0.f, 1.f, 4.f});
        });
    ASSERT_TRUE(model.set_series_samples(id, LINE, line_data));
    H.step("line data",
           {},
           [&]
           {
               auto& l = H.rs_as<LineSeries>(LINE);
               l.set_x(std::vector<float>{0.f, 1.f, 2.f});
               l.set_y(std::vector<float>{0.f, 1.f, 4.f});
           },
           {id});
    EXPECT_EQ(H.window.samples, 1);
    const auto twin_data = test::samples_of<LineSeries>(
        [&](auto& s)
        {
            s.set_x(std::vector<float>{5.f, 6.f});
            s.set_y(std::vector<float>{5.f, 7.f});
        });
    ASSERT_TRUE(model.set_series_samples(id, TWIN_LINE, twin_data));
    H.step("twin data",
           {},
           [&]
           {
               auto& l = H.rs_as<LineSeries>(TWIN_LINE);
               l.set_x(std::vector<float>{5.f, 6.f});
               l.set_y(std::vector<float>{5.f, 7.f});
           },
           {id});
    // The origin with the series' data as it is: its points stay offsets
    // from the new origin.
    doc::fb::SeriesDataT origin;
    origin.x_offset = 100.0;
    origin.y_offset = -50.0;
    doc::fb::LineDataT data;
    data.x = {0.f, 1.f, 2.f};
    data.y = {0.f, 1.f, 4.f};
    origin.samples.Set(data);
    ASSERT_TRUE(model.set_series_samples(id, LINE, test::series_data(origin)));
    H.step("origin", {}, [&] { H.rs(LINE).x_offset(100.0).y_offset(-50.0); }, {id});
    H.step("append",
           {model.append_series_data(id, SCATTER, {9.f, 9.f, 10.f, 8.f})},
           [&]
           {
               H.rs(SCATTER).append(9.f, 9.f);
               H.rs(SCATTER).append(10.f, 8.f);
           });
    H.step("rolling append",
           {model.append_series_data(id, LINE, {3.f, 3.f, 4.f, 2.f}, 3)},
           [&]
           {
               auto& l = H.rs_as<LineSeries>(LINE);
               l.append(3.f, 3.f);
               l.append(4.f, 2.f);
               l.trim_to_max_points(3);
           });
}

TEST_F(DaemonDocuments, StructureChangesSendTheDocument)
{
    auto&          H       = *h;
    const auto     id      = H.id;
    const uint32_t SCATTER = H.index_of("scatter");
    uint32_t       added   = 0;
    // Added to the first axes, after every other series in the model's list:
    // its place in the document is in the middle.
    H.step("add series",
           {model.add_series_with_diff(id, "added", "line", 0, added)},
           [&] { H.r2(0).line().label("added"); });
    const auto added_data = test::samples_of<LineSeries>(
        [&](auto& s)
        {
            s.set_x(std::vector<float>{1.f, 2.f});
            s.set_y(std::vector<float>{1.f, 3.f});
        });
    ASSERT_TRUE(model.set_series_samples(id, added, added_data));
    H.step("its data",
           {},
           [&]
           {
               auto& l = H.rs_as<LineSeries>(added);
               l.set_x(std::vector<float>{1.f, 2.f});
               l.set_y(std::vector<float>{1.f, 3.f});
           },
           {id});
    ASSERT_TRUE(test::set_series_color(model, id, added, 1.f, 0.f, 0.f, 1.f));
    H.step("its colour", {}, [&] { H.rs(added).color(Color(1.f, 0.f, 0.f, 1.f)); }, {id});
    Series& scatter = H.rs(SCATTER);
    H.step("remove a middle series",
           {model.remove_series(id, SCATTER)},
           [&] { H.remove(scatter); });
    // The added series moved down one in the model's list.
    ASSERT_TRUE(test::set_line_width(model, id, added - 1, 5.f));
    H.step("added, after the removal",
           {},
           [&] { H.rs_as<LineSeries>(added - 1).width(5.f); },
           {id});

    ipc::DiffOp op;
    ASSERT_TRUE(model.set_figure_style(id, "minimal", &op));
    H.step("style", {op}, [&] { H.ref->apply_style("minimal"); });
}

// A structure change sends the document and an index map: the windows keep
// the samples they have and get only those of the new series.  Each step is
// also checked against a figure built again from the window's cache.
TEST_F(DaemonDocuments, StructureChangesKeepTheWindowsSamples)
{
    auto&              H    = *h;
    const auto         id   = H.id;
    const uint32_t     LINE = H.index_of("line");
    std::vector<float> bx(1000000), by(1000000);
    for (size_t i = 0; i < bx.size(); ++i)
    {
        bx[i] = float(i);
        by[i] = float(i % 101);
    }
    const auto big_line = test::samples_of<LineSeries>(
        [&](auto& l)
        {
            l.set_x(bx);
            l.set_y(by);
        });
    ASSERT_TRUE(model.set_series_samples(id, LINE, big_line));
    H.step("a 1M-point line",
           {},
           [&]
           {
               H.rs_as<LineSeries>(LINE).set_x(bx);
               H.rs_as<LineSeries>(LINE).set_y(by);
           },
           {id});
    const size_t whole = H.window.sample_bytes;
    EXPECT_GT(whole, size_t{8000000});
    const int full = H.window.full;

    auto small = [&](const char* what)
    {
        EXPECT_LT(H.window.sample_bytes, size_t{4096}) << what << " resent samples";
        H.window.sample_bytes = 0;
    };
    H.window.sample_bytes = 0;

    // At the end of the last axes' series.
    const uint32_t LATE = H.index_of("late line");
    uint32_t       a = 0, b = 0, c = 0;
    H.step("add at the end",
           {model.add_series_with_diff(id, "at end", "line", 2, a)},
           [&] { H.r2(2).line().label("at end"); });
    small("adding a series");
    const auto end_data = test::samples_of<LineSeries>(
        [&](auto& l)
        {
            l.set_x(std::vector<float>{0.f, 1.f});
            l.set_y(std::vector<float>{1.f, 0.f});
        });
    ASSERT_TRUE(model.set_series_samples(id, a, end_data));
    H.step("its data",
           {},
           [&]
           {
               H.rs_as<LineSeries>(a).set_x(std::vector<float>{0.f, 1.f});
               H.rs_as<LineSeries>(a).set_y(std::vector<float>{1.f, 0.f});
           },
           {id});
    H.window.sample_bytes = 0;

    // To the first axes: every series after it moves up one.
    H.step("add to an earlier axes",
           {model.add_series_with_diff(id, "early", "scatter", 0, b)},
           [&] { H.r2(0).scatter().label("early"); });
    small("adding a series before others");
    EXPECT_EQ(H.index_of("late line"), LATE) << "the client's numbering moved";

    // Removing one: the series after it move down.
    Series& gone = H.rs(H.index_of("scatter"));
    H.step("remove", {model.remove_series(id, H.index_of("scatter"))}, [&] { H.remove(gone); });
    small("removing a series");

    // A new axes, with a series, and a twin of it.
    ipc::DiffOp    add_axes;
    const uint32_t ax   = H.add_axes();
    add_axes.type       = ipc::DiffOp::Type::ADD_AXES;
    add_axes.figure_id  = id;
    add_axes.axes_index = ax;
    H.step("add an axes",
           {add_axes},
           [&]
           {
               auto& n = H.ref->subplot(2, 2, 4);
               n.xlim(0, 1);
               n.ylim(0, 1);
           });
    small("adding an axes");
    H.step("a line on it",
           {model.add_series_with_diff(id, "new axes", "line", ax, c)},
           [&] { H.r2(ax).line().label("new axes"); });
    small("adding a series to a new axes");
    bool          created = false;
    const int32_t tw      = H.add_twin_axes(ax, &created);
    ASSERT_TRUE(created);
    ipc::DiffOp add_twin = add_axes;
    add_twin.axes_index  = static_cast<uint32_t>(tw);
    add_twin.f3          = double(ax) + 1.0;
    H.step("its twin",
           {add_twin},
           [&]
           {
               auto& t = H.r2(ax).twinx();
               t.clear_xticks();
           });
    small("adding a twin");

    EXPECT_EQ(H.window.full, full + 6);   // a document for each structure change
    // The 1M points arrived once.
    H.window.rebuild();
    H.window.rebuilds = 0;
    H.expect_same("rebuilt from the cache at the end");
}

// Style and statistics data change the backend's figure in place: the
// windows get properties and the changed series, not every sample again.
TEST_F(DaemonDocuments, StyleAndStatsDataSendOnlyWhatChanged)
{
    auto&       H       = *h;
    const auto  id      = H.id;
    const int   full    = H.window.full;
    const int   samples = H.window.samples;
    ipc::DiffOp op;
    ASSERT_TRUE(model.set_figure_style(id, "minimal", &op));
    H.step("style", {op}, [&] { H.ref->apply_style("minimal"); });
    EXPECT_EQ(H.window.full, full);
    EXPECT_EQ(H.window.samples, samples);

    // A bar's data as its client sends it.
    auto bar_data = [](std::vector<float> heights)
    {
        std::vector<float> x(heights.size());
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = float(i);
        return test::samples_of<BarSeries>([&](auto& b) { b.set_data(x, heights); });
    };
    const uint32_t BAR     = H.index_of_type("bar");
    auto           set_bar = [&](std::vector<float> heights)
    {
        std::vector<float> x(heights.size());
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = float(i);
        H.rs_as<BarSeries>(BAR).set_data(x, heights);
    };
    ASSERT_TRUE(model.set_series_samples(id, BAR, bar_data({2.f, 4.f, 1.f, 3.f, 5.f})));
    H.step("bar data", {}, [&] { set_bar({2.f, 4.f, 1.f, 3.f, 5.f}); }, {id});
    EXPECT_EQ(H.window.full, full);
    EXPECT_EQ(H.window.samples, samples + 1);

    // A box plot takes no new data in place (doc::apply_samples refuses a box
    // that has data): the window builds its figures again from the cache.
    auto box_data = [](std::vector<float> values)
    { return test::samples_of<BoxPlotSeries>([&](auto& b) { b.add_box(1.f, values); }); };
    const uint32_t BOX = H.index_of_type("box");
    Series&        old = H.rs(BOX);
    H.allowed_rebuilds = 1;
    ASSERT_TRUE(model.set_series_samples(id, BOX, box_data({2.f, 3.f, 3.f, 8.f, 1.f})));
    H.step("box data",
           {},
           [&]
           {
               // A new box plot at the old one's place, with its colour.
               Axes& ax  = H.r2(2);
               auto& box = ax.box_plot();
               box.add_box(1.f, std::vector<float>{2.f, 3.f, 3.f, 8.f, 1.f});
               box.set_auto_color_index(old.auto_color_index());
               box.set_node_id(old.node_id());
               auto& v = ax.series_mut();
               for (size_t k = 0; k < v.size(); ++k)
                   if (v[k].get() == &old)
                       std::swap(v[k], v.back());
               ax.remove_series(v.size() - 1);
           },
           {id});
    EXPECT_EQ(H.window.full, full);
    EXPECT_EQ(H.window.samples, samples + 2);

    // Colour values and a style in one diff.
    ipc::DiffOp    values;
    const uint32_t SCATTER = H.index_of("scatter");
    ASSERT_TRUE(model.set_series_color_values(id, SCATTER, {4.f, 3.f, 2.f, 1.f, 0.f}, &values));
    ASSERT_TRUE(model.set_figure_style(id, "default", &op));
    H.step("style and colour values",
           {op, values},
           [&]
           {
               H.rs_as<ScatterSeries>(SCATTER).color_values(
                   std::vector<float>{4.f, 3.f, 2.f, 1.f, 0.f});
               H.ref->apply_style("default");
           });
    EXPECT_EQ(H.window.full, full);
    EXPECT_EQ(H.window.samples, samples + 3);

    ASSERT_TRUE(test::set_axis_title(model, id, 0, "after"));
    ASSERT_TRUE(model.set_series_samples(id, BAR, bar_data({1.f, 1.f, 2.f, 3.f, 5.f})));
    H.step("bar data and a title",
           {},
           [&]
           {
               set_bar({1.f, 1.f, 2.f, 3.f, 5.f});
               H.r2(0).title("after");
           },
           {id});
    EXPECT_EQ(H.window.full, full);
    EXPECT_EQ(H.window.samples, samples + 4);
}

TEST_F(DaemonDocuments, OpsOutsideTheDocumentStayDiffs)
{
    auto&       H  = *h;
    const auto  id = H.id;
    ipc::DiffOp knob;
    knob.type    = ipc::DiffOp::Type::SET_KNOB_VALUE;
    knob.str_val = "k";
    ipc::DiffOp fps;
    fps.type      = ipc::DiffOp::Type::SET_LIVE_FPS;
    fps.figure_id = id;
    // The op of a request on a figure no window shows and the model does not
    // draw: set_properties() refuses it, so hand it to the model as it came.
    ipc::DiffOp unknown;
    unknown.type      = ipc::DiffOp::Type::SET_AXIS_TITLE;
    unknown.figure_id = id + 99;
    unknown.str_val   = "nobody";
    // An append is the backend's own op: it never goes out as a diff.
    ipc::DiffOp append = model.append_series_data(id + 99, 0, {1.f, 2.f});
    const auto  rest   = H.publish({knob, fps, unknown, append});
    EXPECT_EQ(rest.ops.size(), 3u);
}

TEST_F(DaemonDocuments, AFigureNoWindowShowsIsSentWhenShown)
{
    auto&      H  = *h;
    const auto id = H.id;
    ASSERT_TRUE(test::set_axis_title(model, id, 0, "unseen"));
    ipc::StateDiffPayload diff, rest;
    diff.ops = {};
    const std::vector<uint64_t> changed{id};
    EXPECT_TRUE(
        feed.window_updates(diff, 1, rest, [](uint64_t) { return false; }, changed).empty());
    H.r2(0).title("unseen");
    Window late;
    late.feed(ipc::document_messages(feed.documents({id}).at(0), 1, 1, 1));
    ASSERT_TRUE(late.figure);
    EXPECT_TRUE(state_of(*late.figure) == state_of(*H.ref));
}

// Streaming: an append sends the new points only, and a rolling window keeps
// the window's copy as long as the model's.
TEST_F(DaemonDocuments, AppendsSendOnlyTheNewPoints)
{
    auto&              H    = *h;
    const auto         id   = H.id;
    const uint32_t     line = H.index_of("line");
    std::vector<float> bx, by;
    for (int i = 0; i < 20000; ++i)
    {
        bx.push_back(float(i));
        by.push_back(float(i % 7));
    }
    const auto long_line = test::samples_of<LineSeries>(
        [&](auto& l)
        {
            l.set_x(bx);
            l.set_y(by);
        });
    ASSERT_TRUE(model.set_series_samples(id, line, long_line));
    H.step("a long line",
           {},
           [&]
           {
               H.rs_as<LineSeries>(line).set_x(bx);
               H.rs_as<LineSeries>(line).set_y(by);
           },
           {id});
    const size_t whole  = H.window.sample_bytes;
    auto         append = [&](std::vector<float> pts, uint32_t keep)
    {
        auto& l = H.rs_as<LineSeries>(line);
        for (size_t i = 0; i + 1 < pts.size(); i += 2)
            l.append(pts[i], pts[i + 1]);
        if (keep > 0)
            l.trim_to_max_points(keep);
    };
    for (int k = 0; k < 5; ++k)
    {
        H.window.sample_bytes = 0;
        const float x         = 20000.f + float(k);
        H.step("append",
               {model.append_series_data(id, line, {x, 1.f, x + 0.5f, 2.f})},
               [&] { append({x, 1.f, x + 0.5f, 2.f}, 0); });
        EXPECT_LT(H.window.sample_bytes * 100, whole) << "an append resent the series";
    }
    for (int k = 0; k < 5; ++k)
    {
        const float x = 30000.f + float(k);
        H.step("rolling append",
               {model.append_series_data(id, line, {x, 3.f}, 1000)},
               [&] { append({x, 3.f}, 1000); });
    }
    const int      full    = H.window.full;
    const uint32_t scatter = H.index_of("scatter");
    H.step("scatter append",
           {model.append_series_data(id, scatter, {9.f, 9.f})},
           [&] { H.rs(scatter).append(9.f, 9.f); });
    EXPECT_EQ(H.window.full, full);

    // A long stream: the window's cache folds the appends instead of keeping
    // a buffer for each.
    auto cached = [&]
    {
        return std::count_if(H.window.cache.samples.begin(),
                             H.window.cache.samples.end(),
                             [&](const ipc::FigureSamples& s) { return s.series_index == 0; });
    };
    for (int k = 0; k < 4000; ++k)
    {
        const float x = 40000.f + float(k);
        append({x, 1.f, x + 0.2f, 2.f, x + 0.4f, 3.f}, 0);
        H.publish({model.append_series_data(id, line, {x, 1.f, x + 0.2f, 2.f, x + 0.4f, 3.f})});
    }
    H.expect_same("a long stream");
    EXPECT_LT(cached(), 2000);
    for (int k = 0; k < 4000; ++k)
    {
        const float x = 50000.f + float(k);
        append({x, 1.f, x + 0.5f, 2.f}, 3000);
        H.publish({model.append_series_data(id, line, {x, 1.f, x + 0.5f, 2.f}, 3000)});
    }
    H.expect_same("a long rolling stream");
    EXPECT_LT(cached(), 2000);
}

// A window's update touches only what changed: the series whose colour did
// not change keeps its GPU upload (is not marked dirty).
TEST_F(DaemonDocuments, AnUpdateLeavesOtherSeriesClean)
{
    auto&      H  = *h;
    const auto id = H.id;
    for (const Series* s : ipc::figure_series(*H.window.figure))
        const_cast<Series*>(s)->clear_dirty();
    const uint32_t line = H.index_of("line");
    ASSERT_TRUE(test::set_series_color(model, id, line, 1.f, 0.f, 0.f, 1.f));
    H.step("one colour", {}, [&] { H.rs(line).color(Color(1.f, 0.f, 0.f, 1.f)); }, {id});
    ASSERT_TRUE(test::set_axis_title(model, id, 0, "clean"));
    H.step("a title", {}, [&] { H.r2(0).title("clean"); }, {id});
    int dirty = 0;
    for (const Series* s : ipc::figure_series(*H.window.figure))
        dirty += s->is_dirty() ? 1 : 0;
    EXPECT_EQ(dirty, 1);
}

// The op types the tests above do not drive, each in turn.
TEST_F(DaemonDocuments, EveryOtherOp)
{
    auto&          H    = *h;
    const auto     id   = H.id;
    const uint32_t LINE = H.index_of("line"), SCATTER = H.index_of("scatter");
    const uint32_t LINE3D = H.index_of_type("line3d"), BAR = H.index_of_type("bar");
    uint32_t       ax3d = 0, last2d = 0;
    {
        const auto& axes = H.layout().axes;
        for (uint32_t i = 0; i < axes.size(); ++i)
            if (axes[i].is_3d)
                ax3d = i;
            else if (axes[i].twin_of < 0)
                last2d = i;   // a 2D axes with no twin yet
    }
    ipc::DiffOp op;

    doc::fb::FigureStateT fst;
    fst.legend_position = static_cast<doc::fb::LegendPosition>(LegendPosition::BottomLeft);
    ASSERT_TRUE(test::set_props(model,
                                id,
                                ipc::PropertyNode::Figure,
                                0,
                                {static_cast<uint16_t>(doc::FigureProp::LegendPosition)},
                                doc::encode(fst)));
    H.step("legend position",
           {},
           [&] { H.ref->legend().position = LegendPosition::BottomLeft; },
           {id});
    ASSERT_TRUE(test::set_axis_format(model, id, 0, -1, 1, -1, -1));
    H.step("axis scale", {}, [&] { H.r2(0).yscale(ScaleType::Log10); }, {id});
    doc::fb::LineStateT lst;
    lst.draw_style = static_cast<doc::fb::DrawStyle>(DrawStyle::StepsMid);
    lst.dense_mode = static_cast<doc::fb::DenseLineMode>(DenseLineMode::Exact);
    ASSERT_TRUE(test::set_props(model,
                                id,
                                ipc::PropertyNode::SeriesKind,
                                LINE,
                                {static_cast<uint16_t>(doc::LineProp::DrawStyle),
                                 static_cast<uint16_t>(doc::LineProp::DenseMode)},
                                doc::encode(lst)));
    H.step("draw style",
           {},
           [&]
           {
               H.rs_as<LineSeries>(LINE).draw_style(DrawStyle::StepsMid);
               H.rs_as<LineSeries>(LINE).dense_mode(DenseLineMode::Exact);
           },
           {id});
    doc::fb::BarStateT bst;
    bst.categories = {"a", "b", "c", "d", "e"};
    ASSERT_TRUE(test::set_props(model,
                                id,
                                ipc::PropertyNode::SeriesKind,
                                BAR,
                                {static_cast<uint16_t>(doc::BarProp::Categories)},
                                doc::encode(bst)));
    H.step("categories",
           {},
           [&] { H.rs_as<BarSeries>(BAR).categories({"a", "b", "c", "d", "e"}); },
           {id});
    ASSERT_TRUE(test::update_series_style_3d(model, id, LINE3D, false));
    H.step("3D style", {}, [&] { H.rs_as<LineSeries3D>(LINE3D).depth_shade(false); }, {id});
    ASSERT_TRUE(test::update_axes_light_3d(model, id, ax3d, 1, 0.25f));
    H.step("3D light",
           {},
           [&]
           {
               H.r3(ax3d).light_mode(LightMode::Headlight);
               H.r3(ax3d).fog(0.25f);
           },
           {id});
    ASSERT_TRUE(test::update_series_colormap(model, id, SCATTER, 2));
    H.step("colormap",
           {},
           [&] { H.rs_as<ScatterSeries>(SCATTER).colormap(Colormap(ColormapType(2), false)); },
           {id});
    ASSERT_TRUE(model.set_series_color_values(id, SCATTER, {0.f, 1.f, 2.f, 3.f, 4.f}, &op));
    H.step("colour values",
           {op},
           [&] {
               H.rs_as<ScatterSeries>(SCATTER).color_values(
                   std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f});
           });
    ASSERT_TRUE(test::set_bar_mode(model, id, 0, 1));
    H.step("bar mode", {}, [&] { H.r2(0).bar_mode(BarMode::Stacked); }, {id});

    // A twin made by a client, as the Python handler announces it.  Like
    // every axes a client adds, its limits are set ([0, 1]).
    bool          created = false;
    const int32_t tw      = H.add_twin_axes(last2d, &created);
    ASSERT_GE(tw, 0);
    ASSERT_TRUE(created);
    ipc::DiffOp add;
    add.type       = ipc::DiffOp::Type::ADD_AXES;
    add.figure_id  = id;
    add.axes_index = static_cast<uint32_t>(tw);
    add.f3         = double(last2d) + 1.0;
    H.step("a twin",
           {add},
           [&]
           {
               auto& t = H.r2(last2d).twinx();
               t.clear_xticks();
           });
    uint32_t on_twin = 0;
    H.step("a line on it",
           {model.add_series_with_diff(id, "on the new twin", "line", uint32_t(tw), on_twin)},
           [&] { H.r2(uint32_t(tw)).line().label("on the new twin"); });
    const auto on_twin_data = test::samples_of<LineSeries>(
        [&](auto& l)
        {
            l.set_x(std::vector<float>{0.f, 1.f, 2.f});
            l.set_y(std::vector<float>{5.f, 6.f, 4.f});
        });
    ASSERT_TRUE(model.set_series_samples(id, on_twin, on_twin_data));
    H.step("its data",
           {},
           [&]
           {
               auto& l = H.rs_as<LineSeries>(on_twin);
               l.set_x(std::vector<float>{0.f, 1.f, 2.f});
               l.set_y(std::vector<float>{5.f, 6.f, 4.f});
           },
           {id});
    ASSERT_TRUE(test::set_axis_ylabel(model, id, uint32_t(tw), "twin"));
    H.step("its y label", {}, [&] { H.r2(uint32_t(tw)).ylabel("twin"); }, {id});
    ASSERT_TRUE(test::set_axis_title(model, id, uint32_t(tw), "right"));
    H.step("its title", {}, [&] { H.r2(uint32_t(tw)).title("right"); }, {id});
    // The windows get the twin's title, and the model's layout carries it.
    EXPECT_EQ(H.layout().axes.at(uint32_t(tw)).title, "right");
}

// The figures a client builds from nothing, as the Python handlers do.
TEST(DaemonFigures, AClientsFigureMatchesTheCppApi)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("client");
    model.set_grid(id, 1, 2);
    const uint32_t a0 = model.add_axes(id, 0, 1, 0, 1, false);
    const uint32_t a1 = model.add_axes(id, 0, 1, 0, 1, true);
    uint32_t       s0 = 0, s1 = 0, s2 = 0;
    model.add_series_with_diff(id, "first", "line", a0, s0);
    model.add_series_with_diff(id, "dots", "scatter", a0, s1);
    model.add_series_with_diff(id, "cloud", "scatter3d", a1, s2);
    model.set_series_samples(id,
                             s0,
                             test::samples_of<LineSeries>(
                                 [&](auto& l)
                                 {
                                     l.set_x(std::vector<float>{0.f, 1.f});
                                     l.set_y(std::vector<float>{1.f, 2.f});
                                 }));
    model.set_series_samples(id,
                             s1,
                             test::samples_of<ScatterSeries>(
                                 [&](auto& p)
                                 {
                                     p.set_x(std::vector<float>{0.f, 1.f});
                                     p.set_y(std::vector<float>{3.f, 4.f});
                                 }));
    model.set_series_samples(id,
                             s2,
                             test::samples_of<ScatterSeries3D>(
                                 [&](auto& p)
                                 {
                                     p.set_x(std::vector<float>{0.f, 3.f});
                                     p.set_y(std::vector<float>{1.f, 4.f});
                                     p.set_z(std::vector<float>{2.f, 5.f});
                                 }));

    Figure ref;
    ref.set_tab_title("client");
    auto& r0 = ref.subplot(1, 2, 1);
    r0.xlim(0, 1);
    r0.ylim(0, 1);
    auto& r1 = ref.subplot3d(1, 2, 2);
    r1.xlim(0, 1);
    r1.ylim(0, 1);
    r1.zlim(0, 1);
    r0.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}).label("first");
    r0.scatter(std::vector<float>{0.f, 1.f}, std::vector<float>{3.f, 4.f}).label("dots");
    r1.scatter3d(std::vector<float>{0.f, 3.f},
                 std::vector<float>{1.f, 4.f},
                 std::vector<float>{2.f, 5.f})
        .label("cloud");

    const Figure* backend = model.live_figure(id);
    ASSERT_TRUE(backend);
    const auto want = state_of(ref);
    const auto got  = state_of(*backend);
    EXPECT_TRUE(want.first == got.first) << explain(want.first, got.first);
    EXPECT_TRUE(want.second == got.second);
}

// Requests do not reach an app's figure: the model refuses them and says why.
TEST(DaemonFigures, AnAppsFigureRefusesRequests)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("app");
    Figure              fig;
    fig.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 0.f});
    auto d = ipc::capture_figure_document(fig, id);
    ASSERT_TRUE(d);
    ASSERT_TRUE(model.attach_document(id, *d));

    std::string why;
    EXPECT_FALSE(model.accepts_requests(id, &why));
    EXPECT_NE(why.find("app"), std::string::npos) << why;
    EXPECT_FALSE(model.accepts_requests(id + 1, &why));
    EXPECT_EQ(why, "Figure not found");

    const auto          before = state_of(*model.live_figure(id));
    doc::fb::AxesStateT st;
    st.title = "changed";
    const std::vector<uint16_t> props{static_cast<uint16_t>(doc::AxesProp::Title)};
    const std::vector<uint8_t>  state = doc::encode(st);
    EXPECT_FALSE(model.set_properties(id, ipc::PropertyNode::Axes, 0, 0, props, state, &why));
    int        code    = 0;
    const auto samples = test::samples_of<LineSeries>(
        [&](auto& l)
        {
            l.set_x(std::vector<float>{5.f});
            l.set_y(std::vector<float>{5.f});
        });
    EXPECT_FALSE(model.set_series_samples(id, 0, samples, &why, &code));
    EXPECT_EQ(code, 403);
    EXPECT_TRUE(state_of(*model.live_figure(id)) == before);
}

// An app's property update after a window was sent its figure: the update
// is diffed against the app's last document and reaches the live figure.
TEST(DaemonFigures, AnAppsPropertyUpdateAfterAWindowWasSentTheFigure)
{
    daemon::FigureStore store;
    daemon::WindowFeed  feed(store);
    const uint64_t      id = store.create_figure("app");
    Figure              fig;
    auto&               ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 0.f});
    ax.title("before");
    auto d = ipc::capture_figure_document(fig, id);
    ASSERT_TRUE(d);
    ASSERT_TRUE(store.attach_document(id, *d));

    const auto docs = feed.documents({id});
    ASSERT_FALSE(docs.empty());

    ax.title("after");
    auto d2 = ipc::capture_figure_document(fig, id);
    ASSERT_TRUE(d2);
    EXPECT_TRUE(store.set_document_properties(id, d2->doc));

    const Figure* live = store.live_figure(id);
    ASSERT_TRUE(live);
    ASSERT_FALSE(live->axes().empty());
    EXPECT_EQ(live->axes()[0]->title(), "after");

    const auto sent = feed.documents({id});
    ASSERT_FALSE(sent.empty());
    auto built = ipc::build_figure(sent[0]);
    ASSERT_TRUE(built);
    ASSERT_FALSE(built->axes().empty());
    EXPECT_EQ(built->axes()[0]->title(), "after");
}

// An app resends a chunked line whole, in blocks (the first replaces, the
// rest append): the window's cache keeps them and builds the same line.
TEST(WindowCache, AChunkedLineResentWholeBuildsTheSame)
{
    Figure             fig;
    auto&              line = fig.subplot(1, 1, 1).chunked_line();
    const size_t       n    = 2 * ipc::DOCUMENT_SAMPLE_BLOCK + 5;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = float(i);
        y[i] = float(i % 13);
    }
    line.append_batch(x, y);

    ipc::FigureDocument cache;
    for (int send = 0; send < 3; ++send)
    {
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        ASSERT_GT(d->samples.size(), 2u);
        if (send == 0)
            cache = *d;   // the first document
        else
        {
            cache.doc = d->doc;   // then the dirty series' samples
            for (auto& s : d->samples)
                cache.store(std::move(s));
        }
        EXPECT_EQ(cache.samples.size(), d->samples.size()) << "send " << send;
        auto built = ipc::build_figure(cache);
        ASSERT_TRUE(built);
        EXPECT_TRUE(state_of(*built) == state_of(fig)) << "send " << send;
        line.append_batch(std::vector<float>{float(n + send)}, std::vector<float>{1.f});
    }
}

// An app's box plot gets a box: the backend's figure cannot take the new
// samples in place, builds itself again with them, and keeps them.
TEST(AppFigures, NewBoxDataIsKept)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("app");
    Figure              fig;
    auto&               box = fig.subplot(1, 1, 1).box_plot();
    box.add_box(1.f, std::vector<float>{1.f, 2.f, 3.f, 4.f});
    auto d = ipc::capture_figure_document(fig, id);
    ASSERT_TRUE(d);
    ASSERT_TRUE(model.attach_document(id, *d));

    box.add_box(2.f, std::vector<float>{5.f, 6.f, 9.f});
    auto blocks = ipc::series_samples(box, 0);
    ASSERT_EQ(blocks.size(), 1u);
    EXPECT_TRUE(model.store_document_samples(id, blocks[0]));
    ASSERT_TRUE(model.live_figure(id));
    EXPECT_TRUE(state_of(*model.live_figure(id)) == state_of(fig));
}

// A window removes a series: the model marks the slot and bumps the revision;
// the windows apply the op themselves, and the updates carry no whole document.
TEST_F(DaemonDocuments, AWindowRemovesASeries)
{
    const uint32_t i    = h->index_of_type("line");
    const uint64_t node = h->rs(i).node_id();
    ASSERT_NE(node, 0u);

    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = node;
    const std::vector<ipc::SeriesOp> ops{remove};

    // The windows apply the op themselves.
    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, ops, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(*h->ref, ops, ipc::OpsMode::Strict)) << why;

    const auto rev = h->model.revision();
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;
    EXPECT_TRUE(h->model.series_removed(h->id, i));
    EXPECT_EQ(h->model.revision(), rev + 1);

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the removal");
}

// An undo: the Create op taken before the removal brings the series back
// through the model, the windows and the reference.
TEST_F(DaemonDocuments, AnUndoCreatesItAgain)
{
    const uint32_t i    = h->index_of_type("line");
    Series&        s    = h->rs(i);
    const uint64_t node = s.node_id();
    ASSERT_NE(node, 0u);

    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(*h->ref, s, create));
    EXPECT_EQ(create.series, node);

    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = node;
    const std::vector<ipc::SeriesOp> removal{remove};
    const std::vector<ipc::SeriesOp> undo{create};

    ASSERT_TRUE(ipc::apply_ops(h->window.cache, removal));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, removal, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(*h->ref, removal, ipc::OpsMode::Strict)) << why;
    ASSERT_TRUE(h->model.apply_ops(h->id, removal, &why)) << why;
    EXPECT_TRUE(h->model.series_removed(h->id, i));

    // The undo: the same series back, through all three sides.
    ASSERT_TRUE(ipc::apply_ops(h->window.cache, undo));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, undo, ipc::OpsMode::Lenient));
    ASSERT_TRUE(ipc::apply_ops(*h->ref, undo, ipc::OpsMode::Strict)) << why;
    ASSERT_TRUE(h->model.apply_ops(h->id, undo, &why)) << why;
    EXPECT_FALSE(h->model.series_removed(h->id, i));

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the undo");
}

// The model refuses what does not apply: a removal of a series it does not
// have, and a creation of one that was never removed.
TEST_F(DaemonDocuments, TheModelRefusesWhatDoesNotApply)
{
    const auto  rev = h->model.revision();
    std::string why;

    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = 999999;
    EXPECT_FALSE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{remove}, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(h->model.revision(), rev);

    // A creation of a series the figure still has: its ID is taken.
    const uint32_t i = h->index_of_type("line");
    Series&        s = h->rs(i);
    ipc::SeriesOp  create;
    ASSERT_TRUE(ipc::create_op_for(*h->ref, s, create));
    EXPECT_FALSE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{create}, &why));
    EXPECT_NE(why.find("is taken"), std::string::npos) << why;
    EXPECT_EQ(h->model.revision(), rev);

    // A move of a series it does not have, or to axes it does not have.
    ipc::SeriesOp move;
    move.kind   = ipc::SeriesOp::Kind::Move;
    move.series = 999999;
    move.axes   = h->rax(0).node_id();
    EXPECT_FALSE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{move}, &why));
    move.series = s.node_id();
    move.axes   = 999999;
    EXPECT_FALSE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{move}, &why));
    EXPECT_EQ(h->model.revision(), rev);
}

// A window moves a series to another axes (the legend's "Move to"): its slot
// keeps its number, now in the new axes, and the series its data, through
// the model, the windows and the reference.
TEST_F(DaemonDocuments, AWindowMovesASeries)
{
    const uint32_t i      = h->index_of("line");
    const uint32_t target = h->layout().series.at(h->index_of("late line")).axes_index;
    ASSERT_NE(h->layout().series.at(i).axes_index, target);
    const size_t   slots  = h->layout().series.size();
    const uint32_t points = h->layout().series.at(i).point_count;

    ipc::SeriesOp move;
    move.kind   = ipc::SeriesOp::Kind::Move;
    move.series = h->rs(i).node_id();
    move.axes   = h->rax(target).node_id();
    move.index  = 0;
    ASSERT_NE(move.series, 0u);
    ASSERT_NE(move.axes, 0u);
    const std::vector<ipc::SeriesOp> ops{move};

    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, ops, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(*h->ref, ops, ipc::OpsMode::Strict, &why)) << why;
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;

    const auto l = h->layout();
    ASSERT_EQ(l.series.size(), slots);
    EXPECT_EQ(l.series.at(i).axes_index, target);
    EXPECT_EQ(l.series.at(i).name, "line");
    EXPECT_EQ(l.series.at(i).type, "line");
    EXPECT_EQ(l.series.at(i).point_count, points);
    EXPECT_FALSE(h->model.series_removed(h->id, i));
    EXPECT_EQ(h->rs(i).node_id(), move.series);

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the move");

    // Its slot still names it.
    ASSERT_TRUE(test::set_series_color(h->model, h->id, i, 0.2f, 0.4f, 0.6f, 1.f));
    h->step("colour after the move",
            {},
            [&] { h->rs(i).color(Color(0.2f, 0.4f, 0.6f, 1.f)); },
            {h->id});
}

// A window built from the model's document shows exactly what it was sent:
// the bridge finds nothing to send (no edits the user did not make).
TEST_F(DaemonDocuments, ABuiltWindowHasNoPropertyEdits)
{
    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(*h->window.figure, h->window.cache.doc, ops));
    for (const auto& op : ops)
        ADD_FAILURE() << "a Set on node kind " << int(op.node) << " (series " << op.series
                      << ", axes " << op.axes << ") with " << op.props.size() << " properties";
}

// A window edits properties (a series' colour and label, an axes' limits, the
// figure's title): the bridge sends them as Set ops by node ID, the model
// applies them (the slot's name follows), and the windows take the result in
// place.  The slot still names the series for a client afterwards.
TEST_F(DaemonDocuments, AWindowsPropertyEditsReachTheModel)
{
    const uint32_t i  = h->index_of("line");
    const uint32_t ai = h->layout().series.at(i).axes_index;
    Series*        ws = nullptr;
    for (const Series* s : ipc::figure_series(*h->window.figure))
        if (s->node_id() == h->rs(i).node_id())
            ws = const_cast<Series*>(s);
    ASSERT_TRUE(ws);
    AxesBase* wa = nullptr;
    h->window.figure->for_each_axes(
        [&](AxesBase* ax)
        {
            if (ax->node_id() == h->rax(ai).node_id())
                wa = ax;
        });
    ASSERT_TRUE(wa);
    auto* wa2 = dynamic_cast<Axes*>(wa);
    ASSERT_TRUE(wa2);

    // The user's edits in the window, and the same through the C++ API on
    // the reference.
    auto edit = [](Figure& f, Series& s, Axes& a)
    {
        s.color(Color(0.9f, 0.1f, 0.2f, 1.f));
        s.label("renamed");
        a.xlim(-3.0, 7.0);
        f.suptitle("edited");
    };
    edit(*h->window.figure, *ws, *wa2);
    edit(*h->ref, h->rs(i), h->r2(ai));

    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(*h->window.figure, h->window.cache.doc, ops));
    ASSERT_FALSE(ops.empty());
    for (const auto& op : ops)
        EXPECT_EQ(op.kind, ipc::SeriesOp::Kind::Set);
    auto names = [&](ipc::PropertyNode node)
    {
        return std::any_of(ops.begin(),
                           ops.end(),
                           [&](const ipc::SeriesOp& op)
                           { return op.node == static_cast<uint8_t>(node); });
    };
    EXPECT_TRUE(names(ipc::PropertyNode::Figure));
    EXPECT_TRUE(names(ipc::PropertyNode::Axes));
    EXPECT_TRUE(names(ipc::PropertyNode::Series));

    // The window's cache takes its own answered ops; the model applies them.
    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    std::string why;
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;
    EXPECT_EQ(h->layout().series.at(i).name, "renamed");

    // Nothing more to send: the window shows what its cache has.
    std::vector<ipc::SeriesOp> again;
    ASSERT_TRUE(ipc::property_ops(*h->window.figure, h->window.cache.doc, again));
    EXPECT_TRUE(again.empty()) << again.size() << " ops after the answer";

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the window's edits");

    ASSERT_TRUE(test::set_series_color(h->model, h->id, i, 0.2f, 0.4f, 0.6f, 1.f));
    h->step("colour after the window's edits",
            {},
            [&] { h->rs(i).color(Color(0.2f, 0.4f, 0.6f, 1.f)); },
            {h->id});
}

// A Set the model cannot apply (a series it does not have) is refused, and
// changes nothing.
TEST_F(DaemonDocuments, AWindowsSetOfAnUnknownSeriesIsRefused)
{
    const uint32_t i = h->index_of("line");
    Series&        s = h->rs(i);
    s.color(Color(0.9f, 0.1f, 0.2f, 1.f));
    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(*h->ref, h->window.cache.doc, ops));
    ASSERT_EQ(ops.size(), 1u);
    ops[0].series = 0xdead;
    std::string why;
    EXPECT_FALSE(h->model.apply_ops(h->id, ops, &why));
    EXPECT_FALSE(why.empty());
}

// A series waiting for its data is the real type in the window (no stand-in
// line): a window's Set of its visibility or of its type's properties is
// applied; its label is taken.
TEST_F(DaemonDocuments, AWindowsSetOnADatalessSeriesIsApplied)
{
    const uint64_t id = model.create_figure("waiting");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "later", "box", 0, s);
    Harness w(model, feed, id);
    ASSERT_TRUE(w.window.figure);
    BoxPlotSeries* ws = nullptr;
    for (const Series* x : ipc::figure_series(*w.window.figure))
        if (x->label() == "later")
            ws = dynamic_cast<BoxPlotSeries*>(const_cast<Series*>(x));
    ASSERT_TRUE(ws);
    ASSERT_NE(ws->node_id(), 0u);
    // The real type, visible: it does not wait for data as a stand-in did.
    ASSERT_TRUE(ws->visible());

    std::string                why;
    std::vector<ipc::SeriesOp> ops;
    ws->visible(false);
    ASSERT_TRUE(ipc::property_ops(*w.window.figure, w.window.cache.doc, ops));
    ASSERT_EQ(ops.size(), 1u);
    EXPECT_TRUE(model.apply_ops(id, ops, &why)) << why;
    // The model took it; the window's copy takes it too, so the next Set
    // diffs only its own property.
    ASSERT_TRUE(ipc::apply_ops(w.window.cache, ops));

    ws->box_width(0.7f);
    ASSERT_TRUE(ipc::property_ops(*w.window.figure, w.window.cache.doc, ops));
    ASSERT_EQ(ops.size(), 1u);
    EXPECT_EQ(ops[0].node, static_cast<uint8_t>(ipc::PropertyNode::SeriesKind));
    why.clear();
    EXPECT_TRUE(model.apply_ops(id, ops, &why)) << why;

    // Back to what the window was sent, then a new label.
    w.window.figure = ipc::build_figure(w.window.cache);
    ASSERT_TRUE(w.window.figure);
    for (const Series* x : ipc::figure_series(*w.window.figure))
        if (x->label() == "later")
            const_cast<Series*>(x)->label("renamed");
    ASSERT_TRUE(ipc::property_ops(*w.window.figure, w.window.cache.doc, ops));
    ASSERT_EQ(ops.size(), 1u);
    ASSERT_TRUE(model.apply_ops(id, ops, &why)) << why;
    EXPECT_EQ(w.layout().series.at(s).name, "renamed");
}

// A window pastes a new series, with a node ID of its own: the model gives it
// a new slot at the end, typed and labelled as the window built it.
TEST_F(DaemonDocuments, AWindowsNewSeriesTakesANewSlot)
{
    const size_t             slots = h->layout().series.size();
    const std::vector<float> x{0.f, 1.f, 2.f};
    const std::vector<float> y{2.f, 1.f, 0.f};
    auto&                    made = h->r2(0).line(x, y).label("pasted");
    made.set_node_id((uint64_t{7} << doc::NODE_COUNTER_BITS) | 1);

    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(*h->ref, made, create));
    const std::vector<ipc::SeriesOp> ops{create};

    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, ops, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;

    const auto l = h->layout();
    ASSERT_EQ(l.series.size(), slots + 1);
    EXPECT_EQ(l.series.back().type, "line");
    EXPECT_EQ(l.series.back().name, "pasted");
    EXPECT_EQ(l.series.back().axes_index, 0u);
    EXPECT_EQ(l.series.back().point_count, 3u);
    EXPECT_FALSE(h->model.series_removed(h->id, static_cast<uint32_t>(slots)));

    int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the paste");
    const auto added = static_cast<uint32_t>(slots);
    ASSERT_TRUE(test::set_series_color(h->model, h->id, added, 1.f, 0.f, 0.f, 1.f));
    h->step("colour of the pasted series",
            {},
            [&] { made.color(Color(1.f, 0.f, 0.f, 1.f)); },
            {h->id});

    // Removed again (its undo): the slot is marked.
    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = create.series;
    const std::vector<ipc::SeriesOp> undo{remove};
    ASSERT_TRUE(ipc::apply_ops(h->window.cache, undo));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, undo, ipc::OpsMode::Lenient));
    ASSERT_TRUE(ipc::apply_ops(*h->ref, undo, ipc::OpsMode::Strict, &why)) << why;
    ASSERT_TRUE(h->model.apply_ops(h->id, undo, &why)) << why;
    EXPECT_TRUE(h->model.series_removed(h->id, static_cast<uint32_t>(slots)));
    // The document no longer lists a removed series; the slot stays marked.
    EXPECT_EQ(h->layout().series.size(), slots);

    full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the paste and its undo");
}

// A window sets the extent of a contour with node coordinates: the extent
// replaces them, so the model has new samples for every window (the sender's
// cache holds the old coordinates too), published with the ops.
TEST_F(DaemonDocuments, AWindowsContourExtentSendsItsNewSamples)
{
    std::vector<float> z(16);
    for (size_t i = 0; i < z.size(); ++i)
        z[i] = static_cast<float>(i % 5);
    auto& made = h->r2(0).contour(z, 4, 4, 3);
    made.set_coordinates(std::vector<float>{0.f, 0.1f, 0.2f, 0.3f},
                         std::vector<float>{0.f, 1.f, 2.f, 3.f});
    made.set_node_id((uint64_t{7} << doc::NODE_COUNTER_BITS) | 2);
    ASSERT_TRUE(made.explicit_coordinates());

    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(*h->ref, made, create));
    const std::vector<ipc::SeriesOp> paste{create};
    ASSERT_TRUE(ipc::apply_ops(h->window.cache, paste));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, paste, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(h->model.apply_ops(h->id, paste, &why)) << why;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    h->expect_same("after the contour's paste");

    ContourSeries* wc = nullptr;
    for (const Series* s : ipc::figure_series(*h->window.figure))
        if (s->node_id() == made.node_id())
            wc = dynamic_cast<ContourSeries*>(const_cast<Series*>(s));
    ASSERT_TRUE(wc);
    ASSERT_TRUE(wc->explicit_coordinates());
    wc->extent(-1.0, 1.0, 0.0, 10.0);
    made.extent(-1.0, 1.0, 0.0, 10.0);
    ASSERT_FALSE(wc->explicit_coordinates());

    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(*h->window.figure, h->window.cache.doc, ops));
    ASSERT_EQ(ops.size(), 1u);
    EXPECT_EQ(ops[0].node, static_cast<uint8_t>(ipc::PropertyNode::SeriesKind));
    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    EXPECT_FALSE(h->feed.samples_waiting(h->id));
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;
    EXPECT_TRUE(h->feed.samples_waiting(h->id)) << "the old coordinates stay in the windows";

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_FALSE(h->feed.samples_waiting(h->id));
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the contour's extent");
    auto rebuilt = ipc::build_figure(h->window.cache);
    ASSERT_TRUE(rebuilt);
    for (const Series* s : ipc::figure_series(*rebuilt))
    {
        if (s->node_id() == made.node_id())
        {
            EXPECT_FALSE(dynamic_cast<const ContourSeries&>(*s).explicit_coordinates());
        }
    }
}

// One request creates a new series and removes it again: the new slot is
// there, removed, with the series' node ID, so a later Create takes it.
TEST_F(DaemonDocuments, ANewSeriesCreatedAndRemovedInOneRequest)
{
    const size_t             slots = h->layout().series.size();
    const std::vector<float> x{0.f, 1.f, 2.f};
    const std::vector<float> y{2.f, 1.f, 0.f};
    auto&                    made = h->r2(0).scatter(x, y).label("brief");
    made.set_node_id((uint64_t{7} << doc::NODE_COUNTER_BITS) | 2);
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(*h->ref, made, create));
    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = create.series;
    h->remove(made);

    std::string why;
    ASSERT_TRUE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{create, remove}, &why)) << why;
    // The document no longer lists the removed series; the slot stays marked.
    ASSERT_EQ(h->layout().series.size(), slots);
    EXPECT_TRUE(h->model.series_removed(h->id, static_cast<uint32_t>(slots)));

    // Its undo brings it back into that slot, typed as it was.
    ASSERT_TRUE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{create}, &why)) << why;
    const auto l = h->layout();
    ASSERT_EQ(l.series.size(), slots + 1);
    EXPECT_FALSE(h->model.series_removed(h->id, static_cast<uint32_t>(slots)));
    EXPECT_EQ(l.series.back().type, "scatter");
    EXPECT_EQ(l.series.back().name, "brief");
}

// A plot-kind change in a window (Remove, then Create of another kind with
// the same node ID): the slot keeps its number and takes the new kind.
TEST_F(DaemonDocuments, APlotKindChangeRetypesTheSlot)
{
    const uint32_t i    = h->index_of("line");
    Series&        old  = h->rs(i);
    const uint64_t node = old.node_id();
    const uint32_t ai   = h->layout().series.at(i).axes_index;
    const size_t   n    = h->layout().series.size();
    ASSERT_EQ(h->layout().series.at(i).type, "line");

    // The reference: a scatter with the line's data, label and node ID in
    // its place.
    Axes&                    axes = h->r2(ai);
    const std::vector<float> x{0.f, 1.f, 2.f, 3.f, 4.f};
    const std::vector<float> y{1.f, 3.f, 2.f, 5.f, 4.f};
    auto&                    sc = axes.scatter(x, y).label("line");
    sc.set_node_id(node);
    size_t place = 0;
    for (size_t k = 0; k < axes.series().size(); ++k)
        if (axes.series()[k].get() == &old)
            place = k;
    h->remove(old);
    axes.move_series(axes.series().size() - 1, place);
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(*h->ref, sc, create));
    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = node;
    const std::vector<ipc::SeriesOp> ops{remove, create};

    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, ops, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;

    const auto l = h->layout();
    ASSERT_EQ(l.series.size(), n);
    EXPECT_EQ(l.series.at(i).type, "scatter");
    EXPECT_EQ(l.series.at(i).name, "line");
    EXPECT_EQ(l.series.at(i).axes_index, ai);
    EXPECT_FALSE(h->model.series_removed(h->id, i));

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after the kind change");
    ASSERT_TRUE(test::set_series_color(h->model, h->id, i, 0.2f, 0.4f, 0.6f, 1.f));
    h->step("colour after the kind change",
            {},
            [&] { sc.color(Color(0.2f, 0.4f, 0.6f, 1.f)); },
            {h->id});
}

// A window's Layout adds an axes: it takes the next client number, after the
// axes the figure already had.
TEST_F(DaemonDocuments, WindowLayoutAddsAnAxesWithTheNextClientIndex)
{
    const uint64_t id = model.create_figure("layout");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "first", "line", 0, s);
    Harness w(model, feed, id);
    ASSERT_TRUE(w.window.figure);

    // The window adds a second axes to its own figure, with an ID of its own.
    Axes& second = w.window.figure->subplot(1, 2, 2);
    second.set_node_id((uint64_t{9} << doc::NODE_COUNTER_BITS) | 1);
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(*w.window.figure, w.window.cache.doc, op));

    std::string why;
    ASSERT_TRUE(model.apply_ops(id, std::vector<ipc::SeriesOp>{op}, &why)) << why;

    EXPECT_TRUE(model.has_axes(id, 1));
    EXPECT_FALSE(model.has_axes(id, 2));
    const auto l = w.layout();
    EXPECT_EQ(l.axes.size(), 2u);
    EXPECT_EQ(l.axes.at(1).twin_of, -1);        // a subplot of its own
    EXPECT_EQ(l.series.at(0).axes_index, 0u);   // the first axes keeps its number
}

// A window's Layout removes an axes: its client number stays taken (calls on
// it fail as on an unknown axes), and the axes that stay keep theirs.
TEST_F(DaemonDocuments, WindowLayoutRemovingAnAxesKeepsTheOthersNumbers)
{
    const uint64_t id = model.create_figure("layout");
    model.add_axes(id);
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "first", "line", 0, s);
    Harness w(model, feed, id);
    ASSERT_TRUE(w.window.figure);
    ASSERT_EQ(w.layout().axes.size(), 2u);

    // The window keeps only the first axes (no series sits on the second):
    // the structure it lists is the whole new one.
    Figure mod;
    mod.set_grid(1, 2);
    mod.subplot(1, 2, 1).set_node_id(w.window.figure->axes()[0]->node_id());
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(mod, w.window.cache.doc, op));

    std::string why;
    ASSERT_TRUE(model.apply_ops(id, std::vector<ipc::SeriesOp>{op}, &why)) << why;

    EXPECT_TRUE(model.has_axes(id, 0));    // the kept axes keeps its number
    EXPECT_FALSE(model.has_axes(id, 1));   // the removed one stays taken
    EXPECT_FALSE(model.has_axes(id, 2));
    const auto l = w.layout();
    // The document lists the axes that stay; the removed one's number stays
    // taken (has_axes above).
    EXPECT_EQ(l.axes.size(), 1u);
    EXPECT_EQ(l.series.at(0).axes_index, 0u);
}

// add_axes after a window's Layout takes the first free grid cell: the cell
// the Layout freed, not one past the axes' count.
TEST_F(DaemonDocuments, AddAxesAfterAWindowLayoutTakesAFreeCell)
{
    const uint64_t id = model.create_figure("layout");
    model.add_axes(id);
    model.add_axes(id);
    Harness w(model, feed, id);
    ASSERT_TRUE(w.window.figure);

    // The window removes the second axes (Figure has no removal of its own).
    Figure mod;
    mod.set_grid(1, 2);
    mod.subplot(1, 2, 1).set_node_id(w.window.figure->axes()[0]->node_id());
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(mod, w.window.cache.doc, op));
    std::string why;
    ASSERT_TRUE(model.apply_ops(id, std::vector<ipc::SeriesOp>{op}, &why)) << why;

    const uint32_t idx = model.add_axes(id);
    EXPECT_EQ(idx, 2u);   // the removed axes' client number stays taken
    const Figure* fig = model.live_figure(id);
    ASSERT_TRUE(fig);
    EXPECT_EQ(fig->grid_rows(), 1);
    EXPECT_EQ(fig->grid_cols(), 2);
    ASSERT_GE(fig->axes().size(), 2u);
    EXPECT_TRUE(fig->axes()[1]);   // the new axes fills the freed cell
}

// A window's Layout adds a twin of an axes: the twin takes the next client
// number and the model finds it again through its host; removing it again
// frees its number the way it frees any axes'.
TEST_F(DaemonDocuments, WindowLayoutTwinsGetTheirOwnClientNumber)
{
    const uint64_t id = model.create_figure("twin layout");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "first", "line", 0, s);
    Harness w(model, feed, id);
    ASSERT_TRUE(w.window.figure);

    // The window gives the axes a twin, with an ID of its own, and sends the
    // new structure.
    Axes& twin = w.window.figure->axes_mut()[0]->twinx();
    twin.set_node_id((uint64_t{9} << doc::NODE_COUNTER_BITS) | 2);
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(*w.window.figure, w.window.cache.doc, op));
    const std::vector<ipc::SeriesOp> ops{op};

    ASSERT_TRUE(ipc::apply_ops(w.window.cache, ops));
    w.window.doc = w.window.cache.doc;
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(*w.window.figure, ops, ipc::OpsMode::Lenient)) << why;
    ASSERT_TRUE(ipc::apply_ops(*w.ref, ops, ipc::OpsMode::Strict)) << why;
    ASSERT_TRUE(model.apply_ops(id, ops, &why)) << why;

    // The twin follows its host in the client numbering, and the model finds
    // it again through the host.
    EXPECT_TRUE(model.has_axes(id, 1));
    bool created = true;
    EXPECT_EQ(model.add_twin_axes(id, 0, &created), 1);
    EXPECT_FALSE(created);
    const auto l = w.layout();
    ASSERT_GE(l.axes.size(), 2u);
    EXPECT_EQ(l.axes.at(1).twin_of, 0);

    // The window removes the twin again: its number goes the way any axes'.
    w.window.figure->axes_mut()[0]->remove_twin();
    ipc::SeriesOp drop;
    ASSERT_TRUE(ipc::layout_op(*w.window.figure, w.window.cache.doc, drop));
    const std::vector<ipc::SeriesOp> removal{drop};
    ASSERT_TRUE(ipc::apply_ops(w.window.cache, removal));
    w.window.doc = w.window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*w.window.figure, removal, ipc::OpsMode::Lenient)) << why;
    ASSERT_TRUE(ipc::apply_ops(*w.ref, removal, ipc::OpsMode::Strict)) << why;
    ASSERT_TRUE(model.apply_ops(id, removal, &why)) << why;
    EXPECT_FALSE(model.has_axes(id, 1));
}

// An app's figure refuses ops too: the model has no Figure of its own to change.
TEST(DaemonFigures, AnAppsFigureRefusesOps)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("app");
    Figure              fig;
    fig.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 0.f});
    auto d = ipc::capture_figure_document(fig, id);
    ASSERT_TRUE(d);
    ASSERT_TRUE(model.attach_document(id, *d));

    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = 1;
    std::string why;
    EXPECT_FALSE(model.apply_ops(id, std::vector<ipc::SeriesOp>{remove}, &why));
    EXPECT_FALSE(why.empty());
}

// A Samples op: the line takes the new samples in place everywhere (the window
// keeps its series object), and the backend sends the series' samples again.
TEST_F(DaemonDocuments, ASamplesOpReplacesInPlaceEverywhere)
{
    const uint32_t i    = h->index_of_type("line");
    const uint64_t node = h->rs(i).node_id();
    ASSERT_NE(node, 0u);

    // New samples: a scratch line of six points, different from the fixture's.
    Figure      scratch;
    LineSeries& fresh =
        scratch.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f, 5.f},
                                      std::vector<float>{6.f, 5.f, 4.f, 3.f, 2.f, 1.f});
    ipc::SeriesOp samples;
    samples.kind    = ipc::SeriesOp::Kind::Samples;
    samples.series  = node;
    samples.samples = doc::encode_samples(fresh);
    ASSERT_EQ(samples.samples.size(), 1u);
    const std::vector<ipc::SeriesOp> ops{samples};

    // The window's series object, before the op.
    const Series* before = nullptr;
    for (const Series* s : ipc::figure_series(*h->window.figure))
        if (s->node_id() == node)
            before = s;
    ASSERT_TRUE(before);

    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, ops, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(*h->ref, ops, ipc::OpsMode::Strict)) << why;
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;

    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    h->expect_same("after Samples");

    // The window took the samples in place: its series is still the same object.
    const Series* after = nullptr;
    for (const Series* s : ipc::figure_series(*h->window.figure))
        if (s->node_id() == node)
            after = s;
    ASSERT_TRUE(after);
    EXPECT_EQ(after, before) << "the window's series was rebuilt";
    const auto* wl = dynamic_cast<const LineSeries*>(after);
    ASSERT_TRUE(wl);
    EXPECT_EQ(wl->point_count(), 6u);
}

// A Points op: the series takes the points in place everywhere (the windows
// apply the op themselves; the backend sends no samples), and the reference
// keeps its object.
TEST_F(DaemonDocuments, APointsOpRewritesInPlaceEverywhere)
{
    const uint32_t i = h->index_of_type("line");
    Series&        s = h->rs(i);
    ASSERT_GE(point_count_of(s), 2u) << "point 1 must exist";
    const uint64_t node = s.node_id();

    // One new point: a scratch line of one point.
    Figure      scratch;
    LineSeries& one =
        scratch.subplot(1, 1, 1).line(std::vector<float>{9.f}, std::vector<float>{7.f});
    ipc::SeriesOp points;
    points.kind    = ipc::SeriesOp::Kind::Points;
    points.series  = node;
    points.index   = 1;
    points.samples = {doc::encode_points(one, 0, 1)};
    ASSERT_EQ(points.samples.size(), 1u);
    const std::vector<ipc::SeriesOp> ops{points};

    ASSERT_TRUE(ipc::apply_ops(h->window.cache, ops));
    h->window.doc = h->window.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(*h->window.figure, ops, ipc::OpsMode::Lenient));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(*h->ref, ops, ipc::OpsMode::Strict)) << why;
    ASSERT_TRUE(h->model.apply_ops(h->id, ops, &why)) << why;

    // The reference kept its object, and point 1 has the new x and y.
    EXPECT_EQ(&h->rs(i), &s);
    const LineSeries& ref_line = h->rs_as<LineSeries>(i);
    ASSERT_GE(ref_line.y_data().size(), 2u);
    EXPECT_FLOAT_EQ(ref_line.x_data()[1], 9.f);
    EXPECT_FLOAT_EQ(ref_line.y_data()[1], 7.f);

    const int full = h->window.full;
    for (auto& u :
         h->feed.window_updates(std::vector<uint64_t>{h->id}, 1, [](uint64_t) { return true; }))
        h->window.feed(u.messages);
    EXPECT_EQ(h->window.full, full) << "the updates carried a whole document";
    h->expect_same("after Points");
}

// A Points op that reaches past the last point is refused: the model changes
// nothing, not even the revision.
TEST_F(DaemonDocuments, APointsOpPastTheEndIsRefused)
{
    const uint32_t i = h->index_of_type("line");
    Series&        s = h->rs(i);
    const size_t   n = point_count_of(s);
    ASSERT_GE(n, 1u);

    // A two-point buffer at the last point reaches one point past the end.
    Figure      scratch;
    LineSeries& two =
        scratch.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f}, std::vector<float>{0.f, 1.f});
    ipc::SeriesOp points;
    points.kind    = ipc::SeriesOp::Kind::Points;
    points.series  = s.node_id();
    points.index   = n - 1;
    points.samples = {doc::encode_points(two, 0, 2)};
    ASSERT_EQ(points.samples.size(), 1u);

    const auto  rev = h->model.revision();
    std::string why;
    EXPECT_FALSE(h->model.apply_ops(h->id, std::vector<ipc::SeriesOp>{points}, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(h->model.revision(), rev);
}

// subplot(2, 1, 2) as the first one landed in the upper cell.
TEST(DaemonFigures, ASubplotIsInTheCellThatWasAskedFor)
{
    daemon::FigureStore model;
    const uint64_t      id      = model.create_figure("grid");
    bool                created = false;
    const auto          cell    = [&](int rows, int cols, int index)
    {
        const int32_t axes = model.add_subplot(id, rows, cols, index, false, &created);
        EXPECT_GE(axes, 0);
        return axes;
    };
    const int32_t low = cell(2, 2, 3);
    EXPECT_TRUE(created);
    EXPECT_EQ(cell(2, 2, 3), low);   // the same again
    EXPECT_FALSE(created);
    EXPECT_NE(cell(2, 2, 2), low);
    const auto bytes = ipc::encode_figure_doc(*model.live_figure(id));
    const auto doc   = doc::decode<doc::fb::FigureDocT>(bytes);
    ASSERT_TRUE(doc);
    ASSERT_EQ(doc->axes.size(), 2u);
    EXPECT_EQ(doc->axes[0]->cell, 1);
    EXPECT_EQ(doc->axes[1]->cell, 2);

    for (const auto [rows, cols, index] : {std::array{2, 2, 5}, {2, 2, 0}, {0, 2, 1}, {2, -1, 1}})
        EXPECT_EQ(model.add_subplot(id, rows, cols, index, false, &created), -1) << index;
    EXPECT_EQ(ipc::encode_figure_doc(*model.live_figure(id)), bytes);
}

// A new tab, or one that a program closes: the other figures of the window
// stay the objects they are, wherever the user put them.
TEST(FigureDocuments, FiguresOfTheWindowStayWhenTheListChanges)
{
    FigureRegistry registry;
    const FigureId own    = registry.register_figure(std::make_unique<Figure>(FigureConfig{}));
    const auto     listed = [](uint64_t id)
    {
        ipc::SnapshotFigureState s;
        s.figure_id = id;
        return s;
    };
    const auto build = [](const ipc::SnapshotFigureState& s)
    { return s.figure_id == 9 ? nullptr : std::make_unique<Figure>(FigureConfig{}); };
    std::vector<FigureId> ids;
    std::vector<uint64_t> built;

    std::vector<ipc::SnapshotFigureState> list{listed(1), listed(2)};
    auto change = agent::follow_list(registry, list, {}, build, ids, built);
    EXPECT_EQ(change.added, ids);
    EXPECT_TRUE(change.gone.empty());
    const Figure* const one = registry.get(ids[0]);
    const Figure* const two = registry.get(ids[1]);

    list.push_back(listed(3));
    change = agent::follow_list(registry, list, {}, build, ids, built);
    EXPECT_EQ(change.added.size(), 1u);
    EXPECT_TRUE(change.gone.empty());
    EXPECT_EQ(registry.get(ids[0]), one);
    EXPECT_EQ(registry.get(ids[1]), two);

    // 1 goes, 2 must be built again, 9 does not build: it is asked for again
    // the next time.
    const std::vector<FigureId> before = ids;
    list                               = {listed(2), listed(3), listed(9)};
    const uint64_t broken              = 2;
    change = agent::follow_list(registry, list, {&broken, 1}, build, ids, built);
    EXPECT_EQ(change.gone, (std::vector<FigureId>{before[0], before[1]}));
    EXPECT_EQ(ids[1], before[2]);
    EXPECT_EQ(built, (std::vector<uint64_t>{2, 3, 0}));
    const std::vector<FigureId> last = ids;
    change                           = agent::follow_list(registry, list, {}, build, ids, built);
    EXPECT_EQ(change.gone, std::vector<FigureId>{last[2]});
    EXPECT_NE(registry.get(own), nullptr);
}

// An animated program sent each series whole for every frame, also when it had
// only added points.
TEST(FigureDocuments, OnlyAddedPointsAreSentAgain)
{
    const auto check = [](auto series, auto copy)
    {
        for (int i = 0; i < 5000; ++i)
            series.append(1.7e9 + 0.25 * i, 0.1 * i);
        ipc::SentSamples sent;
        const auto       sync = [&]
        {
            size_t bytes = 0;
            for (const auto& block : ipc::changed_samples(series, 0, sent))
            {
                bytes += block.data.size();
                EXPECT_TRUE(ipc::apply_series_samples(copy, block));
            }
            EXPECT_EQ(doc::encode_samples(copy), doc::encode_samples(series));
            return bytes;
        };
        EXPECT_GT(sync(), 40'000u);
        EXPECT_EQ(sync(), 0u);
        series.append(1.7e9 + 1250.0, 1.0);
        EXPECT_LT(sync(), 1'000u);
        // A rolling window: one more at the end, some fewer at the start.
        series.append(1.7e9 + 1250.25, 2.0);
        series.trim_to_max_points(4000);
        EXPECT_LT(sync(), 1'000u);
        // Everything else is sent whole.
        series.trim_to_max_points(3000);
        EXPECT_GT(sync(), 20'000u);
        const std::vector<float> x{1.f, 2.f}, y{3.f, 4.f};
        series.set_x(x);
        series.set_y(y);
        EXPECT_GT(sync(), 0u);
        series.append(3.0f, 5.0f);
        sync();
        for (int i = 0; i < 100; ++i)   // past everything that was sent
            series.append(4.0f + float(i), 5.0f);
        series.trim_to_max_points(10);
        sync();
    };
    check(LineSeries{}, LineSeries{});
    check(ScatterSeries{}, ScatterSeries{});
}
