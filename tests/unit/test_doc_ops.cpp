// The phase 2a prototype operations (src/doc/ops/document_ops.hpp): import and
// export IDs and buffers, all-or-none transactions with their change reports
// and inverses, and the refusals each rule makes.  The fixture document has 2
// axes with 2 line series each (tests/unit/doc_ops_fixture.hpp).

#include <gtest/gtest.h>
#include <cstdint>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <vector>

#include "doc/doc_state.hpp"
#include "doc/ops/document_ops.hpp"
#include "doc_ops_fixture.hpp"

using namespace spectra;
using namespace spectra::doc::ops;

namespace
{

// A transaction from client 1, number 1, made by a person.
Transaction txn(std::vector<Op> ops)
{
    Transaction t;
    t.client        = 1;
    t.id            = 1;
    t.base_revision = 0;
    t.origin        = Origin::User;
    t.label         = "t";
    t.ops           = std::move(ops);
    return t;
}

// Applies @p t, expects it to be refused and @p d to be as it was.
void expect_refused(Document& d, const Transaction& t)
{
    const Document before = d;
    const auto     res    = apply(d, t);
    EXPECT_FALSE(res.ok);
    EXPECT_FALSE(res.error.empty());
    EXPECT_TRUE(res.changes.empty());
    EXPECT_EQ(d, before);
}

}   // namespace

TEST(DocOps, ImportGivesIdsInDocumentOrder)
{
    const auto d = test::make_ops_document(2, 2);

    ASSERT_EQ(d.axes.size(), 2u);
    EXPECT_EQ(d.axes[0], make_node_id(0, 1));
    EXPECT_EQ(d.axes[1], make_node_id(0, 2));

    ASSERT_EQ(d.series.size(), 4u);
    for (size_t i = 0; i < d.series.size(); ++i)
    {
        EXPECT_EQ(d.series[i].id, make_node_id(0, 3 + i));
        EXPECT_FALSE(d.series[i].entry.empty());
        EXPECT_FALSE(d.series[i].samples.empty());
    }
    EXPECT_EQ(d.series[0].axes, d.axes[0]);
    EXPECT_EQ(d.series[1].axes, d.axes[0]);
    EXPECT_EQ(d.series[2].axes, d.axes[1]);
    EXPECT_EQ(d.series[3].axes, d.axes[1]);
}

TEST(DocOps, ExportRoundTrips)
{
    const auto d = test::make_ops_document(2, 2);

    const auto fig = doc::decode<doc::fb::FigureDocT>(export_figure_doc(d));
    ASSERT_TRUE(fig);
    ASSERT_EQ(fig->axes.size(), 2u);
    ASSERT_EQ(fig->series.size(), 4u);
    const uint32_t want_axes[] = {0, 0, 1, 1};
    for (size_t i = 0; i < fig->series.size(); ++i)
        EXPECT_EQ(fig->series[i]->axes, want_axes[i]);

    std::vector<std::vector<std::vector<uint8_t>>> samples;
    for (const auto& s : d.series)
        samples.push_back(s.samples);
    doc::ops::IdSource ids(0);
    const auto         d2 = import_document(export_figure_doc(d), samples, ids);
    ASSERT_TRUE(d2);
    EXPECT_EQ(*d2, d);
}

TEST(DocOps, ExportBuildsAFigure)
{
    const auto d   = test::make_ops_document(2, 2);
    const auto fig = doc::decode<doc::fb::FigureDocT>(export_figure_doc(d));
    ASSERT_TRUE(fig);

    Figure figure;
    ASSERT_TRUE(doc::apply_document(*fig, figure));

    ASSERT_EQ(figure.axes().size(), 2u);
    EXPECT_EQ(figure.axes()[0]->series().size(), 2u);
}

