// REQ_SET_PROPERTIES, property by property: a client that sets a property of
// a node gets in the backend's Figure, and in a window's, what the same change
// made through the C++ API gives.  The cases are generated from the schema
// (doc_state_tests.inc, as in test_doc_state.cpp); the helpers here send each
// one as the message.  A node type a client cannot make is skipped.

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <memory>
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
#include <string>

#include "daemon/figure_store.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "doc_fixture.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "model_edits.hpp"
#include "support/series_samples.hpp"

using namespace spectra;
using namespace spectra::doc;
using spectra::test::samples_of;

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
        s.push_back(x.data.take());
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

// A client's figure with every node type a client can make, a window that
// shows it, and the reference: the same figure, changed through the C++ API
// only.  A type a client cannot make (a chunked line, shapes, a plugin, 3D
// shapes) is not in it, and its cases skip.
struct Harness
{
    daemon::FigureStore     model;
    daemon::WindowFeed      feed{model};
    uint64_t                id = 0;
    Window                  window;
    std::unique_ptr<Figure> ref;

    Harness()
    {
        Figure fixture;
        test::build_fixture_figure(fixture);

        id = model.create_figure("fixture");
        if (!id)
            return;
        // The fixture's shape: a 2D axes with a twin and an annotation, a 2D
        // axes for the statistics types, a 3D axes; the series of each, in the
        // fixture's order.  The model numbers axes and series by creation,
        // which is the document's order too.
        const uint32_t host = model.add_axes(id);
        bool           made = false;
        const uint32_t twin = static_cast<uint32_t>(model.add_twin_axes(id, host, &made));
        EXPECT_TRUE(made);
        const uint32_t stats = model.add_axes(id);
        const uint32_t vol   = model.add_axes(id, 0.0, 1.0, 0.0, 1.0, true);

        // The fixture's series, by position in each axes (created in order):
        // host line, scatter, band, stem; twin line; stats image, contour,
        // box, violin, histogram, bar; 3D line3d, scatter3d, surface, mesh.  Their
        // samples go to the model's series of the same name, so the property
        // cases run on series with data.  The 3D axes is the all_axes() entry
        // that is an Axes3D.
        const auto&   f_host  = *fixture.axes()[0];
        const Axes*   f_twin  = f_host.twin();
        const auto&   f_stats = *fixture.axes()[1];
        const Axes3D* f_vol   = nullptr;
        for (const auto& a : fixture.all_axes())
            if (const auto* v = dynamic_cast<const Axes3D*>(a.get()))
            {
                f_vol = v;
                break;
            }
        EXPECT_TRUE(f_twin && f_vol);

        uint32_t s    = 0;
        auto     give = [&](const Series* src, const char* name)
        {
            std::string why;
            for (const auto& buf : doc::encode_samples(*src))
                EXPECT_TRUE(model.set_series_samples(id, s, buf, &why)) << name << ": " << why;
        };

        model.add_series_with_diff(id, "line", "line", host, s);
        give(f_host.series()[0].get(), "line");
        model.add_series_with_diff(id, "scatter", "scatter", host, s);
        give(f_host.series()[1].get(), "scatter");
        model.add_series_with_diff(id, "band", "band", host, s);
        give(f_host.series()[2].get(), "band");
        model.add_series_with_diff(id, "stem", "stem", host, s);
        give(f_host.series()[3].get(), "stem");
        model.add_series_with_diff(id, "on the twin", "line", twin, s);
        if (f_twin)
            give(f_twin->series()[0].get(), "on the twin");
        model.add_series_with_diff(id, "image", "image", stats, s);
        give(f_stats.series()[0].get(), "image");
        model.add_series_with_diff(id, "contour", "contour", stats, s);
        give(f_stats.series()[1].get(), "contour");
        model.add_series_with_diff(id, "box", "box", stats, s);
        give(f_stats.series()[2].get(), "box");
        model.add_series_with_diff(id, "violin", "violin", stats, s);
        give(f_stats.series()[3].get(), "violin");
        model.add_series_with_diff(id, "histogram", "histogram", stats, s);
        give(f_stats.series()[4].get(), "histogram");
        model.add_series_with_diff(id, "bar", "bar", stats, s);
        give(f_stats.series()[5].get(), "bar");
        model.add_series_with_diff(id, "line3d", "line3d", vol, s);
        if (f_vol)
            give(f_vol->series()[0].get(), "line3d");
        model.add_series_with_diff(id, "scatter3d", "scatter3d", vol, s);
        if (f_vol)
            give(f_vol->series()[1].get(), "scatter3d");
        model.add_series_with_diff(id, "surface", "surface", vol, s);
        if (f_vol)
            give(f_vol->series()[2].get(), "surface");
        model.add_series_with_diff(id, "mesh", "mesh", vol, s);
        if (f_vol)
            give(f_vol->series()[3].get(), "mesh");
        test::add_annotation(model, id, host, 1.0f, 2.0f, "note");
        const auto docs = feed.documents({id});
        EXPECT_EQ(docs.size(), 1u);
        if (docs.empty())
            return;
        window.feed(ipc::document_messages(docs[0], 1, 1, 1));
        ref = ipc::build_figure(docs[0]);
    }

