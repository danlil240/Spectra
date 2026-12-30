// A window's structure changes (agent::WindowOps): what it queues for the
// backend (Remove, Create, Move as series leave and come into axes), and what it answers when the
// backend's STATE_OPS come back (its own request answered, another window's structural ops applied
// to the built figures live (agent::receive_ops), a figure that cannot take them rebuilt from the
// cache alone), and a refused request forgetting the removal.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "agent/window_ops.hpp"
#include "agent/window_replica.hpp"
#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_TEST_DATA_TIPS 1
    #include "ui/app/series_removal_wiring.hpp"
    #include "ui/overlay/data_interaction.hpp"
#endif

using namespace spectra;

namespace
{

constexpr uint64_t FIG   = 5;
constexpr uint64_t SELF  = 11;
constexpr uint64_t OTHER = 12;

// A figure with one axes and @p count line series, and the window's cache of
// it: capture_figure_document() (doc::capture_document) gives every axes and
// series its node ID, so the series have IDs before the cache is built.
struct Built
{
    Figure                   fig;
    ipc::FigureDocument      cache;
    std::vector<LineSeries*> lines;
};

void build(Built& b, size_t count)
{
    Axes& ax = b.fig.subplot(1, 1, 1);
    for (size_t i = 0; i < count; ++i)
        b.lines.push_back(&ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}));
    auto d = ipc::capture_figure_document(b.fig, FIG);
    EXPECT_TRUE(d);
    if (d)
        b.cache = std::move(*d);
}

// True when a series has @p id in the cache's document.
bool cache_has(const ipc::FigureDocument& cache, uint64_t id)
{
    const auto d = doc::decode<doc::fb::FigureDocT>(cache.doc);
    if (!d)
        return false;
    for (const auto& s : d->series)
        if (s && s->id == id)
            return true;
    return false;
}

// The node IDs of the cache's document's axes, in order.
std::vector<uint64_t> cache_axes(const ipc::FigureDocument& cache)
{
    std::vector<uint64_t> ids;
    const auto            d = doc::decode<doc::fb::FigureDocT>(cache.doc);
    if (!d)
        return ids;
    for (const auto& e : d->axes)
        if (e)
            ids.push_back(e->id);
    return ids;
}

// The node ID of the axes holding the series with @p id in the cache's
// document, or 0 (no such series).
uint64_t series_axes(const ipc::FigureDocument& cache, uint64_t id)
{
    const auto d = doc::decode<doc::fb::FigureDocT>(cache.doc);
    if (!d)
        return 0;
    for (const auto& s : d->series)
        if (s && s->id == id && s->axes < d->axes.size() && d->axes[s->axes])
            return d->axes[s->axes]->id;
    return 0;
}

// One more than the largest node ID in the cache's document: a fresh node ID.
uint64_t fresh_node_id(const ipc::FigureDocument& cache)
{
    const auto d  = doc::decode<doc::fb::FigureDocT>(cache.doc);
    uint64_t   id = 0;
    if (d)
    {
        for (const auto& e : d->axes)
            if (e && e->id >= id)
                id = e->id + 1;
        for (const auto& s : d->series)
            if (s && s->id >= id)
                id = s->id + 1;
    }
    return id;
}

// The series with node ID @p id in @p f, or nullptr.
const Series* find_series(const Figure& f, uint64_t id)
{
    for (const auto& ax : f.axes())
        for (const auto& s : ax->series())
            if (s && s->node_id() == id)
                return s.get();
    return nullptr;
}

// Document and samples of @p f, for comparing two figures.
std::pair<std::vector<uint8_t>, std::vector<std::vector<uint8_t>>> state_of(const Figure& f)
{
    auto d = ipc::capture_figure_document(f, FIG);
    EXPECT_TRUE(d);
    if (!d)
        return {};
    std::vector<std::vector<uint8_t>> s;
    for (auto& x : d->samples)
        s.push_back(x.data.take());
    return {std::move(d->doc), std::move(s)};
}

// The built figure shows what its cache builds (the backend's state).
void expect_shows_cache(const Figure& live, const ipc::FigureDocument& cache, const char* what)
{
    auto built = ipc::build_figure(cache);
    ASSERT_TRUE(built) << what;
    EXPECT_TRUE(state_of(live) == state_of(*built)) << what << ": the figure is not the cache's";
}

}   // namespace

