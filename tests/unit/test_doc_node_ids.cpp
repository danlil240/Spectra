// Node IDs of a figure's axes and series in its document: capture gives every
// node one, keeps and re-gives them across captures, applies and files.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <cstdint>
#include <sstream>
#include <vector>

#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"
#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;

namespace
{

// FigureDocT holds unique_ptrs: copy it through its bytes, not by hand.
doc::fb::FigureDocT copy_doc(const doc::fb::FigureDocT& d)
{
    return *doc::decode<doc::fb::FigureDocT>(doc::encode(d));
}

// A 1x2 grid: subplot 1 with a line and a scatter, subplot 2 with one line and
// a twinx() with one line on the twin.  3 points each.
void build_base(Figure& fig)
{
    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y = {0.0f, 2.0f, 4.0f};
    Axes&                    a = fig.subplot(1, 2, 1);
    a.line(x, y);
    a.scatter(x, y);
    Axes& b = fig.subplot(1, 2, 2);
    b.line(x, y);
    Axes& t = b.twinx();
    t.line(x, y);
}

// The entry ids in document order: the axes (each host, then its twin), then
// every series (per axes in draw order, the twin after its host).
std::vector<uint64_t> doc_ids(const doc::fb::FigureDocT& d)
{
    std::vector<uint64_t> ids;
    for (const auto& e : d.axes)
        ids.push_back(e->id);
    for (const auto& e : d.series)
        ids.push_back(e->id);
    return ids;
}

// Every node of @p fig has no ID yet.
void expect_no_ids(const Figure& fig)
{
    for (const auto& a : fig.axes())
    {
        EXPECT_EQ(a->node_id(), 0u);
        for (const auto& s : a->series())
            EXPECT_EQ(s->node_id(), 0u);
        if (Axes* t = a->twin())
        {
            for (const auto& s : t->series())
            {
                EXPECT_EQ(s->node_id(), 0u);
            }
        }
    }
}

}   // namespace

TEST(DocNodeIds, CaptureGivesIdsInDocumentOrder)
{
    Figure fig;
    build_base(fig);
    expect_no_ids(fig);   // a new figure has no IDs yet

    const doc::fb::FigureDocT doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 3u);   // two hosts and the twin
    ASSERT_EQ(doc.series.size(), 4u);
    EXPECT_EQ(doc_ids(doc), (std::vector<uint64_t>{1, 4, 6, 2, 3, 5, 7}));

    // Each entry's ID is the live object's: the axes by grid cell, the twin
    // after its host, then the series of each axes in draw order.
    ASSERT_NE(fig.axes()[1]->twin(), nullptr);
    EXPECT_EQ(doc.axes[0]->id, fig.axes()[0]->node_id());
    EXPECT_EQ(doc.axes[1]->id, fig.axes()[1]->node_id());
    EXPECT_EQ(doc.axes[2]->id, fig.axes()[1]->twin()->node_id());
    const std::vector<const Series*> want = {fig.axes()[0]->series()[0].get(),
                                             fig.axes()[0]->series()[1].get(),
                                             fig.axes()[1]->series()[0].get(),
                                             fig.axes()[1]->twin()->series()[0].get()};
    for (size_t i = 0; i < want.size(); ++i)
        EXPECT_EQ(doc.series[i]->id, want[i]->node_id()) << "series " << i;
}

TEST(DocNodeIds, CaptureTwiceKeepsIds)
{
    Figure fig;
    build_base(fig);
    const auto a = doc::capture_document(fig);
    const auto b = doc::capture_document(fig);
    EXPECT_EQ(doc::encode(a), doc::encode(b));
}

TEST(DocNodeIds, NewSeriesGetsTheNextId)
{
    Figure fig;
    build_base(fig);
    const auto first = doc::capture_document(fig);
    ASSERT_EQ(first.series.size(), 4u);

    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y = {9.0f, 7.0f, 5.0f};
    Axes&                    a = fig.subplot(1, 2, 1);
    a.line(x, y);

    const auto second = doc::capture_document(fig);
    ASSERT_EQ(second.series.size(), 5u);

    // The new series (subplot 1's third, entry index 2) gets the next ID; the
    // old IDs are unchanged.
    EXPECT_EQ(second.series[2]->id, 8u);
    EXPECT_EQ(a.series()[2]->node_id(), 8u);   // the new line, live
    for (size_t i = 0; i < first.axes.size(); ++i)
        EXPECT_EQ(second.axes[i]->id, first.axes[i]->id) << "axes " << i;
    for (size_t i = 0; i < first.series.size(); ++i)
    {
        const size_t j = (i < 2) ? i : i + 1;   // the new entry sits at index 2
        EXPECT_EQ(second.series[j]->id, first.series[i]->id) << "series " << i;
    }
}

TEST(DocNodeIds, ApplyKeepsIds)
{
    Figure fig;
    build_base(fig);
    const auto first = doc::capture_document(fig);

    Figure dst;
    ASSERT_TRUE(doc::apply_document(first, dst));
    const auto second = doc::capture_document(dst);
    EXPECT_EQ(doc::encode(first), doc::encode(second));

    // The live node IDs match.
    ASSERT_EQ(dst.axes().size(), 2u);
    EXPECT_EQ(dst.axes()[0]->node_id(), first.axes[0]->id);
    EXPECT_EQ(dst.axes()[1]->node_id(), first.axes[1]->id);
    ASSERT_NE(dst.axes()[1]->twin(), nullptr);
    EXPECT_EQ(dst.axes()[1]->twin()->node_id(), first.axes[2]->id);
    const std::vector<const Series*> live = doc::document_series(dst);
    ASSERT_EQ(live.size(), first.series.size());
    for (size_t i = 0; i < live.size(); ++i)
        EXPECT_EQ(live[i]->node_id(), first.series[i]->id) << "series " << i;
}