    // The reference's axes in document order: by grid cell, a cell's 3D axes,
    // then its 2D axes followed by its twin — as capture_document() numbers
    // them, which is the client's numbering too.
    static std::vector<AxesBase*> axes_in_order(const Figure& f)
    {
        std::vector<AxesBase*> out;
        const size_t           cells = std::max(f.axes().size(), f.all_axes().size());
        for (size_t i = 0; i < cells; ++i)
        {
            if (i < f.all_axes().size() && f.all_axes()[i])
                out.push_back(f.all_axes()[i].get());
            if (i < f.axes().size() && f.axes()[i])
            {
                const Axes& host = *f.axes()[i];
                out.push_back(const_cast<Axes*>(&host));
                if (const Axes* t = host.twin())
                    out.push_back(const_cast<Axes*>(t));
            }
        }
        return out;
    }

    AxesBase* axes(uint32_t i)
    {
        if (!ref)
            return nullptr;
        const auto a = axes_in_order(*ref);
        return i < a.size() ? a[i] : nullptr;
    }
    size_t  axes_count() { return ref ? axes_in_order(*ref).size() : 0; }
    size_t  series_count() { return ref ? document_series(*ref).size() : 0; }
    Series* series(uint32_t i)
    {
        if (!ref)
            return nullptr;
        const auto s = document_series(*ref);
        return i < s.size() ? const_cast<Series*>(s[i]) : nullptr;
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
        ipc::PropertyChange c;
        c.figure_id  = id;
        c.node       = node;
        c.index      = index;
        c.annotation = annotation;
        c.props      = props;
        c.state      = state;
        ipc::ReqSetPropertiesPayload req;
        req.changes.push_back(c);
        const auto got = ipc::decode_req_set_properties(ipc::encode_req_set_properties(req));
        ASSERT_TRUE(got) << what;
        ASSERT_EQ(got->changes.size(), 1u) << what;
        const auto& in = got->changes[0];

        std::string why;
        ASSERT_TRUE(model.set_properties(in.figure_id,
                                         in.node,
                                         in.index,
                                         in.annotation,
                                         in.props,
                                         in.state,
                                         &why))
            << what << ": " << why;
        ipc::StateDiffPayload none, rest;
        const uint64_t        changed[] = {id};
        const int             full      = window.full;
        for (auto& u : feed.window_updates(none, 1, rest, [](uint64_t) { return true; }, changed))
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

ipc::PropertyChange label_request(uint64_t figure_id, uint32_t series, std::string label)
{
    fb::SeriesStateT s;
    s.label = std::move(label);
    ipc::PropertyChange req;
    req.figure_id = figure_id;
    req.node      = ipc::PropertyNode::Series;
    req.index     = series;
    req.props     = {static_cast<uint16_t>(SeriesProp::Label)};
    req.state     = encode(s);
    return req;
}

bool send(daemon::FigureStore& model, const ipc::PropertyChange& r, std::string* why)
{
    return model.set_properties(r.figure_id, r.node, r.index, r.annotation, r.props, r.state, why);
}

}   // namespace

TEST(SetProperties, PayloadRoundTrips)
{
    auto first                          = label_request(7, 3, "x");
    first.node                          = ipc::PropertyNode::Annotation;
    first.annotation                    = 2;
    const auto                   second = label_request(9, 1, "y");
    ipc::ReqSetPropertiesPayload req;
    req.changes    = {first, second};
    const auto got = ipc::decode_req_set_properties(ipc::encode_req_set_properties(req));
    ASSERT_TRUE(got);
    ASSERT_EQ(got->changes.size(), 2u);
    const auto& a = got->changes[0];
    EXPECT_EQ(a.figure_id, 7u);
    EXPECT_EQ(a.node, ipc::PropertyNode::Annotation);
    EXPECT_EQ(a.index, 3u);
    EXPECT_EQ(a.annotation, 2u);
    EXPECT_EQ(a.props, first.props);
    EXPECT_EQ(a.state, first.state);
    const auto& b = got->changes[1];
    EXPECT_EQ(b.figure_id, 9u);
    EXPECT_EQ(b.node, ipc::PropertyNode::Series);
    EXPECT_EQ(b.index, 1u);
    EXPECT_EQ(b.state, second.state);
    EXPECT_FALSE(ipc::decode_req_set_properties(std::vector<uint8_t>{1, 2, 3}));

    // A node the enum lacks fails the whole request.
    req.changes[1].node = static_cast<ipc::PropertyNode>(9);
    EXPECT_FALSE(ipc::decode_req_set_properties(ipc::encode_req_set_properties(req)));
}

TEST(SetProperties, ApplyOpsPayloadRoundTrips)
{
    ipc::SeriesOp remove;
    remove.kind   = ipc::SeriesOp::Kind::Remove;
    remove.series = 5;
    ipc::SeriesOp create;
    create.kind    = ipc::SeriesOp::Kind::Create;
    create.series  = 6;
    create.axes    = 7;
    create.index   = 2;
    create.entry   = {1, 2, 3};
    create.samples = {{4, 5}, {6}};
    ipc::SeriesOp points;
    points.kind    = ipc::SeriesOp::Kind::Points;
    points.series  = 6;
    points.index   = 3;
    points.samples = {{7, 8}};
    points.was     = {9, 10};
    ipc::ReqApplyOpsPayload req;
    req.figure_id  = 9;
    req.ops        = {remove, create, points};
    const auto got = ipc::decode_req_apply_ops(ipc::encode_req_apply_ops(req));
    ASSERT_TRUE(got);
    EXPECT_EQ(got->figure_id, 9u);
    ASSERT_EQ(got->ops.size(), 3u);
    EXPECT_EQ(got->ops[0], remove);
    EXPECT_EQ(got->ops[1], create);
    EXPECT_EQ(got->ops[2], points);
    EXPECT_FALSE(ipc::decode_req_apply_ops(std::vector<uint8_t>{1, 2, 3}));
}

TEST(SetProperties, StateOpsPayloadRoundTrips)
{
    ipc::SeriesOp op;
    op.kind    = ipc::SeriesOp::Kind::Create;
    op.series  = 4;
    op.axes    = 3;
    op.index   = 1;
    op.entry   = {7};
    op.samples = {{8, 9}};
    ipc::StateOpsPayload req;
    req.figure_id  = 9;
    req.revision   = 12;
    req.window_id  = 3;
    req.request_id = 8;
    req.ops        = {op, op};
    const auto got = ipc::decode_state_ops(ipc::encode_state_ops(req));
    ASSERT_TRUE(got);
    EXPECT_EQ(got->figure_id, 9u);
    EXPECT_EQ(got->revision, 12u);
    EXPECT_EQ(got->window_id, 3u);
    EXPECT_EQ(got->request_id, 8u);
    ASSERT_EQ(got->ops.size(), 2u);
    EXPECT_EQ(got->ops[0], op);
    EXPECT_EQ(got->ops[1], op);
    EXPECT_FALSE(ipc::decode_state_ops(std::vector<uint8_t>{1, 2, 3}));
}

// A Set op carries its node, annotation, property IDs and state; a node past
// Annotation does not decode.
TEST(SetProperties, SetOpRoundTrips)
{
    ipc::SeriesOp op;
    op.kind       = ipc::SeriesOp::Kind::Set;
    op.node       = static_cast<uint8_t>(ipc::PropertyNode::Annotation);
    op.axes       = 3;
    op.annotation = 2;
    op.props      = {1, 4, 7};
    op.state      = {9, 8, 7, 6};
    ipc::ReqApplyOpsPayload req;
    req.figure_id  = 9;
    req.ops        = {op};
    const auto got = ipc::decode_req_apply_ops(ipc::encode_req_apply_ops(req));
    ASSERT_TRUE(got);
    ASSERT_EQ(got->ops.size(), 1u);
    EXPECT_EQ(got->ops[0], op);

    req.ops[0].node = static_cast<uint8_t>(ipc::PropertyNode::Annotation) + 1;
    EXPECT_FALSE(ipc::decode_req_apply_ops(ipc::encode_req_apply_ops(req)));
}

// Every refusal says why and leaves the figure as it was.
TEST(SetProperties, BadRequestsAreRefusedWithAReason)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "line", "line", 0, s);
    model.set_series_points(id, s, {0.f, 1.f, 1.f, 2.f});
    const auto before = state_of(*model.live_figure(id));

    auto refused = [&](ipc::PropertyChange r, const std::string& reason)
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