// removed() queues a Remove only for a series the backend has (its node ID is
// in the cache's document); a local series (ID 0) and no cache queue nothing.
TEST(WindowOps, RemovedQueuesRemoveOnlyForWhatTheBackendHas)
{
    Built b;
    build(b, 1);
    const uint64_t id = b.lines[0]->node_id();
    ASSERT_NE(id, 0u);
    ASSERT_TRUE(cache_has(b.cache, id));

    agent::WindowOps ops;
    ops.removed(FIG, *b.lines[0], &b.cache);
    EXPECT_EQ(ops.queued(), 1u);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    EXPECT_EQ(reqs[0].figure_id, FIG);
    ASSERT_EQ(reqs[0].ops.size(), 1u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(reqs[0].ops[0].series, id);
    EXPECT_EQ(ops.queued(), 0u);

    // A series only this window has (node ID 0) stays local.
    Figure local;
    auto&  lone =
        local.subplot(1, 1, 1).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    ASSERT_EQ(lone.node_id(), 0u);
    agent::WindowOps ops2;
    ops2.removed(FIG, lone, &b.cache);
    EXPECT_EQ(ops2.queued(), 0u);

    // No cache: nothing to check against, nothing queued.
    agent::WindowOps ops3;
    ops3.removed(FIG, *b.lines[0], nullptr);
    EXPECT_EQ(ops3.queued(), 0u);
}

// added() after removed() queues a Create with the same series ID; a
// series never deleted queues nothing.
TEST(WindowOps, AddedAfterRemovedQueuesCreateWithTheSameId)
{
    Built b;
    build(b, 1);
    const uint64_t id = b.lines[0]->node_id();
    ASSERT_NE(id, 0u);

    agent::WindowOps ops;
    ops.removed(FIG, *b.lines[0], &b.cache);
    ops.added(FIG, b.fig, *b.lines[0], false, 0);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(reqs[0].ops[1].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(reqs[0].ops[1].series, id);

    agent::WindowOps ops2;
    ops2.added(FIG, b.fig, *b.lines[0], false, 0);
    EXPECT_EQ(ops2.queued(), 0u);
    EXPECT_TRUE(ops2.take().empty());
}

// A Points op that names the points it overwrites is a request of its own,
// between those of the ops queued before and after it.
TEST(WindowOps, PointsThatMayBeRefusedGoAlone)
{
    ipc::SeriesOp set;
    set.kind = ipc::SeriesOp::Kind::Set;
    ipc::SeriesOp points;
    points.kind = ipc::SeriesOp::Kind::Points;
    points.was  = {1};
    agent::WindowOps ops;
    ops.queue(FIG, std::vector<ipc::SeriesOp>{set, set, points, set});
    ops.queue(FIG + 1, std::vector<ipc::SeriesOp>{set});
    ops.queue(FIG, std::vector<ipc::SeriesOp>{set});
    const auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 4u);
    EXPECT_EQ(reqs[0].ops, (std::vector<ipc::SeriesOp>{set, set}));
    EXPECT_EQ(reqs[1].ops, (std::vector<ipc::SeriesOp>{points}));
    EXPECT_EQ(reqs[2].ops, (std::vector<ipc::SeriesOp>{set, set}));
    EXPECT_EQ(reqs[3].figure_id, FIG + 1);
}

// receive() of an own STATE_OPS for a sent request answers it (no rebuild)
// and applies the ops to the cache; after rebuilt() an own answer rebuilds;
// another window's STATE_OPS rebuilds.
TEST(WindowOps, ReceiveAnswersOwnRequestAndRebuildsOtherwise)
{
    Built b;
    build(b, 2);
    agent::WindowOps ops;

    // An own request, answered: no rebuild, the Remove reaches the cache.
    ops.removed(FIG, *b.lines[0], &b.cache);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(7, reqs[0]);
    ipc::StateOpsPayload p;
    p.figure_id  = FIG;
    p.window_id  = SELF;
    p.request_id = 7;
    p.ops        = reqs[0].ops;
    EXPECT_EQ(ops.receive(p, SELF, &b.cache), agent::WindowOps::Received::InPlace);
    EXPECT_FALSE(cache_has(b.cache, b.lines[0]->node_id()));
    EXPECT_EQ(ops.pending(), 0u);

    // After rebuilt() of another figure: still answered in place.
    ops.removed(FIG, *b.lines[1], &b.cache);
    reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(8, reqs[0]);
    ops.rebuilt(FIG + 1);
    EXPECT_EQ(ops.pending(), 1u);

    // After rebuilt() of its figure: the figure no longer shows the own
    // request's ops, so they apply to it live.
    ops.rebuilt(FIG);
    p.request_id = 8;
    p.ops        = reqs[0].ops;
    EXPECT_EQ(ops.receive(p, SELF, &b.cache), agent::WindowOps::Received::ApplyLive);

    // Another window's structure ops apply live.
    Built b2;
    build(b2, 1);
    ipc::StateOpsPayload other;
    other.figure_id  = FIG;
    other.window_id  = OTHER;
    other.request_id = 9;
    other.ops.resize(1);
    other.ops[0].kind   = ipc::SeriesOp::Kind::Remove;
    other.ops[0].series = b2.lines[0]->node_id();
    EXPECT_EQ(ops.receive(other, SELF, &b2.cache), agent::WindowOps::Received::ApplyLive);
    EXPECT_FALSE(cache_has(b2.cache, b2.lines[0]->node_id()));

    // Ops the cache does not take (the series is gone): build it again.
    EXPECT_EQ(ops.receive(other, SELF, &b2.cache), agent::WindowOps::Received::CacheFailed);
}

// refused() of a sent request forgets its removal (added() then queues
// nothing); an unknown request is not one of these.
TEST(WindowOps, RefusedForgetsTheRemoval)
{
    Built b;
    build(b, 1);
    agent::WindowOps ops;
    ops.removed(FIG, *b.lines[0], &b.cache);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(7, reqs[0]);

    uint64_t figure = 0;
    EXPECT_TRUE(ops.refused(7, 409, &figure));
    EXPECT_EQ(figure, FIG) << "the figure to build again";
    EXPECT_EQ(ops.pending(), 0u);
    ops.added(FIG, b.fig, *b.lines[0], false, 0);
    EXPECT_EQ(ops.queued(), 0u);

    EXPECT_FALSE(ops.refused(999, 409));
}

// A new series (node ID 0) gets an ID with this window's id in its top bits,
// free in the figure, and a Create at the place it was given; without a
// client id it stays local.
TEST(WindowOps, NewSeriesGetsAClientIdAndACreate)
{
    Built b;
    build(b, 1);
    Axes& ax    = *b.fig.axes_mut()[0];
    auto& added = ax.line(std::vector<float>{0.f, 1.f, 2.f}, std::vector<float>{3.f, 4.f, 5.f});
    ASSERT_EQ(added.node_id(), 0u);

    agent::WindowOps local;
    local.added(FIG, b.fig, added, false, 1);
    EXPECT_EQ(added.node_id(), 0u);
    EXPECT_EQ(local.queued(), 0u);

    agent::WindowOps ops;
    ops.set_client(SELF);
    ops.added(FIG, b.fig, added, false, 1);
    const uint64_t id = added.node_id();
    EXPECT_EQ(id >> doc::NODE_COUNTER_BITS, SELF);
    EXPECT_NE(id & ((uint64_t{1} << doc::NODE_COUNTER_BITS) - 1), 0u);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 1u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(reqs[0].ops[0].series, id);
    EXPECT_EQ(reqs[0].ops[0].axes, ax.node_id());
    EXPECT_EQ(reqs[0].ops[0].index, 1u);

    // The cache takes the Create: the backend's copy has the new series.
    EXPECT_TRUE(ipc::apply_ops(b.cache, reqs[0].ops));
    EXPECT_TRUE(cache_has(b.cache, id));

    // A second new series gets another ID.
    auto& more = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 1.f});
    ops.added(FIG, b.fig, more, false, 2);
    EXPECT_NE(more.node_id(), 0u);
    EXPECT_NE(more.node_id(), id);
}

