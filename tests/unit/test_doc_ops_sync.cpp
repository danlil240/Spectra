// The phase 2a prototype sync (src/doc/ops/sync.hpp): the server orders
// transactions on one document, replicas apply their own changes at once and
// keep them pending, server changes go underneath, rejects and resyncs repair
// a lagging client, and randomised runs converge.  The fixture document has
// 3 axes with 2 line series each (tests/unit/doc_ops_fixture.hpp).

#include <gtest/gtest.h>
#include <deque>
#include <random>
#include <unordered_set>
#include <variant>
#include <vector>

#include "doc/ops/sync.hpp"
#include "doc_ops_fixture.hpp"

using namespace spectra;
using namespace spectra::doc::ops;

namespace
{

// Submits @p t, expects it to be committed, and returns the commit.  Does not
// throw: on failure it reports and returns a default Committed.
Committed commit(DocumentServer& s, const Transaction& t)
{
    auto out = s.submit(t);
    EXPECT_TRUE(std::holds_alternative<Committed>(out));
    if (!std::holds_alternative<Committed>(out))
    {
        ADD_FAILURE() << "submit did not commit";
        return {};
    }
    return std::get<Committed>(out);
}

// The invariants of a well-formed document: unique series IDs, every series
// on axes of the document, and the axes positions never decreasing along
// d.series.
bool well_formed(const Document& d)
{
    std::unordered_set<NodeId> ids;
    std::optional<size_t>      last_pos;
    for (const auto& s : d.series)
    {
        if (!ids.insert(s.id).second)
            return false;
        const auto pos = axes_index(d, s.axes);
        if (!pos)
            return false;
        if (last_pos && *pos < *last_pos)
            return false;
        last_pos = pos;
    }
    return true;
}

}   // namespace

TEST(DocOpsSync, LocalEditAppliesAtOnceAndCommits)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;

    auto e = r1.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e.send);
    const Transaction send = *e.send;
    EXPECT_FALSE(series_index(r1.view(), s0));
    EXPECT_EQ(r1.pending(), 1u);

    const Committed c = commit(server, send);
    EXPECT_TRUE(r1.receive(c));
    EXPECT_EQ(r1.pending(), 0u);
    EXPECT_TRUE(r2.receive(c));
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_TRUE(r2.view() == server.document());
    EXPECT_EQ(r1.revision(), 1u);
    EXPECT_EQ(r2.revision(), 1u);
}

TEST(DocOpsSync, ConcurrentEditsConverge)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;
    const NodeId    s1 = doc.series[1].id;
    const NodeId    a1 = doc.axes[1];

    auto e1 = r1.edit({move_series(s0, a1, 0)}, "mv");
    auto e2 = r2.edit({remove_series(s1)}, "rm");
    ASSERT_TRUE(e1.send);
    ASSERT_TRUE(e2.send);

    const Committed c1 = commit(server, *e1.send);
    const Committed c2 = commit(server, *e2.send);
    EXPECT_TRUE(r1.receive(c1));
    EXPECT_TRUE(r2.receive(c1));
    EXPECT_TRUE(r1.receive(c2));
    EXPECT_TRUE(r2.receive(c2));
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_TRUE(r2.view() == server.document());
    EXPECT_TRUE(r1.view() == r2.view());
}

TEST(DocOpsSync, ServerChangeGoesUnderPending)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s2 = doc.series[2].id;
    const NodeId    s3 = doc.series[3].id;
    const NodeId    a0 = doc.axes[0];

    auto e1 = r1.edit({move_series(s2, a0, 0)}, "mv");
    ASSERT_TRUE(e1.send);
    auto e2 = r2.edit({remove_series(s3)}, "rm");
    ASSERT_TRUE(e2.send);

    const Committed c = commit(server, *e2.send);
    EXPECT_TRUE(r1.receive(c));
    EXPECT_FALSE(series_index(r1.view(), s3));
    const auto pos = series_index(r1.view(), s2);
    ASSERT_TRUE(pos);
    EXPECT_EQ(r1.view().series[*pos].axes, a0);
    const auto idx = index_in_axes(r1.view(), s2);
    ASSERT_TRUE(idx);
    EXPECT_EQ(*idx, 0u);
    EXPECT_EQ(r1.pending(), 1u);

    const Committed c1 = commit(server, *e1.send);
    EXPECT_TRUE(r1.receive(c1));
    EXPECT_TRUE(r2.receive(c));
    EXPECT_TRUE(r2.receive(c1));
    EXPECT_EQ(r1.pending(), 0u);
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_TRUE(r2.view() == server.document());
}

