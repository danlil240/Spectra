// Figures as protocol messages (src/ipc/figure_document.hpp): every property
// of the document state reaches a window, when the figure is sent whole and
// when a change to it is sent alone.  The generated cases are the ones of
// test_doc_state.cpp, with helpers that go through the messages.

#include <gtest/gtest.h>
#include <set>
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
#include <thread>

#include "daemon/figure_store.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "doc_fixture.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"

using namespace spectra;
using namespace spectra::doc;

namespace
{

constexpr uint64_t FIGURE_ID = 100;

// ─── A figure that holds one node of each state type ────────────────────────

// Puts a node of state type S into @p fig and gives it state @p s; node()
// finds it again in a figure built from the figure's document.
template <class S>
struct Holder;

template <>
struct Holder<fb::FigureStateT>
{
    static void place(Figure& fig, const fb::FigureStateT& s)
    {
        fig.subplot(1, 1, 1);
        apply(s, fig);
    }
    static Figure& node(Figure& fig) { return fig; }
};

template <>
struct Holder<fb::AxesStateT>
{
    static void  place(Figure& fig, const fb::AxesStateT& s) { apply(s, fig.subplot(1, 1, 1)); }
    static Axes& node(Figure& fig) { return *fig.axes().at(0); }
};

template <>
struct Holder<fb::Axes3DStateT>
{
    static void place(Figure& fig, const fb::Axes3DStateT& s) { apply(s, fig.subplot3d(1, 1, 1)); }
    static Axes3D& node(Figure& fig)
    {
        for (const auto& a : fig.all_axes())
            if (auto* a3 = dynamic_cast<Axes3D*>(a.get()))
                return *a3;
        throw std::runtime_error("no 3D axes");
    }
};

template <>
struct Holder<fb::AnnotationStateT>
{
    static void place(Figure& fig, const fb::AnnotationStateT& s)
    {
        apply(s, fig.subplot(1, 1, 1).text(0.0f, 0.0f, ""));
    }
    static TextAnnotation& node(Figure& fig) { return *fig.axes().at(0)->annotations().at(0); }
};

template <class T>
std::unique_ptr<T> new_series()
{
    return std::make_unique<T>();
}

template <>
std::unique_ptr<CustomSeries> new_series<CustomSeries>()
{
    return std::make_unique<CustomSeries>("plugin_type");
}

// Every series type in one 2D axes: documents place series by axes index,
// whatever the axes type.
template <class T>
struct SeriesHolder
{
    template <class S>
    static void place(Figure& fig, const S& s)
    {
        auto& adopted = fig.subplot(1, 1, 1).adopt_series(new_series<T>());
        apply(s, static_cast<T&>(adopted));
    }
    static T& node(Figure& fig) { return dynamic_cast<T&>(*fig.axes().at(0)->series().at(0)); }
};

// What every series has, on a line series.
template <>
struct Holder<fb::SeriesStateT>
{
    static void place(Figure& fig, const fb::SeriesStateT& s)
    {
        apply(s, fig.subplot(1, 1, 1).adopt_series(std::make_unique<LineSeries>()));
    }
    static Series& node(Figure& fig) { return *fig.axes().at(0)->series().at(0); }
};

#define SPECTRA_HOLDER_KIND(State, Class)             \
    template <>                                       \
    struct Holder<fb::State##T> : SeriesHolder<Class> \
    {                                                 \
    };
SPECTRA_DOC_SERIES_KIND(SPECTRA_HOLDER_KIND)
#undef SPECTRA_HOLDER_KIND

template <class S>
void expect_same(const S& got, const S& want, const char* path)
{
    const auto d = diff(want, got);
    EXPECT_TRUE(d.empty()) << path << " changed: " << prop_names<S>(d);
}

// ─── The messages ────────────────────────────────────────────────────────────

// What a window gets from @p messages, each payload encoded and decoded again.
std::vector<ipc::DocumentReceiver::Event> receive(ipc::DocumentReceiver&           receiver,
                                                  const std::vector<ipc::Message>& messages)
{
    std::vector<ipc::DocumentReceiver::Event> events;
    for (const auto& m : messages)
        if (auto e = receiver.receive(m))
            events.push_back(std::move(*e));
    return events;
}

// A window's copy of @p app: sent whole, built from the messages.
std::unique_ptr<Figure> send_whole(const Figure& app)
{
    const auto d = ipc::capture_figure_document(app, FIGURE_ID);
    EXPECT_TRUE(d.has_value());
    if (!d)
        return nullptr;
    ipc::DocumentReceiver receiver;
    auto                  events = receive(receiver, ipc::document_messages(*d, 1, 2, 3));
    EXPECT_EQ(events.size(), 1u);
    if (events.size() != 1 || events[0].kind != ipc::DocumentReceiver::Event::Kind::Full)
        return nullptr;
    auto built = ipc::build_figure(events[0].document);
    EXPECT_NE(built, nullptr) << "the document does not build";
    return built;
}

// Sends the window @p live, built from @p before, the properties of @p after.
// False when the window could not take them as a change.
bool send_change(const Figure& before, const Figure& after, Figure& live)
{
    ipc::FigureDocument d;
    d.figure_id = FIGURE_ID;
    d.doc       = ipc::encode_figure_doc(after);
    ipc::DocumentReceiver receiver;
    auto                  events = receive(receiver, {ipc::properties_message(d, 1, 2, 4)});
    EXPECT_EQ(events.size(), 1u);
    if (events.size() != 1 || events[0].kind != ipc::DocumentReceiver::Event::Kind::Properties)
        return false;
    // As a window does (src/agent/main.cpp).
    return ipc::update_figure(live, ipc::encode_figure_doc(before), events[0].document.doc);
}

// ─── The helpers the generated cases call ───────────────────────────────────

template <class S>
void check_defaults()
{
    Figure app;
    Holder<S>::place(app, S{});
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);
    expect_same(capture(Holder<S>::node(*window)), S{}, "a figure sent whole");
}

