// REQ_SET_PROPERTIES, property by property: a client that sets a property of
// a node gets in the backend's Figure, and in a window's, what the same change
// made through the C++ API gives.  The cases are generated from the schema
// (doc_state_tests.inc, as in test_doc_state.cpp); the helpers here send each
// one as the message.  A node type a client cannot make is skipped.

#include <gtest/gtest.h>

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
#include <string>

#include "agent/live_series_index.hpp"
#include "agent/snapshot_figure_builder.hpp"
#include "daemon/figure_model.hpp"
#include "doc/doc_state.hpp"
#include "doc_fixture.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ui/app/figure_snapshot.hpp"

using namespace spectra;
using namespace spectra::doc;

namespace
{

// Document and samples of @p f, for comparing two figures.
std::pair<std::vector<uint8_t>, std::vector<std::vector<uint8_t>>> state_of(const Figure& f)
{
    auto d = ipc::capture_figure_document(f, 1);
    EXPECT_TRUE(d);
    if (!d)
        return {};
    std::vector<std::vector<uint8_t>> s;
    for (auto& x : d->samples)
        s.push_back(std::move(x.data));
    return {std::move(d->doc), std::move(s)};
}

// Which properties of two FigureDoc buffers differ, for failure messages.
std::string explain(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    const auto x = decode<fb::FigureDocT>(a);
    const auto y = decode<fb::FigureDocT>(b);
    if (!x || !y)
        return "a document does not decode";
    std::string out;
    if (x->figure && y->figure)
        out += "figure: " + prop_names<fb::FigureStateT>(diff(*x->figure, *y->figure));
    if (x->axes.size() != y->axes.size() || x->series.size() != y->series.size())
        return out + "; axes or series count";
    for (size_t i = 0; i < x->axes.size(); ++i)
    {
        const auto& p = x->axes[i]->axes;
        const auto& q = y->axes[i]->axes;
        if (p.AsAxesState() && q.AsAxesState())
        {
            auto lim = [](const auto& l)
            {
                return l ? std::to_string(l->lower()) + ".." + std::to_string(l->upper())
                         : std::string("auto");
            };
            const auto& u = *p.AsAxesState();
            const auto& v = *q.AsAxesState();
            out += "; axes " + std::to_string(i) + ": " + prop_names<fb::AxesStateT>(diff(u, v));
            if (lim(u.x_limits) != lim(v.x_limits))
                out += " (x " + lim(u.x_limits) + " vs " + lim(v.x_limits) + ")";
        }
        if (p.AsAxes3DState() && q.AsAxes3DState())
            out += "; axes " + std::to_string(i) + ": "
                   + prop_names<fb::Axes3DStateT>(diff(*p.AsAxes3DState(), *q.AsAxes3DState()));
    }
    for (size_t i = 0; i < x->series.size(); ++i)
    {
        const auto& p = *x->series[i];
        const auto& q = *y->series[i];
        if (p.series && q.series)
        {
            const auto n = prop_names<fb::SeriesStateT>(diff(*p.series, *q.series));
            if (!n.empty())
                out += "; series " + std::to_string(i) + ": " + n;
        }
#define SPECTRA_EXPLAIN_KIND(State, Class)                                                       \
    if (p.kind.As##State() && q.kind.As##State())                                                \
    {                                                                                            \
        const auto n = prop_names<fb::State##T>(diff(*p.kind.As##State(), *q.kind.As##State())); \
        if (!n.empty())                                                                          \
            out += "; series " + std::to_string(i) + " (" #State "): " + n;                      \
    }
        SPECTRA_DOC_SERIES_KIND(SPECTRA_EXPLAIN_KIND)
#undef SPECTRA_EXPLAIN_KIND
    }
    return out;
}

// A window that shows one figure, fed what the model sends (as
// spectra-window does, src/agent/main.cpp).
struct Window
{
    std::unique_ptr<Figure> figure;
    ipc::FigureDocument     cache;
    ipc::DocumentReceiver   receiver;
    int                     full = 0, rebuilds = 0;

    void feed(const std::vector<ipc::Message>& messages)
    {
        for (const auto& m : messages)
        {
            auto event = receiver.receive(m);
            if (!event)
                continue;
            using Kind = ipc::DocumentReceiver::Event::Kind;
            switch (event->kind)
            {
                case Kind::Full:
                    if (event->series_from)
                    {
                        ASSERT_TRUE(ipc::keep_samples(cache, event->document, *event->series_from));
                    }
                    cache  = std::move(event->document);
                    figure = ipc::build_figure(cache);
                    ASSERT_TRUE(figure);
                    ++full;
                    break;
                case Kind::Properties:
                {
                    ASSERT_TRUE(figure);
                    const auto before = cache.doc;
                    cache.doc         = event->document.doc;
                    if (!ipc::update_figure(*figure, before, cache.doc))
                    {
                        figure = ipc::build_figure(cache);
                        ++rebuilds;
                    }
                    break;
                }
                case Kind::Samples:
                    ASSERT_TRUE(figure);
                    cache.store(event->samples);
                    if (!ipc::apply_figure_samples(*figure, event->samples))
                    {
                        figure = ipc::build_figure(cache);
                        ++rebuilds;
                    }
                    break;
            }
        }
    }
};

// A client's figure with every node type the old requests can make, a
// window that shows it, and the reference: the same figure, changed through
// the C++ API only.
struct Harness
{
    daemon::FigureModel     model;
    uint64_t                id = 0;
    Window                  window;
    std::unique_ptr<Figure> ref;

    Harness()
    {
        Figure fig;
        test::build_fixture_figure(fig);
        ipc::StateSnapshotPayload snap;
        snap.figures.push_back(figure_to_snapshot(fig, 0));
        const auto ids = model.load_snapshot(snap);
        EXPECT_EQ(ids.size(), 1u);
        if (ids.empty())
            return;
        id              = ids[0];
        const auto docs = model.documents({id});
        EXPECT_EQ(docs.size(), 1u);
        if (docs.empty())
            return;
        window.feed(ipc::document_messages(docs[0], 1, 1, 1));
        ref = ipc::build_figure(docs[0]);
    }

    ipc::SnapshotFigureState layout() { return model.snapshot({id}).figures.at(0); }

    AxesBase* axes(uint32_t i)
    {
        const auto l = layout();
        return agent::live_axes_at(*ref, i, &l);
    }
    size_t  axes_count() { return layout().axes.size(); }
    size_t  series_count() { return layout().series.size(); }
    Series* series(uint32_t i)
    {
        const auto             l = layout();
        agent::LiveSeriesIndex w;
        if (!agent::locate_live_series(l, i, w))
            return nullptr;
        AxesBase* a = agent::live_axes_at(*ref, w.axes_index, &l);
        return a && w.series_index < a->series().size() ? a->series_mut()[w.series_index].get()
                                                        : nullptr;
    }

    // Sends the request, publishes it as publish_to_windows() does, and
    // compares the backend's and the window's figure with the reference.
    void send(ipc::PropertyNode            node,
              uint32_t                     index,
              uint32_t                     annotation,
              const std::vector<uint16_t>& props,
              const std::vector<uint8_t>&  state,
              const std::string&           what)
    {
        // Through the codec, as a client's message arrives.
        ipc::ReqSetPropertiesPayload req;
        req.figure_id  = id;
        req.node       = node;
        req.index      = index;
        req.annotation = annotation;
        req.props      = props;
        req.state      = state;
        const auto got = ipc::decode_req_set_properties(ipc::encode_req_set_properties(req));
        ASSERT_TRUE(got) << what;

        std::string why;
        ASSERT_TRUE(model.set_properties(got->figure_id,
                                         got->node,
                                         got->index,
                                         got->annotation,
                                         got->props,
                                         got->state,
                                         &why))
            << what << ": " << why;
        ipc::StateDiffPayload none, rest;
        const uint64_t        changed[] = {id};
        const int             full      = window.full;
        for (auto& u : model.window_updates(none, 1, rest, [](uint64_t) { return true; }, changed))
            window.feed(u.messages);
        EXPECT_EQ(window.full, full) << what << ": a property change sent the whole figure";
        EXPECT_EQ(window.rebuilds, 0) << what << ": the window had to rebuild";
        window.rebuilds = 0;

        const Figure* backend = model.live_figure(id);
        ASSERT_TRUE(backend && window.figure) << what;
        const auto want = state_of(*ref);
        auto       same = [&](const Figure& f, const char* whose)
        {
            const auto got = state_of(f);
            EXPECT_TRUE(want.first == got.first) << what << ": " << whose << " document differs ("
                                                 << explain(want.first, got.first) << ")";
            EXPECT_TRUE(want.second == got.second) << what << ": " << whose << " samples differ";
        };
        same(*backend, "the backend's");
        same(*window.figure, "the window's");
        auto rebuilt = ipc::build_figure(window.cache);
        ASSERT_TRUE(rebuilt) << what;
        same(*rebuilt, "the window cache's");
    }
};

// Where a node of state type S is in the harness's figure: its C++ object in
// the reference and how a request names it.  Null when the figure has none
// (a type the old requests cannot make).
struct Where
{
    ipc::PropertyNode node       = ipc::PropertyNode::Figure;
    uint32_t          index      = 0;
    uint32_t          annotation = 0;
};

template <class S>
struct Node;

template <>
struct Node<fb::FigureStateT>
{
    static Figure* find(Harness& h, Where& w)
    {
        w.node = ipc::PropertyNode::Figure;
        return h.ref.get();
    }
};

template <class A>
A* find_axes(Harness& h, Where& w)
{
    w.node = ipc::PropertyNode::Axes;
    for (uint32_t i = 0; i < h.axes_count(); ++i)
        if (auto* a = dynamic_cast<A*>(h.axes(i)))
        {
            w.index = i;
            return a;
        }
    return nullptr;
}

template <>
struct Node<fb::AxesStateT>
{
    static Axes* find(Harness& h, Where& w) { return find_axes<Axes>(h, w); }
};

template <>
struct Node<fb::Axes3DStateT>
{
    static Axes3D* find(Harness& h, Where& w) { return find_axes<Axes3D>(h, w); }
};

template <>
struct Node<fb::AnnotationStateT>
{
    static TextAnnotation* find(Harness& h, Where& w)
    {
        w.node = ipc::PropertyNode::Annotation;
        for (uint32_t i = 0; i < h.axes_count(); ++i)
            if (auto* a = dynamic_cast<Axes*>(h.axes(i)); a && !a->annotations().empty())
            {
                w.index      = i;
                w.annotation = 0;
                return a->annotations()[0].get();
            }
        return nullptr;
    }
};

template <>
struct Node<fb::SeriesStateT>
{
    static Series* find(Harness& h, Where& w)
    {
        w.node  = ipc::PropertyNode::Series;
        w.index = 0;
        return h.series(0);
    }
};

template <class T>
struct KindNode
{
    static T* find(Harness& h, Where& w)
    {
        w.node = ipc::PropertyNode::SeriesKind;
        for (uint32_t i = 0; i < h.series_count(); ++i)
            if (auto* s = dynamic_cast<T*>(h.series(i)))
            {
                w.index = i;
                return s;
            }
        return nullptr;
    }
};

#define SPECTRA_KIND_NODE(State, Class)         \
    template <>                                 \
    struct Node<fb::State##T> : KindNode<Class> \
    {                                           \
    };
SPECTRA_DOC_SERIES_KIND(SPECTRA_KIND_NODE)
#undef SPECTRA_KIND_NODE

template <class P>
std::vector<uint16_t> ids_of(const std::vector<P>& props)
{
    std::vector<uint16_t> out;
    for (const auto p : props)
        out.push_back(static_cast<uint16_t>(p));
    return out;
}

// Sets @p props of the node of type S to their values in @p s: in the
// reference through the C++ API, and in the backend through the message.
template <class S>
void set(Harness&                                          h,
         const S&                                          s,
         const std::vector<typename StateTraits<S>::Prop>& props,
         const std::string&                                what)
{
    Where w;
    auto* node = Node<S>::find(h, w);
    if (!node)
        GTEST_SKIP() << "a client cannot make a " << StateTraits<S>::cpp_type;
    S now = capture(*node);
    copy_props(now, s, props);
    apply(now, *node);
    h.send(w.node, w.index, w.annotation, ids_of(props), encode(s), what);
}

// ─── The helpers the generated cases call ───────────────────────────────────

// Every property at once, to the type's defaults.
template <class S>
void check_defaults()
{
    Harness h;
    ASSERT_TRUE(h.ref);
    std::vector<typename StateTraits<S>::Prop> all;
    for (const auto& p : StateTraits<S>::props)
        all.push_back(static_cast<typename StateTraits<S>::Prop>(p.id));
    set(h, S{}, all, "every property to its default");
}

template <class S>
void check_state(const S& s)
{
    Harness h;
    ASSERT_TRUE(h.ref);
    set(h, s, diff(S{}, s), "a state");
}

template <class S>
void check_reset(const S& s)
{
    Harness h;
    ASSERT_TRUE(h.ref);
    const auto props = diff(S{}, s);
    set(h, s, props, "a state");
    set(h, S{}, props, "the same properties back to the defaults");
}

template <class S, class P>
void check_property(const S& s, P prop)
{
    ASSERT_EQ(diff(S{}, s), std::vector<P>{prop});
    check_state(s);
}

}   // namespace

#include "doc/generated/doc_state_tests.inc"

// ─── What the generated cases do not cover ──────────────────────────────────

namespace
{

ipc::ReqSetPropertiesPayload label_request(uint64_t figure_id, uint32_t series, std::string label)
{
    fb::SeriesStateT s;
    s.label = std::move(label);
    ipc::ReqSetPropertiesPayload req;
    req.figure_id = figure_id;
    req.node      = ipc::PropertyNode::Series;
    req.index     = series;
    req.props     = {static_cast<uint16_t>(SeriesProp::Label)};
    req.state     = encode(s);
    return req;
}

bool send(daemon::FigureModel& model, const ipc::ReqSetPropertiesPayload& r, std::string* why)
{
    return model.set_properties(r.figure_id, r.node, r.index, r.annotation, r.props, r.state, why);
}

}   // namespace

TEST(SetProperties, PayloadRoundTrips)
{
    auto req       = label_request(7, 3, "x");
    req.node       = ipc::PropertyNode::Annotation;
    req.annotation = 2;
    const auto got = ipc::decode_req_set_properties(ipc::encode_req_set_properties(req));
    ASSERT_TRUE(got);
    EXPECT_EQ(got->figure_id, 7u);
    EXPECT_EQ(got->node, ipc::PropertyNode::Annotation);
    EXPECT_EQ(got->index, 3u);
    EXPECT_EQ(got->annotation, 2u);
    EXPECT_EQ(got->props, req.props);
    EXPECT_EQ(got->state, req.state);
    EXPECT_FALSE(ipc::decode_req_set_properties(std::vector<uint8_t>{1, 2, 3}));
}

// Every refusal says why and leaves the figure as it was.
TEST(SetProperties, BadRequestsAreRefusedWithAReason)
{
    daemon::FigureModel model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "line", "line", 0, s);
    model.set_series_data(id, s, {0.f, 1.f, 1.f, 2.f});
    const auto before = state_of(*model.live_figure(id));