TEST(DocOps, CreateInsertsAtIndexAndClamps)
{
    auto         d      = test::make_ops_document(2, 2);
    const NodeId new_id = make_node_id(1, 1);
    const NodeId old2   = d.series[2].id;
    const NodeId old3   = d.series[3].id;

    const auto r1 = apply(d, txn({test::create_like(d, 0, new_id, d.axes[1], 1)}));
    ASSERT_TRUE(r1.ok) << r1.error;
    ASSERT_EQ(r1.changes.size(), 1u);
    EXPECT_EQ(r1.changes[0].to_axes, d.axes[1]);
    EXPECT_EQ(r1.changes[0].to_index, 1u);
    const auto idx = index_in_axes(d, new_id);
    ASSERT_TRUE(idx);
    EXPECT_EQ(*idx, 1u);
    ASSERT_EQ(d.series.size(), 5u);
    EXPECT_EQ(d.series[2].id, old2);
    EXPECT_EQ(d.series[3].id, new_id);
    EXPECT_EQ(d.series[4].id, old3);

    const NodeId new2 = make_node_id(1, 2);
    const auto   r2   = apply(d, txn({test::create_like(d, 0, new2, d.axes[1], 99)}));
    ASSERT_TRUE(r2.ok) << r2.error;
    ASSERT_EQ(r2.changes.size(), 1u);
    EXPECT_EQ(r2.changes[0].to_index, 3u);
    const auto idx2 = index_in_axes(d, new2);
    ASSERT_TRUE(idx2);
    EXPECT_EQ(*idx2, 3u);
    ASSERT_EQ(d.series.size(), 6u);
    EXPECT_EQ(d.series[5].id, new2);
}

TEST(DocOps, CreateOnEmptyAxesKeepsGrouping)
{
    auto d = test::make_ops_document(3, 2);
    ASSERT_EQ(d.series.size(), 6u);
    const NodeId mid_axes = d.axes[1];

    const auto r1 = apply(d, txn({remove_series(d.series[2].id), remove_series(d.series[3].id)}));
    ASSERT_TRUE(r1.ok) << r1.error;
    ASSERT_EQ(d.series.size(), 4u);

    const NodeId new_id = make_node_id(1, 1);
    const auto   r2     = apply(d, txn({test::create_like(d, 0, new_id, mid_axes, 0)}));
    ASSERT_TRUE(r2.ok) << r2.error;

    ASSERT_EQ(d.series.size(), 5u);
    EXPECT_EQ(d.series[2].id, new_id);
    EXPECT_EQ(d.series[2].axes, mid_axes);
    EXPECT_EQ(d.series[0].axes, d.axes[0]);
    EXPECT_EQ(d.series[1].axes, d.axes[0]);
    EXPECT_EQ(d.series[3].axes, d.axes[2]);
    EXPECT_EQ(d.series[4].axes, d.axes[2]);
}

TEST(DocOps, RemoveThenInverseRestoresExactly)
{
    const auto d = test::make_ops_document(2, 2);

    auto m = d;
    auto r = apply(m, txn({remove_series(d.series[1].id)}));
    ASSERT_TRUE(r.ok) << r.error;
    auto ri = apply(m, r.inverse);
    ASSERT_TRUE(ri.ok) << ri.error;
    EXPECT_EQ(m, d);

    auto m2 = d;
    auto r2 = apply(m2, txn({move_series(d.series[0].id, d.axes[1], 0)}));
    ASSERT_TRUE(r2.ok) << r2.error;
    auto r2i = apply(m2, r2.inverse);
    ASSERT_TRUE(r2i.ok) << r2i.error;
    EXPECT_EQ(m2, d);
}

TEST(DocOps, MoveReportsFromAndTo)
{
    auto         d  = test::make_ops_document(2, 2);
    const NodeId s0 = d.series[0].id;
    const NodeId s1 = d.series[1].id;

    const auto r = apply(d, txn({move_series(s0, d.axes[1], 1)}));
    ASSERT_TRUE(r.ok) << r.error;
    ASSERT_EQ(r.changes.size(), 1u);
    EXPECT_EQ(r.changes[0].from_axes, d.axes[0]);
    EXPECT_EQ(r.changes[0].from_index, 0u);
    EXPECT_EQ(r.changes[0].to_axes, d.axes[1]);
    EXPECT_EQ(r.changes[0].to_index, 1u);

    const auto idx = index_in_axes(d, s1);
    ASSERT_TRUE(idx);
    EXPECT_EQ(*idx, 0u);
}