TEST(DocOpsSync, ConflictIsRejected)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;

    auto e1 = r1.edit({remove_series(s0)}, "rm");
    auto e2 = r2.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e1.send);
    ASSERT_TRUE(e2.send);

    const Committed c   = commit(server, *e1.send);
    auto            out = server.submit(*e2.send);
    ASSERT_TRUE(std::holds_alternative<Rejected>(out));
    const Rejected rej = std::get<Rejected>(out);
    EXPECT_FALSE(rej.reason.empty());

    EXPECT_TRUE(r2.receive(c));
    r2.receive(rej);
    EXPECT_EQ(r2.pending(), 0u);
    EXPECT_TRUE(r2.view() == server.document());
    EXPECT_TRUE(r1.receive(c));
    EXPECT_TRUE(r1.view() == server.document());
}

TEST(DocOpsSync, UndoAndRedoGoThroughTheServer)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;
    const NodeId    a0 = doc.axes[0];

    auto e = r1.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e.send);
    const Committed c = commit(server, *e.send);
    EXPECT_TRUE(r1.receive(c));
    EXPECT_TRUE(r2.receive(c));

    auto u = r1.undo();
    ASSERT_TRUE(u.send);
    const auto u_pos = series_index(r1.view(), s0);
    ASSERT_TRUE(u_pos);
    EXPECT_EQ(r1.view().series[*u_pos].axes, a0);
    const auto u_idx = index_in_axes(r1.view(), s0);
    ASSERT_TRUE(u_idx);
    EXPECT_EQ(*u_idx, 0u);

    const Committed cu = commit(server, *u.send);
    EXPECT_TRUE(r1.receive(cu));
    EXPECT_TRUE(r2.receive(cu));
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_TRUE(r2.view() == server.document());
    EXPECT_TRUE(series_index(server.document(), s0));

    auto rd = r1.redo();
    ASSERT_TRUE(rd.send);
    const Committed cr = commit(server, *rd.send);
    EXPECT_TRUE(r1.receive(cr));
    EXPECT_TRUE(r2.receive(cr));
    EXPECT_FALSE(series_index(r1.view(), s0));
    EXPECT_FALSE(series_index(r2.view(), s0));
}

TEST(DocOpsSync, UndoLeavesSeriesChangedByOthers)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;
    const NodeId    a1 = doc.axes[1];
    const NodeId    a2 = doc.axes[2];

    auto e1 = r1.edit({move_series(s0, a1, 0)}, "mv");
    ASSERT_TRUE(e1.send);
    const Committed c1 = commit(server, *e1.send);
    EXPECT_TRUE(r1.receive(c1));
    EXPECT_TRUE(r2.receive(c1));

    auto e2 = r2.edit({move_series(s0, a2, 0)}, "mv");
    ASSERT_TRUE(e2.send);
    const Committed c2 = commit(server, *e2.send);
    EXPECT_TRUE(r1.receive(c2));
    EXPECT_TRUE(r2.receive(c2));

    auto u = r1.undo();
    EXPECT_FALSE(u.send);
    EXPECT_FALSE(u.error.empty());
    EXPECT_TRUE(r1.view() == server.document());
}

TEST(DocOpsSync, ScriptEditsAreNotUndone)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;

    auto e = r1.edit({remove_series(s0)}, "script", Origin::Script);
    ASSERT_TRUE(e.send);
    EXPECT_FALSE(r1.history().can_undo());
}

TEST(DocOpsSync, ResendIsIgnored)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;

    auto e = r1.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e.send);
    commit(server, *e.send);
    auto again = server.submit(*e.send);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(again));
}

TEST(DocOpsSync, ResyncFromTheLog)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;
    const NodeId    s1 = doc.series[1].id;
    const NodeId    a0 = doc.axes[0];
    const NodeId    a2 = doc.axes[2];

    // r1 stays offline; r2 makes and commits three edits, delivered to r2 only.
    auto e1 = r2.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e1.send);
    EXPECT_TRUE(r2.receive(commit(server, *e1.send)));
    auto e2 = r2.edit({move_series(s1, a2, 0)}, "mv");
    ASSERT_TRUE(e2.send);
    EXPECT_TRUE(r2.receive(commit(server, *e2.send)));
    auto e3 = r2.edit({test::create_like(r2.view(), 2, r2.ids().next(), a0, 0)}, "cr");
    ASSERT_TRUE(e3.send);
    EXPECT_TRUE(r2.receive(commit(server, *e3.send)));

    auto resend = r1.receive(server.resync(1, r1.revision()));
    EXPECT_TRUE(resend.empty());
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_EQ(r1.revision(), 3u);
    EXPECT_FALSE(r1.needs_resync());
}

