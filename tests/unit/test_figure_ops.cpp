// Structure changes by node ID (ipc/figure_ops.hpp) applied to the two forms
// a figure takes: its document (a window's cache) and a built Figure.  The
// same ops must leave the two equal, refuse together, and skip what a window
// already has in effect.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "doc/doc_state.hpp"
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

// The Move op of series @p id to axes @p axes at @p index.
ipc::SeriesOp move_op(uint64_t id, uint64_t axes, uint32_t index)
{
    ipc::SeriesOp op;
    op.kind   = ipc::SeriesOp::Kind::Move;
    op.series = id;
    op.axes   = axes;
    op.index  = index;
    return op;
}

// The series IDs of each axes of document @p d, in order.
std::vector<std::vector<uint64_t>> ids_per_axes(const doc::fb::FigureDocT& d)
{
    std::vector<std::vector<uint64_t>> out(d.axes.size());
    for (const auto& e : d.series)
        if (e && e->axes < out.size())
            out[e->axes].push_back(e->id);
    return out;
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

// Moving a series to another axes keeps its node ID, label and points; the
// document's entry follows it with its samples, and the Figure's document
// has the same series in each axes.
TEST(FigureOps, MoveToAnotherAxesKeepsDataAndId)
{
    Figure             fig;
    Axes&              top    = fig.subplot(2, 1, 1);
    Axes&              bottom = fig.subplot(2, 1, 2);
    std::vector<float> x{0.f, 1.f, 2.f};
    std::vector<float> y_m{1.f, 2.f, 3.f};
    std::vector<float> y_k{4.f, 5.f, 6.f};
    top.line(x, y_m).label("m");
    top.line(x, y_k).label("k");
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    ASSERT_EQ(d->samples.size(), 2u);
    const uint64_t m_id = top.series()[0]->node_id();
    const uint64_t k_id = top.series()[1]->node_id();
    ASSERT_NE(m_id, 0u);
    ASSERT_NE(k_id, 0u);
    ASSERT_NE(bottom.node_id(), 0u);
    std::vector<uint8_t> m_data;
    std::vector<uint8_t> k_data;
    for (const auto& s : d->samples)
        (s.series_index == 0 ? m_data : k_data) = s.data;
    ASSERT_FALSE(m_data.empty());
    ASSERT_FALSE(k_data.empty());

    const std::vector<ipc::SeriesOp> ops{move_op(m_id, bottom.node_id(), 0)};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(*d, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    // The Figure: "m" is in the bottom axes with its ID, label and points.
    ASSERT_EQ(top.series().size(), 1u);
    ASSERT_EQ(bottom.series().size(), 1u);
    EXPECT_EQ(top.series()[0]->node_id(), k_id);
    const Series& moved = *bottom.series()[0];
    EXPECT_EQ(moved.node_id(), m_id);
    EXPECT_EQ(moved.label(), "m");
    const auto* line = dynamic_cast<const LineSeries*>(&moved);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 3u);
    const auto on_figure = ipc::series_samples(moved, 1);
    ASSERT_EQ(on_figure.size(), 1u);
    EXPECT_EQ(on_figure[0].data, m_data);

    // The document: "m" is the bottom axes' series, its samples with it.
    auto value = doc::decode<doc::fb::FigureDocT>(d->doc);
    ASSERT_TRUE(value);
    ASSERT_EQ(value->axes.size(), 2u);
    ASSERT_EQ(value->series.size(), 2u);
    EXPECT_EQ(value->series[0]->id, k_id);
    EXPECT_EQ(value->series[1]->id, m_id);
    EXPECT_EQ(value->series[1]->axes, 1u);
    EXPECT_EQ(value->axes[1]->id, bottom.node_id());
    ASSERT_EQ(d->samples.size(), 2u);
    for (const auto& s : d->samples)
    {
        if (s.series_index == 1)
            EXPECT_EQ(s.data, m_data);
        else
        {
            EXPECT_EQ(s.series_index, 0u);
            EXPECT_EQ(s.data, k_data);
        }
    }

    // The two forms list the same series in each axes.
    EXPECT_EQ(ids_per_axes(doc::capture_document(fig)), ids_per_axes(*value));
}

// Moving a series within its axes changes its place, on the document and the
// Figure alike.
TEST(FigureOps, MoveWithinAxesReorders)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    AxesBase&      ax   = axes_of(fig);
    const uint64_t a_id = id_of(fig, "a");
    const uint64_t b_id = id_of(fig, "b");
    const uint64_t c_id = id_of(fig, "c");
    ASSERT_NE(a_id, 0u);
    std::vector<uint8_t> a_data;
    for (const auto& s : d->samples)
        if (s.series_index == 0)
            a_data = s.data;
    ASSERT_FALSE(a_data.empty());

    const std::vector<ipc::SeriesOp> ops{move_op(a_id, ax.node_id(), 2)};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(*d, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    const std::vector<uint64_t> want{b_id, c_id, a_id};
    std::vector<uint64_t>       on_figure;
    for (const auto& s : ax.series())
        on_figure.push_back(s->node_id());
    EXPECT_EQ(on_figure, want);

    auto value = doc::decode<doc::fb::FigureDocT>(d->doc);
    ASSERT_TRUE(value);
    std::vector<uint64_t> in_doc;
    for (const auto& e : value->series)
        in_doc.push_back(e->id);
    EXPECT_EQ(in_doc, want);
    bool found = false;
    for (const auto& s : d->samples)
        if (s.series_index == 2)
        {
            found = true;
            EXPECT_EQ(s.data, a_data);
        }
    EXPECT_TRUE(found);

    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);
}