    auto refused = [&](ipc::ReqSetPropertiesPayload r, const std::string& reason)
    {
        std::string why;
        EXPECT_FALSE(send(model, r, &why)) << reason;
        EXPECT_NE(why.find(reason), std::string::npos) << "got: " << why;
        EXPECT_TRUE(state_of(*model.live_figure(id)) == before) << reason;
    };
    refused(label_request(id + 1, 0, "x"), "not found");
    refused(label_request(id, 4, "x"), "no series 4");
    auto r  = label_request(id, 0, "x");
    r.node  = ipc::PropertyNode::Axes;
    r.index = 3;
    refused(r, "no axes 3");
    r.index = 0;
    r.node  = ipc::PropertyNode::Annotation;
    refused(r, "no annotation 0");
    r       = label_request(id, 0, "x");
    r.props = {999};
    refused(r, "property ID");
    r       = label_request(id, 0, "x");
    r.state = {1, 2, 3, 4};
    refused(r, "does not verify");
}

// A statistics series before its data is a hidden stand-in: its own
// properties wait for the data, and the client's visibility is kept for it.
TEST(SetProperties, AStatisticsSeriesWithoutDataKeepsTheClientsValues)
{
    daemon::FigureModel model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "bars", "bar", 0, s);

    std::string   why;
    fb::BarStateT bar;
    bar.bar_width = 0.25f;
    ipc::ReqSetPropertiesPayload k;
    k.figure_id = id;
    k.node      = ipc::PropertyNode::SeriesKind;
    k.index     = s;
    k.props     = {static_cast<uint16_t>(BarProp::BarWidth)};
    k.state     = encode(bar);
    EXPECT_FALSE(send(model, k, &why));
    EXPECT_NE(why.find("no data yet"), std::string::npos) << why;

    fb::SeriesStateT st;
    st.visible = false;
    st.label   = "hidden bars";
    ipc::ReqSetPropertiesPayload v;
    v.figure_id = id;
    v.node      = ipc::PropertyNode::Series;
    v.index     = s;
    v.props     = {static_cast<uint16_t>(SeriesProp::Visible),
                   static_cast<uint16_t>(SeriesProp::Label)};
    v.state     = encode(st);
    ASSERT_TRUE(send(model, v, &why)) << why;

    // The stand-in stays hidden; the snapshot reports the client's values.
    const auto snap = model.snapshot({id}).figures.at(0);
    ASSERT_EQ(snap.series.size(), 1u);
    EXPECT_FALSE(snap.series[0].visible);
    EXPECT_EQ(snap.series[0].name, "hidden bars");
    EXPECT_EQ(snap.series[0].type, "bar");
}