// A series taken out and put back in one step: moved, its Remove becomes a
// Move to its new axes and place; not moved (a replacement), the Remove stays
// and a Create with the same ID follows.
TEST(WindowOps, MoveTurnsTheRemoveIntoAMove)
{
    Figure fig;
    Axes&  top    = fig.subplot(2, 1, 1);
    Axes&  bottom = fig.subplot(2, 1, 2);
    auto&  s      = top.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    bottom.line(std::vector<float>{0.f, 1.f}, std::vector<float>{2.f, 3.f});
    auto d = ipc::capture_figure_document(fig, FIG);
    ASSERT_TRUE(d);
    const uint64_t id = s.node_id();
    ASSERT_NE(id, 0u);

    agent::WindowOps ops;
    ops.set_client(SELF);
    ops.removed(FIG, s, &*d);
    // The UI moves it: here, bottom gets a series with the same ID at 0.
    auto& moved = bottom.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    moved.set_node_id(id);
    bottom.move_series(1, 0);
    ops.added(FIG, fig, moved, true, 0);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 1u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Move);
    EXPECT_EQ(reqs[0].ops[0].series, id);
    EXPECT_EQ(reqs[0].ops[0].axes, bottom.node_id());
    EXPECT_EQ(reqs[0].ops[0].index, 0u);
    EXPECT_TRUE(reqs[0].ops[0].entry.empty());

    // A replacement: Remove, then Create with the same ID.
    agent::WindowOps rep;
    rep.set_client(SELF);
    rep.removed(FIG, moved, &*d);
    rep.added(FIG, fig, moved, false, 0);
    reqs = rep.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(reqs[0].ops[1].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(reqs[0].ops[1].series, id);
}

