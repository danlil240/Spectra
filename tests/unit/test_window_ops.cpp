// A window's structure changes (agent::WindowOps): what it queues for the
// backend (Remove, Create, Move as series leave and come into axes), and what it answers when the
// backend's STATE_OPS come back (its own request answered, another window's
// or a stale one rebuilding the figures), and a refused request forgetting
// the removal.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <algorithm>
#include <vector>

#include "agent/window_ops.hpp"
#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"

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
    EXPECT_FALSE(ops.receive(p, SELF, &b.cache));
    EXPECT_FALSE(cache_has(b.cache, b.lines[0]->node_id()));
    EXPECT_EQ(ops.pending(), 0u);

    // After rebuilt(): an own answer rebuilds.
    ops.removed(FIG, *b.lines[1], &b.cache);
    reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(8, reqs[0]);
    ops.rebuilt();
    p.request_id = 8;
    p.ops        = reqs[0].ops;
    EXPECT_TRUE(ops.receive(p, SELF, &b.cache));

    // Another window's structure ops rebuild.
    Built b2;
    build(b2, 1);
    ipc::StateOpsPayload other;
    other.figure_id  = FIG;
    other.window_id  = OTHER;
    other.request_id = 9;
    other.ops.resize(1);
    other.ops[0].kind   = ipc::SeriesOp::Kind::Remove;
    other.ops[0].series = b2.lines[0]->node_id();
    EXPECT_TRUE(ops.receive(other, SELF, &b2.cache));
    EXPECT_FALSE(cache_has(b2.cache, b2.lines[0]->node_id()));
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

    EXPECT_TRUE(ops.refused(7, 409));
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
    EXPECT_FALSE(ops.receive(other, SELF, &b.cache));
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
    EXPECT_FALSE(ops.receive(p, SELF, &b.cache));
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
    EXPECT_FALSE(ops.receive(p, SELF, &b.cache)) << "a stale Set-only answer rebuilds";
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
    EXPECT_FALSE(ops.receive(p, SELF, &cache));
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

// Another window's Layout op rebuilds this window's figures and reaches its
// cache: the new axes are there.
TEST(WindowOps, AnotherWindowsLayoutRebuilds)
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
    EXPECT_TRUE(ops.receive(p, SELF, &b.cache));
    const auto ids = cache_axes(b.cache);
    EXPECT_NE(std::find(ids.begin(), ids.end(), fresh_id), ids.end());
}

// A figure with a 3D axes keeps its layout local: bridge() queues no Layout
// op.
TEST(WindowOps, A3DFigureSendsNoLayout)
{
    Built b;
    build(b, 1);
    b.fig.subplot3d(2, 1, 2);
    agent::WindowOps ops;
    EXPECT_EQ(ops.bridge(FIG, b.fig, b.cache), 0u);
    auto reqs = ops.take();
    for (const auto& r : reqs)
        for (const auto& op : r.ops)
            EXPECT_NE(op.kind, ipc::SeriesOp::Kind::Layout);
}