TEST(DocNodeIds, DocumentWithoutIdsGetsThem)
{
    Figure fig;
    build_base(fig);
    const auto first = doc::capture_document(fig);

    doc::fb::FigureDocT no_ids = copy_doc(first);
    for (const auto& e : no_ids.axes)
        e->id = 0;
    for (const auto& e : no_ids.series)
        e->id = 0;

    Figure dst;
    ASSERT_TRUE(doc::apply_document(no_ids, dst));
    expect_no_ids(dst);

    const auto second = doc::capture_document(dst);
    EXPECT_EQ(doc_ids(second), (std::vector<uint64_t>{1, 4, 6, 2, 3, 5, 7}));
    EXPECT_EQ(doc::encode(second), doc::encode(first));
}

TEST(DocNodeIds, RepeatedIdIsReplaced)
{
    Figure fig;
    build_base(fig);
    const auto first = doc::capture_document(fig);
    ASSERT_EQ(first.series.size(), 4u);
    ASSERT_EQ(first.series[0]->id, 2u);

    doc::fb::FigureDocT doc = copy_doc(first);
    doc.series[1]->id       = doc.series[0]->id;   // a repeat of 2

    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    const std::vector<const Series*> live = doc::document_series(dst);
    ASSERT_EQ(live.size(), 4u);
    EXPECT_EQ(live[0]->node_id(), 2u);   // the first one keeps 2
    EXPECT_EQ(live[1]->node_id(), 0u);   // the repeat is dropped

    const auto second = doc::capture_document(dst);
    // Every ID is now non-zero and unique; the replaced one gets the next.
    const std::vector<uint64_t> ids = doc_ids(second);
    ASSERT_EQ(ids.size(), 7u);
    for (size_t i = 0; i < ids.size(); ++i)
    {
        EXPECT_NE(ids[i], 0u);
        for (size_t j = i + 1; j < ids.size(); ++j)
            EXPECT_NE(ids[i], ids[j]) << "ids " << i << " and " << j;
    }
    EXPECT_EQ(live[1]->node_id(), 8u);
}

TEST(DocNodeIds, OtherClientsIdsAreKeptNotCounted)
{
    Figure fig;
    build_base(fig);
    const auto first = doc::capture_document(fig);
    ASSERT_EQ(first.series.size(), 4u);

    const uint64_t client_id = (uint64_t{5} << doc::NODE_COUNTER_BITS) | 1;
    fig.axes()[0]->series()[0]->set_node_id(client_id);

    const std::vector<float> x = {0.0f, 1.0f, 2.0f};
    const std::vector<float> y = {1.0f, 3.0f, 5.0f};
    Axes&                    a = fig.subplot(1, 2, 1);
    a.line(x, y);

    const auto second = doc::capture_document(fig);
    ASSERT_EQ(second.series.size(), 5u);
    EXPECT_EQ(second.series[0]->id, client_id);   // kept, not counted
    EXPECT_EQ(a.series()[2]->node_id(), 8u);      // the new one counts from 7
}

TEST(DocNodeIds, StructureComparesIds)
{
    Figure fig;
    build_base(fig);
    const auto a = doc::capture_document(fig);
    auto       b = copy_doc(a);

    EXPECT_TRUE(doc::same_structure(a, b));
    EXPECT_TRUE(ipc::same_document_structure(doc::encode(a), doc::encode(b)));

    b.series[0]->id = 99;
    EXPECT_FALSE(doc::same_structure(a, b));
    EXPECT_FALSE(ipc::same_document_structure(doc::encode(a), doc::encode(b)));
    b.series[0]->id = a.series[0]->id;

    b.axes[0]->id = a.axes[0]->id + 1;
    EXPECT_FALSE(doc::same_structure(a, b));
    EXPECT_FALSE(ipc::same_document_structure(doc::encode(a), doc::encode(b)));
}

TEST(DocNodeIds, FileKeepsIds)
{
    Figure src;
    build_base(src);
    const auto want = doc::capture_document(src);   // save captures itself

    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    std::istringstream in(out.str(), std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));

    const auto got = doc::capture_document(dst);
    ASSERT_EQ(got.axes.size(), want.axes.size());
    ASSERT_EQ(got.series.size(), want.series.size());
    for (size_t i = 0; i < want.axes.size(); ++i)
        EXPECT_EQ(got.axes[i]->id, want.axes[i]->id) << "axes " << i;
    for (size_t i = 0; i < want.series.size(); ++i)
        EXPECT_EQ(got.series[i]->id, want.series[i]->id) << "series " << i;
}

TEST(DocNodeIds, CopiedSeriesHasNoId)
{
    // LineSeries is copy-constructible (Series' copy constructor, series.hpp).
    Figure fig;
    build_base(fig);
    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.series[0]->id, 2u);

    const auto& s = fig.axes()[0]->series()[0];
    LineSeries  copy(static_cast<const LineSeries&>(*s));
    EXPECT_EQ(s->node_id(), 2u);     // the original keeps its ID
    EXPECT_EQ(copy.node_id(), 0u);   // a copy has none
}