// A client's line style is its own from then on: the snapshot no longer
// reports the type's default (SERIES_STYLE_UNSET).
TEST(SetProperties, AStyleSetByIdIsTheClients)
{
    daemon::FigureModel model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "line", "line", 0, s);
    model.set_series_data(id, s, {0.f, 1.f, 1.f, 2.f});
    EXPECT_EQ(model.snapshot({id}).figures.at(0).series.at(0).line_style, ipc::SERIES_STYLE_UNSET);

    fb::SeriesStateT st;
    st.line_style = fb::LineStyle::Dotted;
    ipc::ReqSetPropertiesPayload r;
    r.figure_id = id;
    r.node      = ipc::PropertyNode::Series;
    r.index     = s;
    r.props     = {static_cast<uint16_t>(SeriesProp::LineStyle)};
    r.state     = encode(st);
    std::string why;
    ASSERT_TRUE(send(model, r, &why)) << why;
    EXPECT_NE(model.snapshot({id}).figures.at(0).series.at(0).line_style, ipc::SERIES_STYLE_UNSET);
}

namespace
{

// A bar's data as its client sends it (the snapshot's encoding).
std::vector<float> bar_data(std::vector<float> heights)
{
    Axes               ax;
    std::vector<float> x(heights.size());
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = float(i);
    ipc::SnapshotSeriesState ss;
    EXPECT_TRUE(encode_snapshot_series_data(ax.bar(x, heights), ss));
    return ss.data;
}

ipc::ReqSetPropertiesPayload series_request(uint64_t                figure_id,
                                            uint32_t                series,
                                            const fb::SeriesStateT& s,
                                            std::vector<SeriesProp> props)
{
    ipc::ReqSetPropertiesPayload req;
    req.figure_id = figure_id;
    req.node      = ipc::PropertyNode::Series;
    req.index     = series;
    for (auto p : props)
        req.props.push_back(static_cast<uint16_t>(p));
    req.state = encode(s);
    return req;
}

}   // namespace