// A Move of an unknown series or to an unknown axes is refused by the
// document and by Strict, leaving both unchanged.
TEST(FigureOps, MoveRefusals)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<uint8_t> doc_before = d->doc;
    AxesBase&                  ax         = axes_of(fig);
    const uint64_t             a_id       = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);
    ASSERT_NE(ax.node_id(), 0u);

    const std::vector<ipc::SeriesOp> cases{move_op(999999, ax.node_id(), 0),
                                           move_op(a_id, 999999, 2)};
    for (const ipc::SeriesOp& op : cases)
    {
        const std::vector<ipc::SeriesOp> ops{op};
        auto                             copy = *d;
        std::string                      why;
        EXPECT_FALSE(ipc::apply_ops(copy, ops, &why));
        EXPECT_FALSE(why.empty());
        EXPECT_EQ(copy.doc, doc_before);
        EXPECT_EQ(copy.samples.size(), 3u);

        why.clear();
        EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
        EXPECT_FALSE(why.empty());
        ASSERT_EQ(ax.series().size(), 3u);
        EXPECT_EQ(ax.series()[0]->node_id(), a_id);
    }
}

// move_op_for() names the series, its axes and its place; it refuses a
// series of another figure.
TEST(FigureOps, MoveOpFor)
{
    Figure fig;
    build(fig);
    ASSERT_TRUE(ipc::capture_figure_document(fig, 1));   // gives the node IDs
    AxesBase& ax = axes_of(fig);

    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::move_op_for(fig, *ax.series()[1], op));
    EXPECT_TRUE(op.kind == ipc::SeriesOp::Kind::Move);
    EXPECT_EQ(op.series, id_of(fig, "b"));
    EXPECT_EQ(op.axes, ax.node_id());
    EXPECT_EQ(op.index, 1u);
    EXPECT_TRUE(op.entry.empty());
    EXPECT_TRUE(op.samples.empty());

    Figure other;
    build(other);
    ASSERT_TRUE(ipc::capture_figure_document(other, 2));
    EXPECT_FALSE(ipc::move_op_for(fig, *axes_of(other).series()[0], op));
}