template <class S>
void check_state(const S& s)
{
    Figure app;
    Holder<S>::place(app, s);
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);
    expect_same(capture(Holder<S>::node(*window)), s, "a figure sent whole");

    // The same state as a change to a window that has the defaults.
    Figure before;
    Holder<S>::place(before, S{});
    auto live = send_whole(before);
    ASSERT_NE(live, nullptr);
    ASSERT_TRUE(send_change(before, app, *live)) << "the change needs a new figure";
    expect_same(capture(Holder<S>::node(*live)), s, "a change");
}

template <class S>
void check_reset(const S& s)
{
    Figure set;
    Holder<S>::place(set, s);
    auto live = send_whole(set);
    ASSERT_NE(live, nullptr);
    Figure reset;
    Holder<S>::place(reset, S{});
    ASSERT_TRUE(send_change(set, reset, *live)) << "the change needs a new figure";
    expect_same(capture(Holder<S>::node(*live)), S{}, "a change back to the defaults");
}

template <class S, class P>
void check_property(const S& s, P prop)
{
    ASSERT_EQ(diff(S{}, s), std::vector<P>{prop});
    check_state(s);
}

}   // namespace

#include "doc/generated/doc_state_tests.inc"

// ─── Whole figures, samples and malformed messages ──────────────────────────

namespace
{

constexpr size_t BLOCK = ipc::DOCUMENT_SAMPLE_BLOCK;

void build_full_fixture(Figure& fig)
{
    test::build_fixture_figure(fig);
    test::add_sample_variety(fig);
    test::add_later_types(fig);
}

}   // namespace

TEST(IpcDocument, FixtureFigureArrivesWhole)
{
    Figure app;
    build_full_fixture(app);
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);
    test::expect_same_doc(capture_document(*window), capture_document(app));
    test::expect_same_samples(test::samples_of(*window, BLOCK), test::samples_of(app, BLOCK));
}

// A window's own view (pan, zoom) stays when a change to another property
// arrives: update_document() applies only what changed in the app.
TEST(IpcDocument, ChangeKeepsTheWindowsOwnView)
{
    Figure app;
    app.subplot(1, 1, 1).title("before");
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);
    window->axes().at(0)->xlim(-5.0, 5.0);   // the user pans the window

    Figure after;
    after.subplot(1, 1, 1).title("after");
    ASSERT_TRUE(send_change(app, after, *window));
    EXPECT_EQ(window->axes().at(0)->title(), "after");
    EXPECT_EQ(window->axes().at(0)->x_limits().min, -5.0);
    EXPECT_EQ(window->axes().at(0)->x_limits().max, 5.0);
}