// A series moved into axes the backend does not have (a new subplot: node ID
// 0) stays local, and the backend keeps it where it was: its Remove is dropped.
TEST(WindowOps, MoveIntoUnknownAxesStaysLocal)
{
    Built b;
    build(b, 1);
    const uint64_t   id = b.lines[0]->node_id();
    agent::WindowOps ops;
    ops.set_client(SELF);
    ops.removed(FIG, *b.lines[0], &b.cache);
    Axes& fresh = b.fig.subplot(2, 1, 2);
    ASSERT_EQ(fresh.node_id(), 0u);
    auto& moved = fresh.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    moved.set_node_id(id);
    ops.added(FIG, b.fig, moved, true, 0);
    EXPECT_EQ(ops.queued(), 0u);
    // Not this window's to create again either.
    ops.added(FIG, b.fig, moved, false, 0);
    EXPECT_EQ(ops.queued(), 0u);
}
// The series of @p fig with node ID @p id.
static Series* series_with(const Figure& fig, uint64_t id)
{
    for (const Series* s : ipc::figure_series(fig))
        if (s->node_id() == id)
            return const_cast<Series*>(s);
    return nullptr;
}

// bridge() queues a Set for each edited node and nothing for a figure that
// shows its cache, nor for the figure's size (the window's).
TEST(WindowOps, BridgeQueuesSetsForEdits)
{
    Built b;
    build(b, 2);
    agent::WindowOps ops;
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u);

    b.fig.set_size(321, 123);
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u) << "the size is the window's";

    b.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    b.fig.axes()[0]->xlim(-2.0, 5.0);
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 2u);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    for (const auto& op : reqs[0].ops)
        EXPECT_EQ(op.kind, ipc::SeriesOp::Kind::Set);
    EXPECT_EQ(reqs[0].ops[0].node, uint8_t(ipc::PropertyNode::Axes));
    EXPECT_EQ(reqs[0].ops[0].axes, b.fig.axes()[0]->node_id());
    EXPECT_EQ(reqs[0].ops[1].node, uint8_t(ipc::PropertyNode::Series));
    EXPECT_EQ(reqs[0].ops[1].series, b.lines[0]->node_id());
}

// An unanswered edit stays in the shadow: the bridge does not send it again,
// another window's property change applies under it in place (no rebuild),
// and the answer leaves the shadow as the cache.
TEST(WindowOps, UnansweredEditsStayOnTop)
{
    Built b;
    build(b, 2);
    agent::WindowOps ops;
    const Color      mine(0.9f, 0.1f, 0.2f, 1.f);
    b.lines[0]->color(mine);
    ASSERT_EQ(ops.bridge(FIG, b.fig, b.cache), 1u);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(7, reqs[0]);
    EXPECT_NE(ops.shadow(FIG, b.cache), b.cache.doc);
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u) << "sent again";

    // Another window renames the second series and recolours the first; its
    // ops come first.
    auto theirs = ipc::build_figure(b.cache);
    ASSERT_TRUE(theirs);
    series_with(*theirs, b.lines[1]->node_id())->label("theirs");
    series_with(*theirs, b.lines[0]->node_id())->color(Color(0.f, 1.f, 0.f, 1.f));
    ipc::StateOpsPayload other;
    other.figure_id  = FIG;
    other.window_id  = OTHER;
    other.request_id = 3;
    ASSERT_TRUE(ipc::property_ops(*theirs, b.cache.doc, other.ops));
    ASSERT_EQ(other.ops.size(), 2u);

    const auto before = ops.shadow(FIG, b.cache);
    EXPECT_EQ(ops.receive(other, SELF, &b.cache), agent::WindowOps::Received::InPlace);
    const auto after = ops.shadow(FIG, b.cache);
    ASSERT_TRUE(ipc::update_figure(b.fig, before, after));
    EXPECT_EQ(b.lines[1]->label(), "theirs");
    EXPECT_FLOAT_EQ(b.lines[0]->color().r, mine.r) << "this window's unanswered colour stays";
    EXPECT_FLOAT_EQ(b.lines[0]->color().g, mine.g);
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u);

    // The answer: the backend applied this window's colour after theirs.
    ipc::StateOpsPayload p;
    p.figure_id  = FIG;
    p.window_id  = SELF;
    p.request_id = 7;
    p.ops        = reqs[0].ops;
    EXPECT_EQ(ops.receive(p, SELF, &b.cache), agent::WindowOps::Received::InPlace);
    EXPECT_EQ(ops.pending(), 0u);
    EXPECT_EQ(ops.shadow(FIG, b.cache), b.cache.doc);
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u);
}

