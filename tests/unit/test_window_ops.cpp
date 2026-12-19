// A window's structure changes (agent::WindowOps): what it queues for the
// backend (Remove on delete, Create on undo), and what it answers when the
// backend's STATE_OPS come back (its own request answered, another window's
// or a stale one rebuilding the figures), and a refused request forgetting
// the removal.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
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

}   // namespace

// deleted() queues a Remove only for a series the backend has (its node ID is
// in the cache's document); a local series (ID 0) and no cache queue nothing.
TEST(WindowOps, DeletedQueuesRemoveOnlyForWhatTheBackendHas)
{
    Built b;
    build(b, 1);
    const uint64_t id = b.lines[0]->node_id();
    ASSERT_NE(id, 0u);
    ASSERT_TRUE(cache_has(b.cache, id));

    agent::WindowOps ops;
    ops.deleted(FIG, *b.lines[0], &b.cache);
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
    ops2.deleted(FIG, lone, &b.cache);
    EXPECT_EQ(ops2.queued(), 0u);

    // No cache: nothing to check against, nothing queued.
    agent::WindowOps ops3;
    ops3.deleted(FIG, *b.lines[0], nullptr);
    EXPECT_EQ(ops3.queued(), 0u);
}

// restored() after deleted() queues a Create with the same series ID; a
// series never deleted queues nothing.
TEST(WindowOps, RestoredQueuesCreateWithTheSameId)
{
    Built b;
    build(b, 1);
    const uint64_t id = b.lines[0]->node_id();
    ASSERT_NE(id, 0u);

    agent::WindowOps ops;
    ops.deleted(FIG, *b.lines[0], &b.cache);
    ops.restored(FIG, b.fig, *b.lines[0]);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ASSERT_EQ(reqs[0].ops.size(), 2u);
    EXPECT_EQ(reqs[0].ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(reqs[0].ops[1].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(reqs[0].ops[1].series, id);

    agent::WindowOps ops2;
    ops2.restored(FIG, b.fig, *b.lines[0]);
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
    ops.deleted(FIG, *b.lines[0], &b.cache);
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
    ops.deleted(FIG, *b.lines[1], &b.cache);
    reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(8, reqs[0]);
    ops.rebuilt();
    p.request_id = 8;
    p.ops        = reqs[0].ops;
    EXPECT_TRUE(ops.receive(p, SELF, &b.cache));

    // Another window's ops rebuild.
    ipc::StateOpsPayload other;
    other.figure_id  = FIG;
    other.window_id  = OTHER;
    other.request_id = 9;
    EXPECT_TRUE(ops.receive(other, SELF, &b.cache));
}

// refused() of a sent request forgets its removal (restored() then queues
// nothing); an unknown request is not one of these.
TEST(WindowOps, RefusedForgetsTheRemoval)
{
    Built b;
    build(b, 1);
    agent::WindowOps ops;
    ops.deleted(FIG, *b.lines[0], &b.cache);
    auto reqs = ops.take();
    ASSERT_EQ(reqs.size(), 1u);
    ops.sent(7, reqs[0]);

    EXPECT_TRUE(ops.refused(7));
    EXPECT_EQ(ops.pending(), 0u);
    ops.restored(FIG, b.fig, *b.lines[0]);
    EXPECT_EQ(ops.queued(), 0u);

    EXPECT_FALSE(ops.refused(999));
}