TEST(IpcDocument, StructureChangeIsRefused)
{
    Figure app;
    app.subplot(1, 1, 1).line(test::fixture_ramp(4, 1.0f), test::fixture_ramp(4, 2.0f));
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);

    Figure after;
    after.subplot(1, 1, 1).scatter(test::fixture_ramp(4, 1.0f), test::fixture_ramp(4, 2.0f));
    EXPECT_FALSE(send_change(app, after, *window));
    // Unchanged: still the line.
    EXPECT_NE(dynamic_cast<LineSeries*>(window->axes().at(0)->series().at(0).get()), nullptr);
}

TEST(IpcDocument, SamplesReplaceAndAppend)
{
    Figure app;
    auto&  line =
        app.subplot(1, 1, 1).line(test::fixture_ramp(4, 1.0f), test::fixture_ramp(4, 2.0f));
    auto& chunked = app.axes().at(0)->chunked_line();
    chunked.set_data(test::fixture_ramp(3, 1.0f), test::fixture_ramp(3, 1.0f));
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);

    // New data for the line, more points for the chunked line in two blocks.
    line.set_x(test::fixture_ramp(6, 0.5f)).set_y(test::fixture_ramp(6, 3.0f));
    chunked.set_data(test::fixture_ramp(10, 1.0f), test::fixture_ramp(10, 4.0f));
    std::vector<ipc::Message> messages;
    uint32_t                  index = 0;
    for (const Series* s : document_series(app))
    {
        auto blocks = encode_samples(*s, 4);
        for (size_t b = 0; b < blocks.size(); ++b)
            messages.push_back(
                ipc::samples_message(FIGURE_ID, {index, b > 0, std::move(blocks[b])}, 1, 2));
        ++index;
    }
    ipc::DocumentReceiver receiver;
    for (auto& e : receive(receiver, messages))
    {
        ASSERT_EQ(e.kind, ipc::DocumentReceiver::Event::Kind::Samples);
        ASSERT_TRUE(ipc::apply_figure_samples(*window, e.samples));
    }
    test::expect_same_samples(test::samples_of(*window, BLOCK), test::samples_of(app, BLOCK));
}

// New samples for a series that has some replace them, for every series type
// a figure can hold.  Box plot and violin series refuse (the window builds
// the figure again); none may add to what it had.
TEST(IpcDocument, SamplesReplaceOnEverySeriesType)
{
    Figure app;
    build_full_fixture(app);
    auto window = send_whole(app);
    ASSERT_NE(window, nullptr);

    const auto       series = document_series(app);
    const auto       before = test::samples_of(*window, BLOCK);
    std::set<size_t> refused;
    for (uint32_t i = 0; i < series.size(); ++i)
    {
        auto blocks = encode_samples(*series[i], BLOCK);
        ASSERT_FALSE(blocks.empty()) << "series " << i;
        bool applied = true;
        for (size_t b = 0; b < blocks.size() && applied; ++b)
            applied = ipc::apply_figure_samples(*window, {i, b > 0, std::move(blocks[b])});
        if (!applied)
        {
            refused.insert(i);
            const Series* s = series[i];
            EXPECT_TRUE(dynamic_cast<const BoxPlotSeries*>(s)
                        || dynamic_cast<const ViolinSeries*>(s))
                << "series " << i << " refused new samples";
        }
    }
    const auto after = test::samples_of(*window, BLOCK);
    const auto want  = test::samples_of(app, BLOCK);
    ASSERT_EQ(after.size(), want.size());
    for (size_t i = 0; i < want.size(); ++i)
    {
        if (refused.count(i))
            continue;
        ASSERT_EQ(after[i].size(), want[i].size()) << "series " << i << ": buffers";
        for (size_t k = 0; k < want[i].size(); ++k)
            EXPECT_TRUE(after[i][k] == want[i][k]) << "series " << i << ", buffer " << k;
    }
    EXPECT_FALSE(refused.empty()) << "the fixture has box plot and violin series";
}