TEST(DocOpsSync, ResyncWithTheFullDocument)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc, 2);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;
    const NodeId    s1 = doc.series[1].id;
    const NodeId    s3 = doc.series[3].id;
    const NodeId    a0 = doc.axes[0];
    const NodeId    a2 = doc.axes[2];

    // As ResyncFromTheLog, but the log only keeps the last 2 of 4 commits.
    auto e1 = r2.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e1.send);
    EXPECT_TRUE(r2.receive(commit(server, *e1.send)));
    auto e2 = r2.edit({move_series(s1, a2, 0)}, "mv");
    ASSERT_TRUE(e2.send);
    EXPECT_TRUE(r2.receive(commit(server, *e2.send)));
    auto e3 = r2.edit({test::create_like(r2.view(), 2, r2.ids().next(), a0, 0)}, "cr");
    ASSERT_TRUE(e3.send);
    EXPECT_TRUE(r2.receive(commit(server, *e3.send)));
    auto e4 = r2.edit({remove_series(s3)}, "rm");
    ASSERT_TRUE(e4.send);
    EXPECT_TRUE(r2.receive(commit(server, *e4.send)));

    const auto rs = server.resync(1, 0);
    ASSERT_TRUE(rs.full);
    auto resend = r1.receive(rs);
    EXPECT_TRUE(resend.empty());
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_EQ(r1.revision(), 4u);
    EXPECT_FALSE(r1.needs_resync());
}

TEST(DocOpsSync, ResyncResendsOnlyUnanswered)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;
    const NodeId    s1 = doc.series[1].id;
    const NodeId    a2 = doc.axes[2];

    // A is committed but its commit never reaches r1; B is never submitted.
    auto a = r1.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(a.send);
    commit(server, *a.send);
    auto b = r1.edit({move_series(s1, a2, 0)}, "mv");
    ASSERT_TRUE(b.send);
    const uint64_t b_id = b.send->id;

    auto resend = r1.receive(server.resync(1, r1.revision()));
    ASSERT_EQ(resend.size(), 1u);
    EXPECT_EQ(resend[0].id, b_id);
    // The view still shows A and B applied.
    EXPECT_FALSE(series_index(r1.view(), s0));
    const auto idx = index_in_axes(r1.view(), s1);
    ASSERT_TRUE(idx);
    EXPECT_EQ(*idx, 0u);

    const Committed cb = commit(server, resend[0]);
    EXPECT_TRUE(r1.receive(cb));
    EXPECT_EQ(r1.pending(), 0u);
    EXPECT_TRUE(r1.view() == server.document());
}

TEST(DocOpsSync, ResyncForgetsALostRejection)
{
    auto            doc = test::make_ops_document(3, 2, 4);
    DocumentServer  server(doc);
    DocumentReplica r1(1, server.document(), server.revision());
    DocumentReplica r2(2, server.document(), server.revision());
    const NodeId    s0 = doc.series[0].id;

    auto e2 = r2.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e2.send);
    EXPECT_TRUE(r2.receive(commit(server, *e2.send)));

    // r1 removes s0 too: the server rejects it, but the Rejected is lost.
    auto e1 = r1.edit({remove_series(s0)}, "rm");
    ASSERT_TRUE(e1.send);
    auto out = server.submit(*e1.send);
    ASSERT_TRUE(std::holds_alternative<Rejected>(out));

    auto resend = r1.receive(server.resync(1, r1.revision()));
    EXPECT_TRUE(resend.empty());
    EXPECT_EQ(r1.pending(), 0u);
    EXPECT_TRUE(r1.view() == server.document());
    EXPECT_FALSE(r1.history().can_undo());
}