// A Figure built from the document differs from it in nothing: no Set op.
TEST(FigureOps, PropertyOpsEmptyForAFigureBuiltFromItsDocument)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    auto f2 = ipc::build_figure(*d);
    ASSERT_TRUE(f2);
    std::vector<ipc::SeriesOp> out;
    ASSERT_TRUE(ipc::property_ops(*f2, d->doc, out));
    EXPECT_TRUE(out.empty());
    out.clear();
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, out));
    EXPECT_TRUE(out.empty());
}

// The Figure's width and height are never compared: resizing is not an op.
TEST(FigureOps, PropertyOpsSkipsTheFiguresSize)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    fig.set_size(321, 123);
    std::vector<ipc::SeriesOp> out;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, out));
    EXPECT_TRUE(out.empty());
}

// One colour change is exactly one Set on that series, carrying SeriesProp::Color.
TEST(FigureOps, AColourChangeIsOneSet)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    axes_of(fig).series()[1]->color(Color{0.25f, 0.5f, 0.75f});
    std::vector<ipc::SeriesOp> out;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, out));
    ASSERT_EQ(out.size(), 1u);
    EXPECT_TRUE(out[0].kind == ipc::SeriesOp::Kind::Set);
    EXPECT_EQ(out[0].node, uint8_t(ipc::PropertyNode::Series));
    EXPECT_EQ(out[0].series, id_of(fig, "b"));
    bool has_color = false;
    for (const uint16_t p : out[0].props)
        if (p == uint16_t(doc::SeriesProp::Color))
            has_color = true;
    EXPECT_TRUE(has_color);
}

// The Set ops converge the document and a figure built from the original to
// the changed figure: both end at the same bytes.
TEST(FigureOps, SetOpsConverge)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<uint8_t> doc_before = d->doc;
    Axes&                      ax         = *fig.axes()[0];

    axes_of(fig).series()[0]->label("a2");
    axes_of(fig).series()[2]->color(Color{0.1f, 0.2f, 0.3f});
    ax.xlim(-5.0, 7.0);
    fig.suptitle("t");

    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, ops));
    ASSERT_FALSE(ops.empty());

    auto        copy = *d;
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(copy, ops, &why)) << why;
    EXPECT_NE(copy.doc, doc_before);

    // The same ops on a figure built from the original document, with both
    // figures at the same size so the bytes are comparable.
    auto f2 = ipc::build_figure(*d);
    ASSERT_TRUE(f2);
    fig.set_size(321, 123);
    f2->set_size(321, 123);
    ASSERT_TRUE(ipc::apply_ops(*f2, ops, ipc::OpsMode::Strict, &why)) << why;

    std::vector<ipc::SeriesOp> out;
    ASSERT_TRUE(ipc::property_ops(fig, copy.doc, out));
    EXPECT_TRUE(out.empty());
    auto f2_doc  = ipc::capture_figure_document(*f2, 1);
    auto fig_doc = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(f2_doc);
    ASSERT_TRUE(fig_doc);
    EXPECT_EQ(f2_doc->doc, fig_doc->doc);
}