// Values a verifying buffer can still carry: inverted limits, an enum
// value the enum lacks, a level count outside the schema's range, NaN and
// negative sizes.  The model takes them as the C++ API does, and the backend,
// the window and a rebuild from the window's cache still agree.
TEST(SetProperties, OddValuesKeepTheBackendAndTheWindowsTogether)
{
    Harness h;

    fb::AxesStateT ax;
    ax.x_limits = std::make_unique<fb::Limits>(5.0, 1.0);
    set(h, ax, {AxesProp::XLimits}, "inverted x limits");

    fb::SeriesStateT se;
    se.line_style  = static_cast<fb::LineStyle>(200);
    se.opacity     = std::numeric_limits<float>::quiet_NaN();
    se.marker_size = -5.0f;
    set(h,
        se,
        {SeriesProp::LineStyle, SeriesProp::Opacity, SeriesProp::MarkerSize},
        "an unknown line style, NaN opacity, a negative marker size");

    fb::ContourStateT ct;
    ct.level_count = 0;
    set(h, ct, {ContourProp::LevelCount}, "no contour levels");
    ct.level_count = 1'000'000;
    set(h, ct, {ContourProp::LevelCount}, "a million contour levels");
}

// Limits that are not numbers draw nothing: the client gets an error.
TEST(SetProperties, LimitsThatAreNotNumbersAreRefused)
{
    Harness        h;
    fb::AxesStateT ax;
    ax.x_limits = std::make_unique<fb::Limits>(0.0, 1.0);
    ax.y_limits = std::make_unique<fb::Limits>(0.0, std::numeric_limits<double>::quiet_NaN());
    const uint16_t props[] = {static_cast<uint16_t>(AxesProp::XLimits),
                              static_cast<uint16_t>(AxesProp::YLimits)};
    const auto     before  = state_of(*h.ref);
    std::string    why;
    EXPECT_FALSE(
        h.model.set_properties(h.id, ipc::PropertyNode::Axes, 0, 0, props, encode(ax), &why));
    EXPECT_NE(why.find("finite"), std::string::npos) << why;
    EXPECT_TRUE(state_of(*h.model.live_figure(h.id)) == before);
}