// A window that opens after the app has changed its figure gets the figure
// as the backend keeps it: the document and samples it was sent, then the
// later properties and samples.
TEST(IpcDocument, LateWindowGetsTheLatestFigure)
{
    Figure app;
    build_full_fixture(app);
    auto first = ipc::capture_figure_document(app, FIGURE_ID);
    ASSERT_TRUE(first.has_value());

    // The backend, as for an app: the snapshot names the figure with a stub.
    daemon::FigureStore       model;
    daemon::WindowFeed        feed{model};
    ipc::StateSnapshotPayload snap;
    snap.figures.emplace_back().figure_id = FIGURE_ID;
    ASSERT_EQ(model.load_snapshot(snap), std::vector<uint64_t>{FIGURE_ID});
    ipc::DocumentReceiver from_app;
    auto                  events = receive(from_app, ipc::document_messages(*first, 1, 2, 3));
    ASSERT_EQ(events.size(), 1u);
    ASSERT_TRUE(model.attach_document(FIGURE_ID, std::move(events[0].document)));
    EXPECT_TRUE(model.is_document_figure(FIGURE_ID));

    // The app changes a title and the data of its first line.
    app.axes().at(0)->title("changed");
    auto* line = dynamic_cast<LineSeries*>(app.axes().at(0)->series().at(0).get());
    ASSERT_NE(line, nullptr);
    line->set_x(test::fixture_ramp(5, 2.0f)).set_y(test::fixture_ramp(5, -1.0f));
    ipc::FigureDocument props;
    props.figure_id = FIGURE_ID;
    props.doc       = ipc::encode_figure_doc(app);
    auto samples    = encode_samples(*line, BLOCK);
    ASSERT_EQ(samples.size(), 1u);
    std::vector<ipc::Message> changes{
        ipc::properties_message(props, 1, 2, 4),
        ipc::samples_message(FIGURE_ID, {0, false, samples[0]}, 1, 2)};
    for (auto& e : receive(from_app, changes))
    {
        if (e.kind == ipc::DocumentReceiver::Event::Kind::Properties)
            EXPECT_TRUE(model.set_document_properties(FIGURE_ID, std::move(e.document.doc)));
        else
            EXPECT_TRUE(model.store_document_samples(FIGURE_ID, std::move(e.samples)));
    }

    // The late window.
    const auto docs = feed.documents({FIGURE_ID});
    ASSERT_EQ(docs.size(), 1u);
    ipc::DocumentReceiver at_window;
    auto got = receive(at_window, ipc::document_messages(docs[0], 1, 3, model.revision()));
    ASSERT_EQ(got.size(), 1u);
    auto window = ipc::build_figure(got[0].document);
    ASSERT_NE(window, nullptr);
    test::expect_same_doc(capture_document(*window), capture_document(app));
    test::expect_same_samples(test::samples_of(*window, BLOCK), test::samples_of(app, BLOCK));
}

TEST(IpcDocument, StoredSamplesKeepTheLatest)
{
    ipc::FigureDocument d;
    d.store({0, false, std::vector<uint8_t>{1}});
    d.store({0, true, std::vector<uint8_t>{2}});
    d.store({1, false, std::vector<uint8_t>{3}});
    d.store({0, false, std::vector<uint8_t>{4}});   // replaces both buffers of series 0
    ASSERT_EQ(d.samples.size(), 2u);
    EXPECT_EQ(d.samples[0].series_index, 1u);
    EXPECT_EQ(d.samples[1].data, std::vector<uint8_t>{4});
}

TEST(IpcDocument, MalformedMessagesAreIgnored)
{
    ipc::DocumentReceiver receiver;
    ipc::Message          m;
    m.header.type = ipc::MessageType::STATE_DOCUMENT;
    m.payload     = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_FALSE(receiver.receive(m).has_value());

    // A valid message whose document is not a FigureDoc.
    ipc::StateDocumentPayload p;
    p.figure_id = FIGURE_ID;
    p.doc       = {0, 0, 0, 0};
    m.payload   = ipc::encode_state_document(p);
    EXPECT_FALSE(receiver.receive(m).has_value());

    ipc::StateSamplesPayload sp;
    sp.figure_id  = FIGURE_ID;
    sp.data       = {9, 9, 9};
    m.header.type = ipc::MessageType::STATE_SAMPLES;
    m.payload     = ipc::encode_state_samples(sp);
    EXPECT_FALSE(receiver.receive(m).has_value());

    // An end without its document.
    m.header.type = ipc::MessageType::STATE_DOCUMENT_END;
    m.payload     = ipc::encode_state_document_end({FIGURE_ID});
    EXPECT_FALSE(receiver.receive(m).has_value());
}