// A Set-only request refused with 403 (a figure drawn by its app) builds
// nothing again and keeps the figure's edits local from then on; another
// refusal of a Set builds again from the cache.
TEST(WindowOps, RefusedSetsOfAnAppsFigureStayLocal)
{
    Built b;
    build(b, 1);
    agent::WindowOps ops;
    b.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    ASSERT_EQ(ops.bridge(FIG, b.fig, b.cache), 1u);
    auto reqs = ops.take();
    ops.sent(7, reqs[0]);
    EXPECT_FALSE(ops.refused(7, 403));
    b.lines[0]->label("later");
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u);

    Built c;
    build(c, 1);
    agent::WindowOps ops2;
    c.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    ASSERT_EQ(ops2.bridge(FIG, c.fig, c.cache), 1u);
    reqs = ops2.take();
    ops2.sent(8, reqs[0]);
    EXPECT_TRUE(ops2.refused(8, 409));
}

// An edit sent before a rebuild stays in the shadow (the backend applies it
// yet): the rebuilt figure takes it again from the shadow, the bridge does not
// send it twice, and its answer changes nothing.
TEST(WindowOps, AStaleEditStaysOnTopOfTheRebuild)
{
    Built b;
    build(b, 1);
    agent::WindowOps  ops;
    const std::string original = b.lines[0]->label();
    b.lines[0]->label("mine");
    ASSERT_EQ(ops.bridge(FIG, b.fig, b.cache), 1u);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(7, reqs[0]);
    ops.rebuilt();

    const auto shadow = ops.shadow(FIG, b.cache);
    EXPECT_NE(shadow, b.cache.doc);
    auto rebuilt = ipc::build_figure(b.cache);
    ASSERT_TRUE(rebuilt);
    ASSERT_TRUE(ipc::update_figure(*rebuilt, b.cache.doc, shadow));
    EXPECT_EQ(series_with(*rebuilt, b.lines[0]->node_id())->label(), "mine");
    EXPECT_EQ(ops.bridge(FIG, *rebuilt, b.cache), 0u) << "sent again";

    // An undo after the rebuild is a new edit, sent after the stale one.
    series_with(*rebuilt, b.lines[0]->node_id())->label(original);
    EXPECT_EQ(ops.bridge(FIG, *rebuilt, b.cache), 1u);
    auto undo = ops.take();
    ASSERT_EQ(undo.size(), 1u);
    ops.sent(8, undo[0]);

    ipc::StateOpsPayload p;
    p.figure_id       = FIG;
    p.window_id       = SELF;
    p.request_id      = 7;
    p.ops             = reqs[0].ops;
    const auto before = ops.shadow(FIG, b.cache);
    EXPECT_EQ(ops.receive(p, SELF, &b.cache), agent::WindowOps::Received::InPlace)
        << "a stale Set-only answer rebuilds";
    EXPECT_EQ(ops.shadow(FIG, b.cache), before) << "the answer moved the figure";
    EXPECT_EQ(ops.bridge(FIG, *rebuilt, b.cache), 0u);
    EXPECT_EQ(series_with(*rebuilt, b.lines[0]->node_id())->label(), original);
}

// A new subplot the backend does not have: bridge() gives its axes this
// window's node ID and queues one Layout op; once sent, the shadow has the
// axes and the bridge queues nothing; the op applied to a copy of the cache
// gives its document the new axes.
TEST(WindowOps, BridgeSendsANewSubplot)
{
    Built b;
    build(b, 1);
    agent::WindowOps ops;
    ops.set_client(SELF);
    Axes& fresh = b.fig.subplot(2, 1, 2);
    ASSERT_EQ(fresh.node_id(), 0u);

    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 1u);
    EXPECT_NE(fresh.node_id(), 0u);
    EXPECT_EQ(fresh.node_id() >> doc::NODE_COUNTER_BITS, SELF);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 1u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Layout);

    ops.sent(7, reqs[0]);
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u) << "the shadow has the new axes";

    auto copy = b.cache;
    EXPECT_TRUE(ipc::apply_ops(copy, reqs[0].ops));
    const auto ids = cache_axes(copy);
    EXPECT_NE(std::find(ids.begin(), ids.end(), fresh.node_id()), ids.end());
}