namespace
{

// A bar's samples as its client sends them (a SeriesData buffer).
std::vector<uint8_t> bar_samples(std::vector<float> heights)
{
    return samples_of<spectra::BarSeries>(
        [heights = std::move(heights)](auto& b)
        {
            std::vector<float> x(heights.size());
            for (size_t i = 0; i < x.size(); ++i)
                x[i] = float(i);
            b.set_data(x, heights);
        });
}

ipc::PropertyChange series_request(uint64_t                figure_id,
                                   uint32_t                series,
                                   const fb::SeriesStateT& s,
                                   std::vector<SeriesProp> props)
{
    ipc::PropertyChange req;
    req.figure_id = figure_id;
    req.node      = ipc::PropertyNode::Series;
    req.index     = series;
    for (auto p : props)
        req.props.push_back(static_cast<uint16_t>(p));
    req.state = encode(s);
    return req;
}

}   // namespace

// New data keeps what every series has, set by ID; styles no client set are
// the type's own.
TEST(SetProperties, NewDataKeepsWhatWasSetById)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t built = 0, later = 0;
    model.add_series_with_diff(id, "built", "bar", 0, built);
    model.add_series_with_diff(id, "later", "bar", 0, later);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(id, built, bar_samples({1.f, 2.f, 3.f}), &why)) << why;

    fb::SeriesStateT st;
    st.label                   = "kept";
    st.show_in_legend          = false;
    st.excluded_from_autoscale = true;
    const std::vector<SeriesProp> props{SeriesProp::Label,
                                        SeriesProp::ShowInLegend,
                                        SeriesProp::ExcludedFromAutoscale};
    ASSERT_TRUE(send(model, series_request(id, built, st, props), &why)) << why;
    ASSERT_TRUE(send(model, series_request(id, later, st, props), &why)) << why;

    ASSERT_TRUE(model.set_series_samples(id, built, bar_samples({3.f, 2.f, 1.f, 4.f}), &why))
        << why;
    ASSERT_TRUE(model.set_series_samples(id, later, bar_samples({5.f, 6.f}), &why)) << why;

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