TEST(DocOpsSync, RandomEditsConverge)
{
    size_t commits = 0;
    size_t rejects = 0;
    for (int seed = 1; seed <= 40; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937                 rng(static_cast<uint32_t>(seed));
        auto                         doc = test::make_ops_document(3, 2, 4);
        DocumentServer               server(doc, 8);
        std::vector<DocumentReplica> replicas;
        for (uint32_t client = 1; client <= 3; ++client)
            replicas.emplace_back(client, server.document(), server.revision());

        std::vector<std::deque<Transaction>>                       up(replicas.size());
        std::vector<std::deque<std::variant<Committed, Rejected>>> down(replicas.size());
        std::vector<bool>                                          online(replicas.size(), true);

        auto send = [&](size_t i, const DocumentReplica::Local& l)
        {
            if (l.send && online[i])
                up[i].push_back(*l.send);
        };
        // A random replica index satisfying pred, or nullopt when none does.
        auto pick = [&]<class P>(const P& pred) -> std::optional<size_t>
        {
            std::vector<size_t> candidates;
            for (size_t i = 0; i < replicas.size(); ++i)
                if (pred(i))
                    candidates.push_back(i);
            if (candidates.empty())
                return std::nullopt;
            return candidates[rng() % candidates.size()];
        };
        // Submits one up transaction of an online replica and fans the answer
        // out: commits to every online replica, a reject to its client.
        auto deliver_one = [&](size_t i)
        {
            Transaction t = std::move(up[i].front());
            up[i].pop_front();
            auto out = server.submit(t);
            if (std::holds_alternative<Committed>(out))
            {
                ++commits;
                const auto c = std::get<Committed>(out);
                for (size_t j = 0; j < replicas.size(); ++j)
                    if (online[j])
                        down[j].push_back(c);
            }
            else if (std::holds_alternative<Rejected>(out))
            {
                ++rejects;
                down[i].push_back(std::get<Rejected>(out));
            }
        };
        auto receive_one = [&](size_t i)
        {
            auto v = std::move(down[i].front());
            down[i].pop_front();
            if (std::holds_alternative<Committed>(v))
                EXPECT_TRUE(replicas[i].receive(std::get<Committed>(v)));
            else
                replicas[i].receive(std::get<Rejected>(v));
        };
        auto reconnect = [&](size_t i)
        {
            online[i] = true;
            for (auto& t :
                 replicas[i].receive(server.resync(replicas[i].client(), replicas[i].revision())))
                up[i].push_back(t);
        };

        for (int step = 0; step < 400; ++step)
        {
            const int roll = static_cast<int>(rng() % 100);
            if (roll < 35)
            {
                const auto i = pick([](size_t) { return true; });
                ASSERT_TRUE(i);
                auto&           r = replicas[*i];
                std::vector<Op> ops;
                const size_t    want = (rng() % 4 == 0) ? 2 : 1;
                for (size_t k = 0; k < want; ++k)
                {
                    if (r.view().series.empty())
                        continue;
                    const auto& node = r.view().series[rng() % r.view().series.size()];
                    const int   kind = static_cast<int>(rng() % 3);
                    if (kind == 0)
                        ops.push_back(remove_series(node.id));
                    else if (kind == 1)
                    {
                        const auto& axes = r.view().axes[rng() % r.view().axes.size()];
                        ops.push_back(move_series(node.id, axes, rng() % 4));
                    }
                    else
                    {
                        const auto& axes = r.view().axes[rng() % r.view().axes.size()];
                        ops.push_back(create_series(r.ids().next(),
                                                    axes,
                                                    rng() % 4,
                                                    node.entry,
                                                    node.samples));
                    }
                }
                if (ops.empty())
                    continue;
                const Origin origin = (rng() % 5 == 0) ? Origin::Script : Origin::User;
                send(*i, r.edit(std::move(ops), "e", origin));
            }
            else if (roll < 45)
            {
                const auto i = pick([](size_t) { return true; });
                ASSERT_TRUE(i);
                send(*i, (rng() % 2) ? replicas[*i].undo() : replicas[*i].redo());
            }
            else if (roll < 70)
            {
                const auto i = pick([&](size_t k) { return online[k] && !up[k].empty(); });
                if (i)
                    deliver_one(*i);
            }
            else if (roll < 95)
            {
                const auto i = pick([&](size_t k) { return online[k] && !down[k].empty(); });
                if (i)
                    receive_one(*i);
            }
            else if (roll < 98)
            {
                const auto i = pick([&](size_t k) { return online[k]; });
                if (i)
                {
                    online[*i] = false;
                    up[*i].clear();
                    down[*i].clear();
                }
            }
            else
            {
                const auto i = pick([&](size_t k) { return !online[k]; });
                if (i)
                    reconnect(*i);
            }

            for (size_t i = 0; i < replicas.size(); ++i)
            {
                EXPECT_FALSE(replicas[i].needs_resync());
                EXPECT_TRUE(well_formed(replicas[i].view()));
            }
            EXPECT_TRUE(well_formed(server.document()));
            if (::testing::Test::HasFailure())
                return;
        }

        // Everyone back online: drain the ups, then the downs.
        for (size_t i = 0; i < replicas.size(); ++i)
            if (!online[i])
                reconnect(i);
        bool any = true;
        while (any)
        {
            any = false;
            for (size_t i = 0; i < replicas.size(); ++i)
                while (!up[i].empty())
                {
                    any = true;
                    deliver_one(i);
                }
            for (size_t i = 0; i < replicas.size(); ++i)
                while (!down[i].empty())
                {
                    any = true;
                    receive_one(i);
                }
        }

        for (size_t i = 0; i < replicas.size(); ++i)
        {
            EXPECT_EQ(replicas[i].pending(), 0u);
            EXPECT_EQ(replicas[i].revision(), server.revision());
            EXPECT_TRUE(replicas[i].view() == server.document());
        }
    }
    EXPECT_GT(rejects, 0u);
    EXPECT_GT(commits, 1000u);
}