// A series moved into a new subplot as the UI does: the Remove queued by
// removed() is replaced by a Move, and the new axes' Layout op goes before
// it; the list applied to a copy of the cache's document puts the series on
// the new axes.
TEST(WindowOps, AMoveIntoANewSubplotFollowsItsLayout)
{
    Built b;
    build(b, 1);
    const uint64_t   id = b.lines[0]->node_id();
    agent::WindowOps ops;
    ops.set_client(SELF);
    ops.removed(FIG, *b.lines[0], &b.cache);

    Axes& fresh = b.fig.subplot(2, 1, 2);
    Axes& old   = *b.fig.axes()[0];
    ASSERT_EQ(old.series_mut().size(), 1u);
    auto& moved = fresh.adopt_series(std::move(old.series_mut()[0]));
    ASSERT_EQ(moved.node_id(), id);

    ops.added(FIG, b.fig, moved, true, 0, &b.cache);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Layout);
    EXPECT_EQ(reqs[0].ops[1].kind, ipc::SeriesOp::Kind::Move);
    EXPECT_EQ(reqs[0].ops[1].series, id);
    EXPECT_EQ(reqs[0].ops[1].axes, fresh.node_id());

    auto copy = b.cache;
    EXPECT_TRUE(ipc::apply_ops(copy, reqs[0].ops));
    EXPECT_EQ(series_axes(copy, id), fresh.node_id());
}

// Releasing a twin that has a series: the series leaves first (Remove), then
// the Layout; the undo (restore_twin) sends the Layout and creates the series
// again once the backend applied the removal.
TEST(WindowOps, ReleasingATwinWithASeriesRemovesItFirst)
{
    Figure fig;
    Axes&  host = fig.subplot(1, 1, 1);
    Axes&  twin = host.twinx();
    auto&  s    = twin.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    auto   d    = ipc::capture_figure_document(fig, FIG);
    ASSERT_TRUE(d);
    ipc::FigureDocument cache = std::move(*d);
    const uint64_t      sid   = s.node_id();
    const uint64_t      tid   = twin.node_id();
    ASSERT_NE(sid, 0u);
    ASSERT_NE(tid, 0u);
    ASSERT_TRUE(cache_has(cache, sid));

    auto built = ipc::build_figure(cache);
    ASSERT_TRUE(built);
    agent::WindowOps ops;
    Axes&            h        = *built->axes()[0];
    auto             released = h.release_twin();
    ASSERT_NE(released, nullptr);

    EXPECT_EQ(ops.bridge(FIG, *built, cache), 2u);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(reqs[0].ops[0].series, sid);
    EXPECT_EQ(reqs[0].ops[1].kind, ipc::SeriesOp::Kind::Layout);
    auto removed = cache;
    EXPECT_TRUE(ipc::apply_ops(removed, reqs[0].ops));

    // The undo: the twin comes back; the backend applied the removal, so the
    // window sends the layout again and creates the series.
    EXPECT_TRUE(h.restore_twin(released));
    ops.sent(7, reqs[0]);
    ipc::StateOpsPayload p;
    p.figure_id  = FIG;
    p.window_id  = SELF;
    p.request_id = 7;
    p.ops        = reqs[0].ops;
    EXPECT_EQ(ops.receive(p, SELF, &cache), agent::WindowOps::Received::InPlace);
    EXPECT_EQ(ops.bridge(FIG, *built, cache), 2u);
    reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Layout);
    EXPECT_EQ(reqs[0].ops[1].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(reqs[0].ops[1].series, sid);
    auto updated = cache;
    EXPECT_TRUE(ipc::apply_ops(updated, reqs[0].ops));
    EXPECT_TRUE(cache_has(updated, sid));
    EXPECT_EQ(series_axes(updated, sid), tid);
}

// Another window's Layout op is for the built figure to apply live and
// reaches the cache: the new axes are there.
TEST(WindowOps, AnotherWindowsLayoutAppliesLive)
{
    Built b;
    build(b, 1);
    const auto d0 = doc::decode<doc::fb::FigureDocT>(b.cache.doc);
    ASSERT_TRUE(d0);
    uint64_t fresh_id = 0;
    for (const auto& e : d0->axes)
        if (e && e->id >= fresh_id)
            fresh_id = e->id + 1;
    for (const auto& s : d0->series)
        if (s && s->id >= fresh_id)
            fresh_id = s->id + 1;

    Axes& fresh = b.fig.subplot(2, 1, 2);
    fresh.set_node_id(fresh_id);
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(b.fig, b.cache.doc, op));

    agent::WindowOps     ops;
    ipc::StateOpsPayload p;
    p.figure_id  = FIG;
    p.window_id  = OTHER;
    p.request_id = 3;
    p.ops.push_back(op);
    EXPECT_EQ(ops.receive(p, SELF, &b.cache), agent::WindowOps::Received::ApplyLive);
    const auto ids = cache_axes(b.cache);
    EXPECT_NE(std::find(ids.begin(), ids.end(), fresh_id), ids.end());
}