// A series its axes cannot draw keeps the name a client gives it; its other
// properties are refused.
TEST(SetProperties, ASeriesThatIsNotDrawnKeepsItsName)
{
    daemon::FigureStore model;
    const uint64_t      id = model.create_figure("f");
    model.add_axes(id);
    uint32_t s = 0;
    model.add_series_with_diff(id, "cloud", "scatter3d", 0, s);

    fb::SeriesStateT st;
    st.label = "renamed";
    std::string why;
    // The model keeps the name; the snapshot no longer reports it, so the
    // accepted request is what the client can see of it.
    ASSERT_TRUE(send(model, series_request(id, s, st, {SeriesProp::Label}), &why)) << why;

    st.visible = false;
    EXPECT_FALSE(send(model, series_request(id, s, st, {SeriesProp::Visible}), &why));
    EXPECT_NE(why.find("is not drawn"), std::string::npos) << why;
}

namespace
{

// The nodes whose properties differ between two FigureDoc buffers, as
// "axes 0: title" entries.
std::vector<std::string> changed_nodes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    std::vector<std::string> out;
    const auto               x = decode<fb::FigureDocT>(a);
    const auto               y = decode<fb::FigureDocT>(b);
    if (!x || !y || x->axes.size() != y->axes.size() || x->series.size() != y->series.size())
        return {"structure"};
    if (x->figure && y->figure)
        if (auto d = diff(*x->figure, *y->figure); !d.empty())
            out.push_back("figure: " + prop_names<fb::FigureStateT>(d));
    for (size_t i = 0; i < x->axes.size(); ++i)
    {
        const auto* p = x->axes[i]->axes.AsAxesState();
        const auto* q = y->axes[i]->axes.AsAxesState();
        if (p && q)
            if (auto d = diff(*p, *q); !d.empty())
                out.push_back("axes " + std::to_string(i) + ": " + prop_names<fb::AxesStateT>(d));
    }
    for (size_t i = 0; i < x->series.size(); ++i)
    {
        const auto& p = *x->series[i];
        const auto& q = *y->series[i];
        if (p.series && q.series)
            if (auto d = diff(*p.series, *q.series); !d.empty())
                out.push_back("series " + std::to_string(i) + ": "
                              + prop_names<fb::SeriesStateT>(d));
        const auto* pl = p.kind.AsLineState();
        const auto* ql = q.kind.AsLineState();
        if (pl && ql)
            if (auto d = diff(*pl, *ql); !d.empty())
                out.push_back("series " + std::to_string(i)
                              + " (line): " + prop_names<fb::LineStateT>(d));
    }
    return out;
}

