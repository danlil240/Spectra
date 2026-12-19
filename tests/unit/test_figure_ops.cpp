// Structure changes by node ID (ipc/figure_ops.hpp) applied to the two forms
// a figure takes: its document (a window's cache) and a built Figure.  The
// same ops must leave the two equal, refuse together, and skip what a window
// already has in effect.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"

using namespace spectra;

namespace
{

// One axes with three line series labelled "a", "b" and "c", three points
// each.  capture_figure_document() gives every axes and series its node ID.
void build(Figure& fig)
{
    Axes& ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0.f, 1.f, 2.f}, std::vector<float>{1.f, 2.f, 3.f}).label("a");
    ax.line(std::vector<float>{0.f, 1.f, 2.f}, std::vector<float>{2.f, 3.f, 4.f}).label("b");
    ax.line(std::vector<float>{0.f, 1.f, 2.f}, std::vector<float>{3.f, 4.f, 5.f}).label("c");
}

AxesBase& axes_of(Figure& fig)
{
    return *fig.axes()[0];
}

// The node ID of the series named @p name, or 0.
uint64_t id_of(Figure& fig, const std::string& name)
{
    for (const auto& s : axes_of(fig).series())
        if (s && s->label() == name)
            return s->node_id();
    return 0;
}

// The Remove op of the series with node ID @p id.
ipc::SeriesOp remove_op(uint64_t id)
{
    ipc::SeriesOp op;
    op.kind   = ipc::SeriesOp::Kind::Remove;
    op.series = id;
    return op;
}

}   // namespace

// Removing a series by node ID leaves the document and the Figure equal: the
// same bytes, and the samples of the later series shifted down.
TEST(FigureOps, RemovingASeriesLeavesDocAndFigureEqual)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    ASSERT_EQ(d->samples.size(), 3u);
    const std::vector<uint8_t> last_data = d->samples.at(2).data;
    const uint64_t             b_id      = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);

    const std::vector<ipc::SeriesOp> ops{remove_op(b_id)};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(*d, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);
    ASSERT_EQ(d->samples.size(), 2u);
    EXPECT_EQ(d->samples.at(1).series_index, 1u);
    EXPECT_EQ(d->samples.at(1).data, last_data);
}

// The Create op taken before a removal (its undo) brings the series back at
// its place with its node ID, label and points, on the document and the
// Figure alike.
TEST(FigureOps, AnUndoCreateBringsTheSeriesBack)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    AxesBase& ax = axes_of(fig);
    ASSERT_EQ(ax.series().size(), 3u);
    ASSERT_EQ(ax.series()[1]->label(), "b");

    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(fig, *ax.series()[1], create));
    const uint64_t                          b_id   = create.series;
    const std::vector<std::vector<uint8_t>> points = create.samples;

    const std::vector<ipc::SeriesOp> removal{remove_op(b_id)};
    const std::vector<ipc::SeriesOp> undo{create};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(*d, removal, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, removal, ipc::OpsMode::Strict, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(*d, undo, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, undo, ipc::OpsMode::Strict, &why)) << why;

    ASSERT_EQ(ax.series().size(), 3u);
    EXPECT_EQ(ax.series()[1]->node_id(), b_id);
    EXPECT_EQ(ax.series()[1]->label(), "b");
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);
    // Its points are back in the document's samples and on the Figure.
    bool found = false;
    for (const auto& s : d->samples)
        if (s.series_index == 1)
        {
            found = true;
            ASSERT_FALSE(s.append);
            EXPECT_EQ(s.data, points.at(0));
        }
    EXPECT_TRUE(found);
    const auto on_figure = ipc::series_samples(*ax.series()[1], 1);
    ASSERT_EQ(on_figure.size(), points.size());
    for (size_t i = 0; i < points.size(); ++i)
        EXPECT_EQ(on_figure[i].data, points[i]);
    // The document builds the same Figure back.
    auto built = ipc::build_figure(*d);
    ASSERT_TRUE(built);
    auto built_doc = ipc::capture_figure_document(*built, 1);
    ASSERT_TRUE(built_doc);
    EXPECT_EQ(built_doc->doc, d->doc);
}

// All or none: {Remove a, Remove 999999} fails on both forms, leaving them
// unchanged.
TEST(FigureOps, AllOrNone)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<uint8_t> doc_before = d->doc;

    const std::vector<ipc::SeriesOp> ops{remove_op(id_of(fig, "a")), remove_op(999999)};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(*d, ops, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(d->doc, doc_before);
    EXPECT_EQ(d->samples.size(), 3u);

    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(axes_of(fig).series().size(), 3u);
}

// Lenient on a window's Figure: an op already in effect (removing a series
// it lacks) is skipped and the others apply; a Create of a series it has is
// skipped too.
TEST(FigureOps, LenientSkipsWhatIsAlreadyThere)
{
    Figure fig;
    build(fig);
    ASSERT_TRUE(ipc::capture_figure_document(fig, 1));   // gives the node IDs
    const uint64_t a_id = id_of(fig, "a");
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(a_id, 0u);
    ASSERT_NE(b_id, 0u);
    std::string why;
    // The Figure already lacks "a".
    const std::vector<ipc::SeriesOp> only_a{remove_op(a_id)};
    ASSERT_TRUE(ipc::apply_ops(fig, only_a, ipc::OpsMode::Strict, &why)) << why;
    ASSERT_EQ(axes_of(fig).series().size(), 2u);

    // Removing "a" again is skipped; "b" goes.
    const std::vector<ipc::SeriesOp> ops{remove_op(a_id), remove_op(b_id)};
    EXPECT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Lenient, &why)) << why;
    ASSERT_EQ(axes_of(fig).series().size(), 1u);
    EXPECT_EQ(axes_of(fig).series()[0]->label(), "c");

    // Creating "c" again is skipped: it is already there.
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(fig, *axes_of(fig).series()[0], create));
    const std::vector<ipc::SeriesOp> only_create{create};
    EXPECT_TRUE(ipc::apply_ops(fig, only_create, ipc::OpsMode::Lenient, &why)) << why;
    EXPECT_EQ(axes_of(fig).series().size(), 1u);
}

// A Create the document refuses: ID 0, an ID a series has, an axes' ID, an
// unknown axes ID, and an entry that does not verify.
TEST(FigureOps, CreateRefusals)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    AxesBase& ax = axes_of(fig);
    ASSERT_NE(ax.node_id(), 0u);
    const uint64_t b_id = id_of(fig, "b");

    // A valid Create for "a", to re-target case by case.
    ipc::SeriesOp base;
    ASSERT_TRUE(ipc::create_op_for(fig, *ax.series()[0], base));

    auto refused = [&](ipc::SeriesOp op)
    {
        auto                             doc = *d;
        std::string                      why;
        const std::vector<ipc::SeriesOp> ops{op};
        EXPECT_FALSE(ipc::apply_ops(doc, ops, &why));
        EXPECT_FALSE(why.empty());
    };

    ipc::SeriesOp op = base;
    op.series        = 0;
    refused(op);

    op        = base;
    op.series = b_id;
    refused(op);

    op        = base;
    op.series = ax.node_id();
    refused(op);

    op        = base;
    op.series = 888888;
    op.axes   = 999999;
    refused(op);

    op        = base;
    op.series = 777777;
    op.entry  = {1, 2, 3};
    refused(op);
}