// A 3D axes the window adds reaches the backend, as a 2D one does: bridge()
// queues its Layout op.
TEST(WindowOps, A3DAxesIsSentInTheLayout)
{
    Built b;
    build(b, 1);
    Axes3D&          a3 = b.fig.subplot3d(2, 1, 2);
    agent::WindowOps ops;
    ops.set_client(SELF);
    EXPECT_GT(ops.bridge(FIG, b.fig, b.cache), 0u);
    size_t layouts = 0;
    for (const auto& r : ops.take())
        for (const auto& op : r.ops)
            if (op.kind == ipc::SeriesOp::Kind::Layout)
            {
                ++layouts;
                std::string why;
                EXPECT_TRUE(ipc::apply_ops(b.cache, std::vector<ipc::SeriesOp>{op}, &why)) << why;
            }
    EXPECT_EQ(layouts, 1u);
    const auto ids = cache_axes(b.cache);
    EXPECT_NE(std::find(ids.begin(), ids.end(), a3.node_id()), ids.end());
}

// Another window's structure ops (Create, Remove, Move, Layout) apply to the
// built figure as it is and reach the cache: no rebuild, and the figures'
// objects (axes, series) stay the same.
TEST(WindowOps, AnotherWindowsStructureOpsApplyLive)
{
    Built b;
    build(b, 3);
    agent::WindowOps ops;
    Axes*            ax0     = b.fig.axes()[0].get();
    const Series*    kept    = b.lines[2];
    const uint64_t   kept_id = kept->node_id();
    uint64_t         request = 0;

    // A payload with one op from another window.
    auto payload = [&](const ipc::SeriesOp& op)
    {
        ipc::StateOpsPayload p;
        p.figure_id  = FIG;
        p.window_id  = OTHER;
        p.request_id = ++request;
        p.ops        = {op};
        return p;
    };

    // Create: another window adds a line with a fresh node ID.
    {
        auto theirs = ipc::build_figure(b.cache);
        ASSERT_TRUE(theirs);
        auto& s =
            theirs->axes()[0]->line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
        s.set_node_id(fresh_node_id(b.cache));
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::create_op_for(*theirs, s, op));
        auto p = payload(op);
        EXPECT_FALSE(agent::receive_ops(ops, p, SELF, &b.cache, &b.fig));
        expect_shows_cache(b.fig, b.cache, "create");
    }

    // Remove: another window removes the first line.
    {
        ipc::SeriesOp op;
        op.kind   = ipc::SeriesOp::Kind::Remove;
        op.series = b.lines[0]->node_id();
        auto p    = payload(op);
        EXPECT_FALSE(agent::receive_ops(ops, p, SELF, &b.cache, &b.fig));
        expect_shows_cache(b.fig, b.cache, "remove");
    }

    // Move: another window reorders within the axes.
    {
        auto theirs = ipc::build_figure(b.cache);
        ASSERT_TRUE(theirs);
        Axes& tax = *theirs->axes()[0];
        ASSERT_TRUE(tax.move_series(0, tax.series().size() - 1));
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::move_op_for(*theirs, *tax.series().back(), op));
        auto p = payload(op);
        EXPECT_FALSE(agent::receive_ops(ops, p, SELF, &b.cache, &b.fig));
        expect_shows_cache(b.fig, b.cache, "move");
    }

    // Layout: another window adds a second axes.
    {
        auto theirs = ipc::build_figure(b.cache);
        ASSERT_TRUE(theirs);
        Axes& fresh = theirs->subplot(2, 1, 2);
        fresh.set_node_id(fresh_node_id(b.cache));
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(*theirs, b.cache.doc, op));
        auto p = payload(op);
        EXPECT_FALSE(agent::receive_ops(ops, p, SELF, &b.cache, &b.fig));
        expect_shows_cache(b.fig, b.cache, "layout");
    }

    // Nothing was rebuilt: the axes and the kept series are the same objects.
    EXPECT_EQ(b.fig.axes()[0].get(), ax0);
    EXPECT_EQ(find_series(b.fig, kept_id), kept);
}