TEST(IpcDocument, PayloadsRoundTrip)
{
    ipc::StateDocumentPayload p;
    p.figure_id    = 7;
    p.revision     = 9;
    p.window_group = 2;
    p.live_fps     = 30.0f;
    p.full         = true;
    p.doc          = {1, 2, 3};
    auto back      = ipc::decode_state_document(ipc::encode_state_document(p));
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back->figure_id, 7u);
    EXPECT_EQ(back->revision, 9u);
    EXPECT_EQ(back->window_group, 2u);
    EXPECT_EQ(back->live_fps, 30.0f);
    EXPECT_TRUE(back->full);
    EXPECT_EQ(back->doc, p.doc);
    EXPECT_FALSE(back->keep_samples);
    EXPECT_TRUE(back->series_from.empty());

    p.keep_samples = true;
    p.series_from  = {2, -1, 0};
    back           = ipc::decode_state_document(ipc::encode_state_document(p));
    ASSERT_TRUE(back.has_value());
    EXPECT_TRUE(back->keep_samples);
    EXPECT_EQ(back->series_from, p.series_from);
    p.series_from = {};   // a figure left with no series keeps none
    back          = ipc::decode_state_document(ipc::encode_state_document(p));
    ASSERT_TRUE(back.has_value());
    EXPECT_TRUE(back->keep_samples);
    EXPECT_TRUE(back->series_from.empty());

    ipc::StateSamplesPayload s;
    s.figure_id    = 7;
    s.series_index = 3;
    s.append       = true;
    s.data         = {4, 5};
    auto sback     = ipc::decode_state_samples(ipc::encode_state_samples(s));
    ASSERT_TRUE(sback.has_value());
    EXPECT_EQ(sback->series_index, 3u);
    EXPECT_TRUE(sback->append);
    EXPECT_EQ(sback->data, s.data);

    auto eback = ipc::decode_state_document_end(ipc::encode_state_document_end({7}));
    ASSERT_TRUE(eback.has_value());
    EXPECT_EQ(eback->figure_id, 7u);
}

// A structure change keeps the samples a receiver has: the map moves them,
// and only the new series' samples travel.  A map that does not fit the two
// documents is refused, leaving the new document as it came.
TEST(IpcDocument, AStructureChangeKeepsTheReceiversSamples)
{
    Figure                   app;
    auto&                    ax = app.subplot(1, 1, 1);
    const std::vector<float> x{0.f, 1.f, 2.f};
    ax.line(x, std::vector<float>{1.f, 2.f, 3.f}).label("a");
    ax.line(x, std::vector<float>{4.f, 5.f, 6.f}).label("b");
    auto before = ipc::capture_figure_document(app, 1);
    ASSERT_TRUE(before);

    // A new series in front, "a" removed: the new order is new, b.
    ax.remove_series(0);
    ax.scatter(x, std::vector<float>{7.f, 8.f, 9.f}).label("new");
    std::swap(ax.series_mut()[0], ax.series_mut()[1]);
    auto after = ipc::capture_figure_document(app, 1);
    ASSERT_TRUE(after);
    ipc::FigureDocument next;
    next.figure_id = 1;
    next.doc       = after->doc;
    for (const auto& s : after->samples)
        if (s.series_index == 0)
            next.store(s);   // the new series only

    ipc::FigureDocument bad_next = next, kept = *before;
    EXPECT_FALSE(ipc::keep_samples(kept, bad_next, std::vector<int32_t>{-1}));      // size
    EXPECT_FALSE(ipc::keep_samples(kept, bad_next, std::vector<int32_t>{-1, 2}));   // range
    EXPECT_FALSE(ipc::keep_samples(kept, bad_next, std::vector<int32_t>{1, 1}));    // twice
    EXPECT_EQ(bad_next.samples.size(), next.samples.size());

    ASSERT_TRUE(ipc::keep_samples(kept, next, std::vector<int32_t>{-1, 1}));
    auto built = ipc::build_figure(next);
    ASSERT_TRUE(built);
    test::expect_same_doc(capture_document(*built), capture_document(app));
    test::expect_same_samples(test::samples_of(*built, BLOCK), test::samples_of(app, BLOCK));
}

// A figure without an animation: points another thread adds were never sent.
TEST(IpcDocument, PointsOfAnotherThreadAreNewData)
{
    Figure             fig;
    std::vector<float> v    = {0.f, 1.f};
    auto&              line = fig.subplot(1, 1, 1).line(v, v);
    line.set_thread_safe(true);
    line.clear_dirty();
    EXPECT_FALSE(ipc::take_new_data(fig));
    std::thread([&] { line.append(2.f, 5.f); }).join();
    EXPECT_TRUE(ipc::take_new_data(fig));
    ASSERT_EQ(line.point_count(), 3u);
    EXPECT_EQ(line.y_data()[2], 5.f);
    line.clear_dirty();   // sent
    EXPECT_FALSE(ipc::take_new_data(fig));
}