std::string joined(const std::vector<std::string>& parts)
{
    std::string s;
    for (const auto& p : parts)
        s += (s.empty() ? "" : "; ") + p;
    return s;
}

}   // namespace

// A figure built the way the Python client builds one (figure, axes, lines,
// data), then changed by the model's property setters and by ID: each change
// reaches the window as a document that differs from the last in that property
// only, so the window touches one node.
TEST(SetProperties, AChangeReachesTheWindowAsThatPropertyOnly)
{
    daemon::FigureStore model;
    daemon::WindowFeed  feed{model};
    const uint64_t      id = model.create_figure("bench");
    model.set_grid(id, 1, 1);
    model.add_axes(id);
    constexpr uint32_t LINES = 6;
    for (uint32_t k = 0; k < LINES; ++k)
    {
        uint32_t            s = 0;
        std::vector<double> xy;
        for (int i = 0; i < 50; ++i)
        {
            xy.push_back(i);
            xy.push_back((i * (k + 1)) % 7);
        }
        model.add_series_with_diff(id, "s" + std::to_string(k), "line", 0, s);
        model.set_series_points(id, s, xy);
    }
    const auto docs = feed.documents({id});
    ASSERT_EQ(docs.size(), 1u);
    Window window;
    window.feed(ipc::document_messages(docs[0], 1, 1, 1));
    ASSERT_TRUE(window.figure);

    auto publish = [&](const ipc::StateDiffPayload& diff, const std::string& what, const char* want)
    {
        const auto            before = window.cache.doc;
        const int             full   = window.full;
        ipc::StateDiffPayload rest;
        const uint64_t        changed[] = {id};
        for (auto& u : feed.window_updates(diff, 1, rest, [](uint64_t) { return true; }, changed))
            window.feed(u.messages);
        EXPECT_EQ(window.full, full) << what;
        EXPECT_EQ(window.rebuilds, 0) << what;
        const auto nodes = changed_nodes(before, window.cache.doc);
        EXPECT_EQ(nodes.size(), 1u) << what << ": " << joined(nodes);
        EXPECT_NE(joined(nodes).find(want), std::string::npos) << what << ": " << joined(nodes);
    };

    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(test::set_axis_title(model, id, 0, "title " + std::to_string(i)));
        publish({}, "model: title", "title");
        ASSERT_TRUE(test::set_series_color(model, id, i % LINES, 0.1f * i, 0.5f, 0.2f, 1.f));
        publish({}, "model: colour", "color");
        ASSERT_TRUE(test::set_line_width(model, id, (i + 1) % LINES, 3.5f + i));
        publish({}, "model: line width", "width");

        LineSeries colored;
        colored.color(Color{0.2f, 0.1f * static_cast<float>(i), 0.3f, 1.f});
        const auto  st = capture(static_cast<const Series&>(colored));
        std::string why;
        ASSERT_TRUE(send(model, series_request(id, i % LINES, st, {SeriesProp::Color}), &why))
            << why;
        publish({}, "by ID: colour", "color");
    }
}