// A failed live apply rebuilds that figure only (spectra-window's per-figure
// rebuild): the other figure keeps its place, pointer, axes and limits.
TEST(WindowOps, AFailedLiveApplyRebuildsOnlyThatFigure)
{
    // A figure like build()'s, captured with IPC ID @p id.
    auto make = [](uint64_t id)
    {
        auto  fig = std::make_unique<Figure>();
        Axes& ax  = fig->subplot(1, 1, 1);
        for (int i = 0; i < 2; ++i)
            ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
        auto d = ipc::capture_figure_document(*fig, id);
        EXPECT_TRUE(d);
        ipc::FigureDocument cache;
        if (d)
            cache = std::move(*d);
        return std::pair<std::unique_ptr<Figure>, ipc::FigureDocument>{std::move(fig),
                                                                       std::move(cache)};
    };

    auto                a = make(FIG);
    auto                b = make(FIG + 1);
    FigureRegistry      reg;
    const auto          ida     = reg.register_figure(std::move(a.first));
    const auto          idb     = reg.register_figure(std::move(b.first));
    ipc::FigureDocument cache_a = std::move(a.second);

    // B gets fixed x limits and a known place.
    Axes*   bax  = reg.get(idb)->axes()[0].get();
    Figure* bptr = reg.get(idb);
    bax->xlim(-3, 7);

    // A's live apply fails: one of its series is gone from the built figure
    // (removed locally; the cache still has it), and another window moves it.
    const uint64_t gone = reg.get(ida)->axes()[0]->series()[0]->node_id();
    ASSERT_TRUE(reg.get(ida)->axes()[0]->remove_series(0));
    auto theirs = ipc::build_figure(cache_a);
    ASSERT_TRUE(theirs);
    Axes& tax = *theirs->axes()[0];
    ASSERT_TRUE(tax.move_series(0, tax.series().size() - 1));
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::move_op_for(*theirs, *tax.series().back(), op));
    EXPECT_EQ(op.series, gone);
    agent::WindowOps     ops;
    ipc::StateOpsPayload p;
    p.figure_id  = FIG;
    p.window_id  = OTHER;
    p.request_id = 5;
    p.ops        = {op};
    EXPECT_TRUE(agent::receive_ops(ops, p, SELF, &cache_a, reg.get(ida)));

    // Rebuild A only, as spectra-window does.
    auto again = agent::build_again(FIG, cache_a, ops);
    ASSERT_TRUE(again);
    auto old = reg.replace(ida, std::move(again));
    ASSERT_TRUE(old);

    expect_shows_cache(*reg.get(ida), cache_a, "A");
    // B is untouched.
    EXPECT_EQ(reg.get(idb), bptr);
    EXPECT_EQ(reg.get(idb)->axes()[0].get(), bax);
    const auto xl = reg.get(idb)->axes()[0]->explicit_xlim();
    ASSERT_TRUE(xl);
    EXPECT_DOUBLE_EQ(xl->min, -3.0);
    EXPECT_DOUBLE_EQ(xl->max, 7.0);
    EXPECT_EQ(reg.all_ids().size(), 2u);
    EXPECT_EQ(reg.all_ids(), (std::vector<FigureRegistry::IdType>{ida, idb}));
}

#ifdef SPECTRA_TEST_DATA_TIPS
// A data tip on a series another window removes live is cleared, as on a
// local removal; the figure still shows the cache.
TEST(WindowOps, ADataTipOnASeriesRemovedLiveIsCleared)
{
    Built b;
    build(b, 2);
    agent::WindowOps ops;
    DataInteraction  di;
    wire_series_removed_callbacks(b.fig, [](const Series*) {});
    di.add_marker(1.0, 2.0, b.lines[0], 1, b.fig.axes()[0].get());
    di.add_marker(0.0, 1.0, b.lines[1], 0, b.fig.axes()[0].get());
    ASSERT_EQ(di.markers().size(), 2u);
    const Series* survivor = b.lines[1];

    // Another window removes the first line.
    ipc::SeriesOp op;
    op.kind   = ipc::SeriesOp::Kind::Remove;
    op.series = b.lines[0]->node_id();
    ipc::StateOpsPayload p;
    p.figure_id  = FIG;
    p.window_id  = OTHER;
    p.request_id = 4;
    p.ops        = {op};
    EXPECT_FALSE(agent::receive_ops(ops, p, SELF, &b.cache, &b.fig));
    di.drop_dead_targets();
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_EQ(di.markers()[0].series.get(), survivor);
    expect_shows_cache(b.fig, b.cache, "remove");
}
#endif