TEST(DocOps, TransactionIsAllOrNothing)
{
    auto           d      = test::make_ops_document(2, 2);
    const Document before = d;
    const NodeId   s0     = d.series[0].id;
    const NodeId   s1     = d.series[1].id;

    const auto r =
        apply(d, txn({remove_series(s0), move_series(s1, d.axes[1], 0), remove_series(0xdead)}));
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
    EXPECT_TRUE(r.changes.empty());
    EXPECT_EQ(d, before);
}

TEST(DocOps, RefusalsOfEachRule)
{
    const auto   d            = test::make_ops_document(2, 2);
    const NodeId s0           = d.series[0].id;
    const NodeId unknown_axes = make_node_id(9, 9);

    Document m = d;
    expect_refused(m,
                   txn({create_series(0, d.axes[0], 0, d.series[0].entry, d.series[0].samples)}));

    m = d;
    expect_refused(m, txn({create_series(s0, d.axes[0], 0, d.series[0].entry)}));

    m = d;
    expect_refused(m, txn({create_series(make_node_id(1, 1), unknown_axes, 0, d.series[0].entry)}));

    m = d;
    expect_refused(
        m,
        txn({create_series(make_node_id(1, 1), d.axes[0], 0, std::vector<uint8_t>{1, 2, 3})}));

    m                   = d;
    Op bad_samples      = test::create_like(d, 0, make_node_id(1, 1), d.axes[0], 0);
    bad_samples.samples = {std::vector<uint8_t>{1, 2, 3}};
    expect_refused(m, txn({bad_samples}));

    m = d;
    expect_refused(m, txn({remove_series(0xdead)}));

    m = d;
    expect_refused(m, txn({move_series(0xdead, d.axes[0], 0)}));

    m = d;
    expect_refused(m, txn({move_series(s0, unknown_axes, 0)}));
}

TEST(DocOps, RemovedIdMayBeCreatedAgain)
{
    auto         d       = test::make_ops_document(2, 2);
    const NodeId s0      = d.series[0].id;
    const NodeId axes0   = d.axes[0];
    const auto   entry   = d.series[0].entry;
    const auto   samples = d.series[0].samples;

    const auto r = apply(d, txn({remove_series(s0)}));
    ASSERT_TRUE(r.ok) << r.error;

    const auto r2 = apply(d, txn({create_series(s0, axes0, 0, entry, samples)}));
    ASSERT_TRUE(r2.ok) << r2.error;
    EXPECT_EQ(d.series.size(), 4u);
    EXPECT_EQ(d.series[0].id, s0);
}

TEST(DocOps, InverseOfMultiOpTransaction)
{
    const auto d = test::make_ops_document(2, 2);
    auto       m = d;

    const auto r = apply(m,
                         txn({move_series(d.series[0].id, d.axes[1], 0),
                              remove_series(d.series[2].id),
                              test::create_like(d, 1, make_node_id(1, 1), d.axes[0], 0)}));
    ASSERT_TRUE(r.ok) << r.error;

    ASSERT_EQ(r.inverse.ops.size(), 3u);
    EXPECT_EQ(r.inverse.ops[0].kind, OpKind::RemoveSeries);   // undoes the create
    EXPECT_EQ(r.inverse.ops[1].kind, OpKind::CreateSeries);   // undoes the remove
    EXPECT_EQ(r.inverse.ops[2].kind, OpKind::MoveSeries);     // undoes the move
    EXPECT_EQ(r.inverse.label, "t");
    EXPECT_EQ(r.inverse.id, 1u);

    const auto ri = apply(m, r.inverse);
    ASSERT_TRUE(ri.ok) << ri.error;
    EXPECT_EQ(m, d);
}

TEST(DocOps, EstimatedSizeCountsPayload)
{
    const auto d = test::make_ops_document(2, 2);

    const auto create_op = test::create_like(d, 0, make_node_id(1, 1), d.axes[0], 0);
    size_t     payload   = create_op.entry.size();
    for (const auto& s : create_op.samples)
        payload += s.size();
    EXPECT_GT(estimated_message_size(txn({create_op})), payload);

    const auto remove = txn({remove_series(d.series[0].id)});
    EXPECT_LT(estimated_message_size(remove), size_t{100});
}