// New data builds a statistics series again: what every series has, set by
// ID, stays; styles no client set are the new type's own.
TEST(SetProperties, NewDataKeepsWhatWasSetById)
{
    daemon::FigureModel model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t built = 0, standin = 0;
    model.add_series_with_diff(id, "built", "bar", 0, built);
    model.add_series_with_diff(id, "later", "bar", 0, standin);
    model.set_series_data(id, built, bar_data({1.f, 2.f, 3.f}));

    fb::SeriesStateT st;
    st.label                   = "kept";
    st.show_in_legend          = false;
    st.excluded_from_autoscale = true;
    const std::vector<SeriesProp> props{SeriesProp::Label,
                                        SeriesProp::ShowInLegend,
                                        SeriesProp::ExcludedFromAutoscale};
    std::string                   why;
    ASSERT_TRUE(send(model, series_request(id, built, st, props), &why)) << why;
    ASSERT_TRUE(send(model, series_request(id, standin, st, props), &why)) << why;

    model.set_series_data(id, built, bar_data({3.f, 2.f, 1.f, 4.f}));
    model.set_series_data(id, standin, bar_data({5.f, 6.f}));

    const Figure* fig = model.live_figure(id);
    ASSERT_TRUE(fig);
    const auto& list = fig->axes().at(0)->series();
    ASSERT_EQ(list.size(), 2u);
    const auto bar_defaults = capture(static_cast<const Series&>(BarSeries{}));
    for (const auto& s : list)
    {
        ASSERT_TRUE(dynamic_cast<const BarSeries*>(s.get()));
        const auto now = capture(*s);
        EXPECT_EQ(now.label, "kept");
        EXPECT_FALSE(now.show_in_legend);
        EXPECT_TRUE(now.excluded_from_autoscale);
        EXPECT_TRUE(now.visible);
        EXPECT_EQ(now.line_style, bar_defaults.line_style);
        EXPECT_EQ(now.marker_style, bar_defaults.marker_style);
    }
}

// A series its axes cannot draw keeps the name a client gives it, as with
// REQ_UPDATE_PROPERTY label; its other properties are refused.
TEST(SetProperties, ASeriesThatIsNotDrawnKeepsItsName)
{
    daemon::FigureModel model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "cloud", "scatter3d", 0, s);

    fb::SeriesStateT st;
    st.label = "renamed";
    std::string why;
    ASSERT_TRUE(send(model, series_request(id, s, st, {SeriesProp::Label}), &why)) << why;
    EXPECT_EQ(model.snapshot({id}).figures.at(0).series.at(0).name, "renamed");

    st.visible = false;
    EXPECT_FALSE(send(model, series_request(id, s, st, {SeriesProp::Visible}), &why));
    EXPECT_NE(why.find("is not drawn"), std::string::npos) << why;
}