// A bad Set (unknown series or axes ID, unknown node, unknown property ID, a
// state that does not decode) is refused on both forms, all or none.
TEST(FigureOps, SetRefusals)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<uint8_t> doc_before = d->doc;
    Axes&                      ax         = *fig.axes()[0];
    ASSERT_NE(ax.node_id(), 0u);
    ax.xlim(-5.0, 7.0);
    ax.series()[1]->color(Color{0.25f, 0.5f, 0.75f});

    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, ops));
    const ipc::SeriesOp* series_op = nullptr;
    const ipc::SeriesOp* axes_op   = nullptr;
    for (const ipc::SeriesOp& op : ops)
    {
        if (op.node == uint8_t(ipc::PropertyNode::Series))
            series_op = &op;
        if (op.node == uint8_t(ipc::PropertyNode::Axes))
            axes_op = &op;
    }
    ASSERT_NE(series_op, nullptr);
    ASSERT_NE(axes_op, nullptr);

    auto refused = [&](ipc::SeriesOp op)
    {
        auto                             doc = *d;
        std::string                      why;
        const std::vector<ipc::SeriesOp> ops{op};
        EXPECT_FALSE(ipc::apply_ops(doc, ops, &why));
        EXPECT_FALSE(why.empty());
        EXPECT_EQ(doc.doc, doc_before);
        EXPECT_EQ(doc.samples.size(), 3u);

        auto before = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(before);
        why.clear();
        EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
        EXPECT_FALSE(why.empty());
        auto after = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(after);
        EXPECT_EQ(after->doc, before->doc);
    };

    ipc::SeriesOp op = *series_op;
    op.series        = 0xdead;
    refused(op);

    op      = *axes_op;
    op.axes = 0xbeef;
    refused(op);

    op      = *series_op;
    op.node = 9;
    refused(op);

    op       = *series_op;
    op.props = {60000};
    refused(op);

    op       = *series_op;
    op.state = {1, 2, 3};
    refused(op);

    // All or none: a valid Remove of "a" plus a bad Set changes nothing.
    std::vector<ipc::SeriesOp> batch{remove_op(id_of(fig, "a")), *series_op};
    batch[1].series = 0xdead;
    std::string why;
    auto        doc = *d;
    EXPECT_FALSE(ipc::apply_ops(doc, batch, &why));
    EXPECT_EQ(doc.doc, doc_before);
    EXPECT_FALSE(ipc::apply_ops(fig, batch, ipc::OpsMode::Strict, &why));
    EXPECT_EQ(ax.series().size(), 3u);
    EXPECT_EQ(ax.series()[0]->label(), "a");
}

// Lenient on a window's Figure: a Set naming a series it does not have fails.
TEST(FigureOps, LenientSetOfAMissingSeriesFails)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    AxesBase& ax = axes_of(fig);
    ax.series()[1]->color(Color{0.25f, 0.5f, 0.75f});
    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, ops));
    ASSERT_EQ(ops.size(), 1u);
    ipc::SeriesOp op = ops[0];
    op.series        = 0xdead;
    const std::vector<ipc::SeriesOp> batch{op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, batch, ipc::OpsMode::Lenient, &why));
}

// A series added after the capture has no node ID: changing it yields no op.
TEST(FigureOps, PropertyOpsSkipsNodesWithoutIds)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    Axes& ax = *fig.axes()[0];
    ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}).label("d");
    ax.series()[3]->color(Color{0.9f, 0.1f, 0.2f});
    std::vector<ipc::SeriesOp> out;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, out));
    EXPECT_TRUE(out.empty());
}

// A batch that replaces a series with one of another kind (Remove, Create)
// then sets the new kind's properties: the Strict check takes the kind from
// the Create, not from the series it replaces.
TEST(FigureOps, SetAfterAKindChangeChecksTheNewKind)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);

    // The scatter the window made of "a", with a size of its own.
    Figure         other;
    Axes&          oax = other.subplot(1, 1, 1);
    ScatterSeries& sc  = oax.scatter(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    sc.set_node_id(a_id);
    auto od = ipc::capture_figure_document(other, 1);
    ASSERT_TRUE(od);
    sc.size(9.f);
    std::vector<ipc::SeriesOp> sets;
    ASSERT_TRUE(ipc::property_ops(other, od->doc, sets));
    ASSERT_EQ(sets.size(), 1u);
    ASSERT_EQ(sets[0].node, static_cast<uint8_t>(ipc::PropertyNode::SeriesKind));

    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(other, sc, create));
    create.axes  = axes_of(fig).node_id();
    create.index = 0;
    const std::vector<ipc::SeriesOp> ops{remove_op(a_id), create, sets[0]};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(*d, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;
    const auto* now = dynamic_cast<const ScatterSeries*>(axes_of(fig).series()[0].get());
    ASSERT_TRUE(now);
    EXPECT_EQ(now->node_id(), a_id);
    EXPECT_FLOAT_EQ(now->size(), 9.f);
}