// The backend publishes a change as properties while the structure stays: a
// property change keeps it, an added series, axes or twin changes it, and a
// buffer that does not verify never matches.
TEST(SetProperties, StructureIsComparedInPlace)
{
    Figure                   fig;
    Axes&                    a = fig.subplot(1, 2, 1);
    const std::vector<float> x{0.f, 1.f, 2.f}, y{1.f, 0.f, 1.f};
    a.line(x, y);
    const auto first = ipc::encode_figure_doc(fig);

    a.title("changed");
    a.series_mut()[0]->label("renamed");
    const auto props = ipc::encode_figure_doc(fig);
    EXPECT_NE(first, props);
    EXPECT_TRUE(ipc::same_document_structure(first, props));

    a.scatter(x, y);
    const auto series = ipc::encode_figure_doc(fig);
    EXPECT_FALSE(ipc::same_document_structure(props, series));

    fig.subplot(1, 2, 2);
    const auto axes = ipc::encode_figure_doc(fig);
    EXPECT_FALSE(ipc::same_document_structure(series, axes));

    a.twinx();
    const auto twin = ipc::encode_figure_doc(fig);
    EXPECT_FALSE(ipc::same_document_structure(axes, twin));
    EXPECT_TRUE(ipc::same_document_structure(twin, twin));

    const std::vector<uint8_t> junk(64, 0xAB);
    EXPECT_FALSE(ipc::same_document_structure(junk, twin));
    EXPECT_FALSE(ipc::same_document_structure(twin, {}));
}

// The new in-place kinds survive the wire.
TEST(SetProperties, SamplesAndPointsOpsRoundTrip)
{
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = 7;
    samples_op.samples = {{1, 2, 3}, {4, 5}};
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = 9;
    points_op.index   = 3;
    points_op.samples = {{6, 7, 8, 9}};

    ipc::StateOpsPayload state;
    state.figure_id = 9;
    state.ops       = {samples_op, points_op};
    const auto got  = ipc::decode_state_ops(ipc::encode_state_ops(state));
    ASSERT_TRUE(got);
    ASSERT_EQ(got->ops.size(), 2u);
    EXPECT_EQ(got->ops[0].kind, ipc::SeriesOp::Kind::Samples);
    EXPECT_EQ(got->ops[0].series, 7u);
    EXPECT_EQ(got->ops[0].samples, (std::vector<std::vector<uint8_t>>{{1, 2, 3}, {4, 5}}));
    EXPECT_EQ(got->ops[1].kind, ipc::SeriesOp::Kind::Points);
    EXPECT_EQ(got->ops[1].series, 9u);
    EXPECT_EQ(got->ops[1].index, 3u);
    EXPECT_EQ(got->ops[1].samples, (std::vector<std::vector<uint8_t>>{{6, 7, 8, 9}}));
    EXPECT_EQ(got->ops, state.ops);
    EXPECT_FALSE(ipc::decode_state_ops(std::vector<uint8_t>{1, 2, 3}));

    ipc::ReqApplyOpsPayload req;
    req.figure_id   = 9;
    req.ops         = {samples_op, points_op};
    const auto sent = ipc::decode_req_apply_ops(ipc::encode_req_apply_ops(req));
    ASSERT_TRUE(sent);
    EXPECT_EQ(sent->ops, req.ops);
    EXPECT_FALSE(ipc::decode_req_apply_ops(std::vector<uint8_t>{1, 2, 3}));
}
