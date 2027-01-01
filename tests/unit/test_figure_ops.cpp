// Structure changes by node ID (ipc/figure_ops.hpp) applied to the two forms
// a figure takes: its document (a window's cache) and a built Figure.  The
// same ops must leave the two equal, refuse together, and skip what a window
// already has in effect.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>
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

// The Layout op that adds an empty subplot beside the axes the figure has,
// keeping that axes.
ipc::SeriesOp add_subplot_layout(Figure& fig)
{
    doc::fb::FigureDocT layout;
    layout.grid_rows  = 2;
    layout.grid_cols  = 1;
    auto existing     = std::make_unique<doc::fb::AxesEntryT>();
    existing->id      = axes_of(fig).node_id();
    existing->cell    = 0;
    existing->twin_of = -1;
    layout.axes.push_back(std::move(existing));
    auto fresh     = std::make_unique<doc::fb::AxesEntryT>();
    fresh->id      = 12345;
    fresh->cell    = 1;
    fresh->twin_of = -1;
    fresh->axes.Set(doc::fb::AxesStateT{});
    layout.axes.push_back(std::move(fresh));
    ipc::SeriesOp op;
    op.kind  = ipc::SeriesOp::Kind::Layout;
    op.entry = doc::encode(layout);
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

// Applies the Layout op @p op, Strict, to a fresh figure built from the
// before-document @p d.  What the document form gives @p d is the expected
// result: the bytes of the built figure's capture must match it (else the
// decoded IDs, cells, twin hosts and series axes are compared).  @p dropped
// takes the axes the layout removes.
void layout_on_built_figure(const ipc::FigureDocument&              d,
                            const ipc::SeriesOp&                    op,
                            std::vector<std::unique_ptr<AxesBase>>* dropped)
{
    std::string         why;
    ipc::FigureDocument expected = d;
    ASSERT_TRUE(ipc::apply_ops(expected, std::vector<ipc::SeriesOp>{op}, &why)) << why;
    auto built = ipc::build_figure(d);
    ASSERT_TRUE(built);
    std::vector<std::unique_ptr<AxesBase>> built_dropped;
    ASSERT_TRUE(ipc::apply_ops(*built,
                               std::vector<ipc::SeriesOp>{op},
                               ipc::OpsMode::Strict,
                               &why,
                               &built_dropped))
        << why;
    const auto after = ipc::capture_figure_document(*built, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, expected.doc);
    if (after->doc != expected.doc)
    {
        auto g = doc::decode<doc::fb::FigureDocT>(after->doc);
        auto e = doc::decode<doc::fb::FigureDocT>(expected.doc);
        ASSERT_TRUE(g);
        ASSERT_TRUE(e);
        ASSERT_EQ(g->axes.size(), e->axes.size());
        for (size_t i = 0; i < g->axes.size() && i < e->axes.size(); ++i)
        {
            EXPECT_EQ(g->axes[i]->id, e->axes[i]->id);
            EXPECT_EQ(g->axes[i]->cell, e->axes[i]->cell);
            EXPECT_EQ(g->axes[i]->twin_of, e->axes[i]->twin_of);
        }
        EXPECT_EQ(ids_per_axes(*g), ids_per_axes(*e));
    }
    if (dropped)
        *dropped = std::move(built_dropped);
}

// The kept samples grouped by series, in series order: each series' blocks
// concatenated (the ops may leave the blocks of a series anywhere).
std::vector<std::pair<uint32_t, std::vector<uint8_t>>> samples_by_series(
    const std::vector<ipc::FigureSamples>& samples)
{
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> out;
    for (const auto& s : samples)
    {
        bool found = false;
        for (auto& p : out)
            if (p.first == s.series_index)
            {
                p.second.insert(p.second.end(), s.data.begin(), s.data.end());
                found = true;
                break;
            }
        if (!found)
            out.emplace_back(s.series_index, s.data.bytes());
    }
    std::sort(out.begin(),
              out.end(),
              [](const auto& x, const auto& y) { return x.first < y.first; });
    return out;
}

// invert_ops() gives the ops that undo @p ops on document @p before: applied
// after them, they restore @p before exactly.
void expect_invert_restores(const ipc::FigureDocument&        before,
                            const std::vector<ipc::SeriesOp>& ops)
{
    std::vector<ipc::SeriesOp> inv;
    std::string                why;
    ASSERT_TRUE(ipc::invert_ops(before, ops, inv, &why)) << why;
    ipc::FigureDocument after = before;
    ASSERT_TRUE(ipc::apply_ops(after, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(after, inv, &why)) << why;
    EXPECT_EQ(after.doc, before.doc);
    EXPECT_EQ(samples_by_series(after.samples), samples_by_series(before.samples));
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
    const std::vector<uint8_t> last_data = d->samples.at(2).data.bytes();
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
        (s.series_index == 0 ? m_data : k_data) = s.data.bytes();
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
            a_data = s.data.bytes();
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

// Neither is a value that is not a number: a window that found it different
// from itself sent it in every frame, for ever.
TEST(FigureOps, AValueThatIsNoNumberIsNoChange)
{
    const double nan = std::nan("");
    Figure       fig;
    build(fig);
    auto& ax = *fig.axes()[0];
    ax.text(1.0f, std::nanf(""), "nowhere");
    ax.annotate("arrow", 1.0f, std::nanf(""), 2.0f, 3.0f);
    ax.xticks({0.0, nan, 2.0});
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    std::vector<ipc::SeriesOp> out;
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

// The Layout op of a figure that matches its document: nothing to send.
TEST(FigureOps, LayoutOpOfAnEqualFigureIsNone)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    ipc::SeriesOp op;
    EXPECT_FALSE(ipc::layout_op(fig, d->doc, op));
}

// A subplot added below reaches the document as a Layout op: the new axes
// with its state and node ID, the rest by ID; the samples keep their places.
TEST(FigureOps, LayoutAddsASubplotBelow)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    Axes& ax = fig.subplot(2, 1, 2);
    ax.set_node_id(12345);
    ax.xlabel("x");
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(d->doc, &d->samples, std::vector<ipc::SeriesOp>{op}, &why)) << why;
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);
    ASSERT_EQ(after->samples.size(), d->samples.size());
    for (size_t i = 0; i < after->samples.size(); ++i)
    {
        EXPECT_EQ(after->samples[i].series_index, d->samples[i].series_index);
        EXPECT_EQ(after->samples[i].data, d->samples[i].data);
    }
}

// A column added to the right, as add_subplot(right) remaps the cells: the
// Layout op moves the axes over, gives the new one its place and state, and
// the samples follow their series.
TEST(FigureOps, LayoutAddsAColumnAndMovesCells)
{
    Figure fig;
    Axes&  a = fig.subplot(2, 1, 1);
    a.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}).label("a");
    Axes& b = fig.subplot(2, 1, 2);
    b.line(std::vector<float>{0.f, 1.f}, std::vector<float>{2.f, 3.f}).label("b");
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    ASSERT_EQ(d->samples.size(), 2u);

    std::vector<std::unique_ptr<Axes>> old = std::move(fig.axes_mut());
    fig.axes_mut().resize(4);
    for (size_t i = 0; i < old.size(); ++i)
        if (old[i])
            fig.axes_mut()[2 * i] = std::move(old[i]);
    fig.set_grid(2, 2);
    Axes& n = fig.subplot(2, 2, 0 * 2 + 1 + 1);
    n.set_node_id(54321);

    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(d->doc, &d->samples, std::vector<ipc::SeriesOp>{op}, &why)) << why;
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);
    ASSERT_EQ(after->samples.size(), d->samples.size());
    for (size_t i = 0; i < after->samples.size(); ++i)
    {
        EXPECT_EQ(after->samples[i].series_index, d->samples[i].series_index);
        EXPECT_EQ(after->samples[i].data, d->samples[i].data);
    }
}

// Axes that share with each other still do when the cells change places.
TEST(FigureOps, LayoutKeepsAxesThatShareWithEachOther)
{
    Figure fig;
    for (int i = 1; i <= 4; ++i)
        fig.subplot(4, 1, i).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    fig.axes_mut()[0]->twinx().line(std::vector<float>{0.f, 1.f}, std::vector<float>{3.f, 2.f});
    fig.axes_mut()[2]->sharex(*fig.axes_mut()[0]);
    fig.axes_mut()[3]->sharex(*fig.axes_mut()[0]);
    fig.axes_mut()[3]->sharey(*fig.axes_mut()[1]);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);

    // The first of the group goes to the end.
    auto& list = fig.axes_mut();
    std::rotate(list.begin(), list.begin() + 1, list.end());
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
    std::string why;
    ASSERT_TRUE(ipc::apply_ops(d->doc, &d->samples, std::vector<ipc::SeriesOp>{op}, &why)) << why;
    const auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);

    const auto rebuilt = ipc::build_figure(*d);
    ASSERT_TRUE(rebuilt);
    ASSERT_EQ(rebuilt->axes().size(), 4u);
    rebuilt->axes_mut()[3]->xlim(5.0, 6.0);
    EXPECT_DOUBLE_EQ(rebuilt->axes()[1]->x_limits().min, 5.0);
    EXPECT_DOUBLE_EQ(rebuilt->axes()[2]->x_limits().min, 5.0);
    EXPECT_NE(rebuilt->axes()[0]->x_limits().min, 5.0);
    rebuilt->axes_mut()[2]->ylim(7.0, 8.0);
    EXPECT_DOUBLE_EQ(rebuilt->axes()[0]->y_limits().min, 7.0);
}

// A new axes brings its link along, to the document and to a figure, both ways.
TEST(FigureOps, LayoutLinksANewAxes)
{
    Figure fig;
    for (int i = 1; i <= 2; ++i)
        fig.subplot(2, 1, i).line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    fig.axes_mut()[0]->twinx();
    fig.axes_mut()[1]->sharex(*fig.axes_mut()[0]);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const auto before = d->doc;
    const auto shown  = ipc::build_figure(*d);
    ASSERT_TRUE(shown);

    Axes& made = fig.subplot(3, 1, 3);
    made.set_node_id(12345);
    made.sharex(*fig.axes_mut()[1]);
    made.sharey(*fig.axes_mut()[1]);
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
    const std::vector<ipc::SeriesOp> ops{op};
    std::vector<ipc::SeriesOp>       undo;
    std::string                      why;
    ASSERT_TRUE(ipc::invert_ops(*d, ops, undo, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(*d, ops, &why)) << why;
    const auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);

    const auto linked = [&]
    {
        ASSERT_EQ(shown->axes().size(), 3u);
        shown->axes_mut()[0]->xlim(5.0, 6.0);
        shown->axes_mut()[1]->ylim(7.0, 8.0);
        EXPECT_DOUBLE_EQ(shown->axes()[2]->x_limits().min, 5.0);
        EXPECT_DOUBLE_EQ(shown->axes()[2]->y_limits().min, 7.0);
        EXPECT_NE(shown->axes()[0]->y_limits().min, 7.0);
    };
    ASSERT_TRUE(ipc::apply_ops(*shown, ops, ipc::OpsMode::Strict, &why)) << why;
    linked();

    std::vector<ipc::SeriesOp> redo;
    ASSERT_TRUE(ipc::invert_ops(*d, undo, redo, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(*d, undo, &why)) << why;
    EXPECT_EQ(d->doc, before);
    ASSERT_TRUE(ipc::apply_ops(*shown, undo, ipc::OpsMode::Strict, &why)) << why;
    EXPECT_EQ(shown->axes().size(), 2u);
    EXPECT_FALSE(shown->axes()[1]->y_shared());
    ASSERT_TRUE(ipc::apply_ops(*shown, redo, ipc::OpsMode::Strict, &why)) << why;
    linked();
}

// A twinx() twin: the Layout op adds the twin entry after its host; removed
// again, it drops it.  The host's series and its samples stay.
TEST(FigureOps, LayoutAddsAndRemovesATwin)
{
    Figure fig;
    Axes&  host = fig.subplot(1, 1, 1);
    host.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}).label("a");
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    std::string why;

    Axes& twin = host.twinx();
    twin.set_node_id(424242);
    ipc::SeriesOp op;
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
    ASSERT_TRUE(ipc::apply_ops(d->doc, &d->samples, std::vector<ipc::SeriesOp>{op}, &why)) << why;
    auto added = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(added);
    EXPECT_EQ(added->doc, d->doc);

    host.remove_twin();
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
    ASSERT_TRUE(ipc::apply_ops(d->doc, &d->samples, std::vector<ipc::SeriesOp>{op}, &why)) << why;
    auto removed = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->doc, d->doc);
    EXPECT_EQ(d->samples.size(), 1u);
}

// The Layout refusals: nothing changes, with a reason.
TEST(FigureOps, LayoutRefusals)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<uint8_t> doc_before = d->doc;
    Axes&                      ax         = *fig.axes()[0];
    ASSERT_NE(ax.node_id(), 0u);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);

    const auto host_entry = [](uint64_t id, int cell)
    {
        auto e     = std::make_unique<doc::fb::AxesEntryT>();
        e->id      = id;
        e->cell    = cell;
        e->twin_of = -1;
        e->axes.Set(doc::fb::AxesStateT{});
        return e;
    };
    auto refused = [&](const doc::fb::FigureDocT& layout)
    {
        ipc::FigureDocument copy = *d;
        ipc::SeriesOp       op;
        op.kind  = ipc::SeriesOp::Kind::Layout;
        op.entry = doc::encode(layout);
        const std::vector<ipc::SeriesOp> ops{op};
        std::string                      why;
        EXPECT_FALSE(ipc::apply_ops(copy, ops, &why));
        EXPECT_FALSE(why.empty());
        EXPECT_EQ(copy.doc, doc_before);
        EXPECT_EQ(copy.samples.size(), 3u);
    };

    // A removed axes that still has a series: an empty layout removes it.
    doc::fb::FigureDocT empty;
    empty.grid_rows = 1;
    empty.grid_cols = 1;
    refused(empty);

    // A new axes whose ID a series has.
    doc::fb::FigureDocT taken;
    taken.grid_rows = 1;
    taken.grid_cols = 1;
    taken.axes.push_back(host_entry(a_id, 0));
    refused(taken);

    // Two hosts in one cell.
    doc::fb::FigureDocT double_cell;
    double_cell.grid_rows = 1;
    double_cell.grid_cols = 2;
    double_cell.axes.push_back(host_entry(ax.node_id(), 0));
    double_cell.axes.push_back(host_entry(999001, 0));
    refused(double_cell);

    // A twin whose twin_of names a twin.
    doc::fb::FigureDocT bad_twin;
    bad_twin.grid_rows = 1;
    bad_twin.grid_cols = 1;
    bad_twin.axes.push_back(host_entry(999001, 0));
    auto self     = std::make_unique<doc::fb::AxesEntryT>();
    self->id      = 999002;
    self->cell    = -1;
    self->twin_of = 1;
    bad_twin.axes.push_back(std::move(self));
    refused(bad_twin);

    // A grid of 0.
    doc::fb::FigureDocT no_grid;
    no_grid.grid_rows = 0;
    no_grid.grid_cols = 1;
    refused(no_grid);

    // Two 3D axes in one cell, and a twin of a 3D axes.
    const auto entry_3d = [](uint64_t id)
    {
        auto e     = std::make_unique<doc::fb::AxesEntryT>();
        e->id      = id;
        e->cell    = 0;
        e->twin_of = -1;
        e->axes.Set(doc::fb::Axes3DStateT{});
        return e;
    };
    doc::fb::FigureDocT two_3d;
    two_3d.grid_rows = 1;
    two_3d.grid_cols = 1;
    two_3d.axes.push_back(entry_3d(999003));
    two_3d.axes.push_back(entry_3d(999004));
    refused(two_3d);
    doc::fb::FigureDocT twin_3d;
    twin_3d.grid_rows = 1;
    twin_3d.grid_cols = 1;
    twin_3d.axes.push_back(entry_3d(999003));
    auto twin     = std::make_unique<doc::fb::AxesEntryT>();
    twin->id      = 999004;
    twin->cell    = -1;
    twin->twin_of = 0;
    twin->axes.Set(doc::fb::AxesStateT{});
    twin_3d.axes.push_back(std::move(twin));
    refused(twin_3d);
}

// The Layout op carries 3D axes too: one added beside a 2D axes, one that
// takes a 2D axes' cell, one moved to another cell and one taken out.
TEST(FigureOps, LayoutWith3DAxes)
{
    {   // added
        Figure fig;
        build(fig);
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        Axes3D& n = fig.subplot3d(2, 1, 2);
        n.set_node_id(12345);
        n.zlabel("z");
        n.camera().azimuth = 12.0f;
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        layout_on_built_figure(*d, op, nullptr);
    }
    {   // a 2D axes makes place for a 3D one in its cell
        Figure fig;
        fig.subplot(2, 1, 1).title("stays");
        fig.subplot(2, 1, 2).title("goes");
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        const uint64_t gone = fig.axes()[1]->node_id();
        fig.axes_mut()[1].reset();
        fig.subplot3d(2, 1, 2).set_node_id(12345);
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        ASSERT_EQ(dropped.size(), 1u);
        EXPECT_EQ(dropped[0]->node_id(), gone);
    }
    {   // and back: the 3D axes goes, a 2D one comes
        Figure fig;
        fig.subplot(2, 1, 1).title("stays");
        fig.subplot3d(2, 1, 2).title("goes");
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        const uint64_t gone = fig.all_axes()[1]->node_id();
        fig.all_axes_mut()[1].reset();
        fig.subplot(2, 1, 2).set_node_id(12345);
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        ASSERT_EQ(dropped.size(), 1u);
        EXPECT_EQ(dropped[0]->node_id(), gone);
    }
    {   // a 3D axes that stays moves to another cell
        Figure fig;
        fig.subplot(1, 2, 1);
        fig.subplot3d(1, 2, 2).title("moves");
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        auto a = std::move(fig.all_axes_mut()[1]);
        fig.all_axes_mut().clear();
        fig.set_grid(2, 2);
        fig.all_axes_mut().resize(4);
        fig.all_axes_mut()[3] = std::move(a);
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        EXPECT_TRUE(dropped.empty());
    }
}

// The Layout op applied to a Figure: a subplot below, a column added with the
// cells moved, a twin added and a twin removed.  The built figure takes the
// layout as the document form gives it; the removed twin comes out dropped.
TEST(FigureOps, LayoutAppliesToAFigure)
{
    {
        Figure fig;
        build(fig);
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        Axes& n = fig.subplot(2, 1, 2);
        n.set_node_id(12345);
        n.xlabel("x");
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        EXPECT_TRUE(dropped.empty());
    }
    {
        Figure fig;
        Axes&  a = fig.subplot(2, 1, 1);
        a.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}).label("a");
        Axes& b = fig.subplot(2, 1, 2);
        b.line(std::vector<float>{0.f, 1.f}, std::vector<float>{2.f, 3.f}).label("b");
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        ASSERT_EQ(d->samples.size(), 2u);

        std::vector<std::unique_ptr<Axes>> old = std::move(fig.axes_mut());
        fig.axes_mut().resize(4);
        for (size_t i = 0; i < old.size(); ++i)
            if (old[i])
                fig.axes_mut()[2 * i] = std::move(old[i]);
        fig.set_grid(2, 2);
        Axes& n = fig.subplot(2, 2, 0 * 2 + 1 + 1);
        n.set_node_id(54321);

        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        EXPECT_TRUE(dropped.empty());
    }
    {
        Figure fig;
        build(fig);
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        Axes& host = *fig.axes()[0];
        host.twinx().set_node_id(424242);
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        EXPECT_TRUE(dropped.empty());
    }
    {
        Figure fig;
        build(fig);
        Axes& host = *fig.axes()[0];
        host.twinx().set_node_id(424242);
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        host.remove_twin();
        ipc::SeriesOp op;
        ASSERT_TRUE(ipc::layout_op(fig, d->doc, op));
        std::vector<std::unique_ptr<AxesBase>> dropped;
        layout_on_built_figure(*d, op, &dropped);
        ASSERT_EQ(dropped.size(), 1u);
        EXPECT_EQ(dropped.at(0)->node_id(), 424242u);
    }
}

// A Layout removing an axes that still holds a series: Strict refuses the
// whole list with a reason, and the figure keeps its document and its axes.
TEST(FigureOps, LayoutStrictRefusesAndKeepsTheFigure)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    doc::fb::FigureDocT empty;
    empty.grid_rows = 1;
    empty.grid_cols = 1;
    ipc::SeriesOp op;
    op.kind  = ipc::SeriesOp::Kind::Layout;
    op.entry = doc::encode(empty);
    const std::vector<ipc::SeriesOp>       ops{op};
    std::string                            why;
    std::vector<std::unique_ptr<AxesBase>> dropped;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why, &dropped));
    EXPECT_FALSE(why.empty());
    EXPECT_TRUE(dropped.empty());
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, d->doc);
}

// [A Layout adding a new axes, a Create of a series into it] as one Strict
// list: the layout makes the axes first, the series lands in it, and the
// figure ends up with what the document form gives.
TEST(FigureOps, LayoutThenCreateIntoTheNewAxes)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);

    doc::fb::FigureDocT layout;
    layout.grid_rows  = 2;
    layout.grid_cols  = 1;
    auto existing     = std::make_unique<doc::fb::AxesEntryT>();
    existing->id      = axes_of(fig).node_id();
    existing->cell    = 0;
    existing->twin_of = -1;
    layout.axes.push_back(std::move(existing));
    auto fresh     = std::make_unique<doc::fb::AxesEntryT>();
    fresh->id      = 12345;
    fresh->cell    = 1;
    fresh->twin_of = -1;
    fresh->axes.Set(doc::fb::AxesStateT{});
    layout.axes.push_back(std::move(fresh));
    ipc::SeriesOp layout_step;
    layout_step.kind  = ipc::SeriesOp::Kind::Layout;
    layout_step.entry = doc::encode(layout);

    Figure other;
    Axes&  oax = other.subplot(1, 1, 1);
    oax.set_node_id(777000);   // create_op_for() needs the axes' ID; the op names 12345
    auto& ls = oax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    ls.label("n");
    ls.set_node_id(777001);
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(other, ls, create));
    create.axes  = 12345;
    create.index = 0;

    const std::vector<ipc::SeriesOp> ops{layout_step, create};
    ipc::FigureDocument              expected = *d;
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(expected, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, expected.doc);
    Axes& made = *fig.axes()[1];
    ASSERT_EQ(made.series().size(), 1u);
    EXPECT_EQ(made.node_id(), 12345u);
    EXPECT_EQ(made.series()[0]->node_id(), 777001u);
}

// The Remove inverse: a Create of the series with its entry, samples, axes and
// place, which gives the document and the samples back.
TEST(FigureOps, InvertRemoveOneSeries)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<ipc::SeriesOp> ops{remove_op(id_of(fig, "b"))};
    expect_invert_restores(*d, ops);
}

// The Create inverse: a Remove of the series, which drops its entry and its
// samples again.
TEST(FigureOps, InvertCreateSeries)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    Axes& ax = *fig.axes()[0];
    auto& ns = ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{5.f, 6.f});
    ns.label("n");
    ns.set_node_id(777001);
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(fig, ns, create));
    create.axes  = axes_of(fig).node_id();
    create.index = 3;   // after the three series build() made
    const std::vector<ipc::SeriesOp> ops{create};
    expect_invert_restores(*d, ops);
}

// The Move inverse: a Move back to the series' axes and place.
TEST(FigureOps, InvertMoveWithinAxes)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<ipc::SeriesOp> ops{move_op(id_of(fig, "c"), axes_of(fig).node_id(), 0)};
    expect_invert_restores(*d, ops);
}

// The Set inverse: a Set of the same node and props with the node's values
// before, for a label, a colour and an axes title at once.
TEST(FigureOps, InvertSetProps)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    axes_of(fig).series()[0]->label("a2");
    axes_of(fig).series()[0]->color(Color{0.25f, 0.5f, 0.75f});
    axes_of(fig).title("t");
    std::vector<ipc::SeriesOp> ops;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, ops));
    ASSERT_FALSE(ops.empty());
    expect_invert_restores(*d, ops);
}

// The Layout inverse both ways: a subplot added below comes back removed, and
// a removed empty subplot comes back with its state.
TEST(FigureOps, InvertLayoutAddsAndRemovesASubplot)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    Axes& ax = fig.subplot(2, 1, 2);
    ax.set_node_id(12345);
    ipc::SeriesOp add;
    ASSERT_TRUE(ipc::layout_op(fig, d->doc, add));
    expect_invert_restores(*d, std::vector<ipc::SeriesOp>{add});

    Figure two;
    Axes&  top = two.subplot(2, 1, 1);
    top.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}).label("a");
    two.subplot(2, 1, 2);
    auto d2 = ipc::capture_figure_document(two, 1);
    ASSERT_TRUE(d2);
    two.axes_mut()[1].reset();
    ipc::SeriesOp drop;
    ASSERT_TRUE(ipc::layout_op(two, d2->doc, drop));
    expect_invert_restores(*d2, std::vector<ipc::SeriesOp>{drop});
}

// A mixed list: Remove, Move and Set together, each inverse found on the
// document the ops before it left, undone in reverse order.
TEST(FigureOps, InvertMixedOps)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    axes_of(fig).title("t");
    std::vector<ipc::SeriesOp> sets;
    ASSERT_TRUE(ipc::property_ops(fig, d->doc, sets));
    ASSERT_EQ(sets.size(), 1u);
    const std::vector<ipc::SeriesOp> ops{
        remove_op(id_of(fig, "a")),
        move_op(id_of(fig, "b"), axes_of(fig).node_id(), 1),
        sets[0],
    };
    expect_invert_restores(*d, ops);
}

// An op that does not apply (a Remove of an unknown series) is refused, with
// the reason apply_ops() would give.
TEST(FigureOps, InvertRefusesAnOpThatDoesNotApply)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const std::vector<ipc::SeriesOp> ops{remove_op(999999)};
    std::vector<ipc::SeriesOp>       inv;
    std::string                      why;
    EXPECT_FALSE(ipc::invert_ops(*d, ops, inv, &why));
    EXPECT_EQ(why, "no series has ID 999999");
}

// A Points op rewrites points in place on both forms: the series keeps its
// object, node ID and point count, and the Figure captures to the document
// the ops left.
TEST(FigureOps, PointsOpRewritesInPlaceInBothForms)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);
    Series* const b_ptr = axes_of(fig).series()[1].get();
    ASSERT_NE(b_ptr, nullptr);

    // A one-point buffer of x = 1, y = 42, from a scratch series.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{1.f}, std::vector<float>{42.f});
    ipc::SeriesOp op;
    op.kind    = ipc::SeriesOp::Kind::Points;
    op.series  = b_id;
    op.index   = 1;
    op.samples = {doc::encode_points(*sax.series()[0], 0, 1)};
    const std::vector<ipc::SeriesOp> ops{op};

    ipc::FigureDocument doc_after = *d;
    std::string         why;
    ASSERT_TRUE(ipc::apply_ops(doc_after, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    // The live series is the same object, with its ID, point count and y[1].
    EXPECT_EQ(axes_of(fig).series()[1].get(), b_ptr);
    EXPECT_EQ(b_ptr->node_id(), b_id);
    const auto* line = dynamic_cast<const LineSeries*>(b_ptr);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->y_data()[1], 42.f);
    EXPECT_EQ(line->point_count(), 3u);

    // The Figure captures to the document the ops left.
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, doc_after.doc);
    EXPECT_EQ(samples_by_series(after->samples), samples_by_series(doc_after.samples));
}

// A Points op that names the points it overwrites is refused on both forms
// where the series has others; follow_points() gives it the index they have
// now, and leaves an op whose points are gone as it is.
TEST(FigureOps, PointsOpOnlyOverwritesThePointsItNames)
{
    Figure fig;
    build(fig);
    auto* line = dynamic_cast<LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->point_count(), 3u);
    ASSERT_TRUE(ipc::capture_figure_document(fig, 1));   // gives the nodes their IDs
    LineSeries now;
    now.set_x(std::vector<float>{line->x_data()[2]}).set_y(std::vector<float>{42.f});
    ipc::SeriesOp op;
    op.kind    = ipc::SeriesOp::Kind::Points;
    op.series  = id_of(fig, "b");
    op.index   = 2;
    op.samples = {doc::encode_points(now, 0, 1)};
    op.was     = doc::encode_points(*line, 2, 1);

    // The first point goes: the named one is at index 1.
    line->append(9.f, 9.f);
    ASSERT_EQ(line->trim_to_max_points(3), 1u);
    const std::vector<float> before(line->y_data().begin(), line->y_data().end());
    auto                     d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    std::string why;
    EXPECT_FALSE(ipc::apply_ops(*d, std::span(&op, 1), &why));
    EXPECT_FALSE(ipc::apply_ops(fig, std::span(&op, 1), ipc::OpsMode::Strict, &why));
    EXPECT_NE(why.find("are others now"), std::string::npos) << why;
    EXPECT_EQ(std::vector<float>(line->y_data().begin(), line->y_data().end()), before);

    ipc::SeriesOp gone = op;
    gone.was           = op.samples[0];
    ipc::follow_points(fig, std::span(&gone, 1));
    EXPECT_EQ(gone.index, 2u);

    ipc::follow_points(fig, std::span(&op, 1));
    EXPECT_EQ(op.index, 1u);
    EXPECT_TRUE(ipc::apply_ops(*d, std::span(&op, 1), &why)) << why;
    EXPECT_TRUE(ipc::apply_ops(fig, std::span(&op, 1), ipc::OpsMode::Strict, &why)) << why;
    EXPECT_EQ(line->y_data()[1], 42.f);
    EXPECT_EQ(line->y_data()[2], 9.f);
}

// A Points op that reaches past the last point is refused on both forms, and
// the live series is unchanged.
TEST(FigureOps, PointsOpPastTheEndIsRefused)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);
    const auto* line = dynamic_cast<const LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(line, nullptr);
    const std::vector<float> y_before(line->y_data().begin(), line->y_data().end());

    // A two-point buffer at index 2 reaches past the last point (3 points).
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{1.f, 2.f}, std::vector<float>{9.f, 9.f});
    ipc::SeriesOp op;
    op.kind    = ipc::SeriesOp::Kind::Points;
    op.series  = b_id;
    op.index   = 2;
    op.samples = {doc::encode_points(*sax.series()[0], 0, 2)};
    const std::vector<ipc::SeriesOp> ops{op};

    std::string         why;
    ipc::FigureDocument doc_after = *d;
    EXPECT_FALSE(ipc::apply_ops(doc_after, ops, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    const std::vector<float> y_after(line->y_data().begin(), line->y_data().end());
    EXPECT_EQ(y_after, y_before);
}

// A Samples op replaces the samples in place on both forms: the series keeps
// its object and ID, its point count becomes the op's, and the Figure
// captures to the document the ops left.
TEST(FigureOps, SamplesOpReplacesInPlace)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t c_id = id_of(fig, "c");
    ASSERT_NE(c_id, 0u);
    Series* const c_ptr = axes_of(fig).series()[2].get();
    ASSERT_NE(c_ptr, nullptr);

    // Five points on a scratch figure.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f},
             std::vector<float>{6.f, 7.f, 8.f, 9.f, 10.f});
    ipc::SeriesOp op;
    op.kind    = ipc::SeriesOp::Kind::Samples;
    op.series  = c_id;
    op.samples = doc::encode_samples(*sax.series()[0]);
    ASSERT_EQ(op.samples.size(), 1u);
    const std::vector<ipc::SeriesOp> ops{op};

    ipc::FigureDocument doc_after = *d;
    std::string         why;
    ASSERT_TRUE(ipc::apply_ops(doc_after, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    EXPECT_EQ(axes_of(fig).series()[2].get(), c_ptr);
    EXPECT_EQ(c_ptr->node_id(), c_id);
    const auto* line = dynamic_cast<const LineSeries*>(c_ptr);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 5u);
    EXPECT_EQ(line->y_data()[4], 10.f);

    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, doc_after.doc);
    EXPECT_EQ(samples_by_series(after->samples), samples_by_series(doc_after.samples));
}

// A Strict batch with a valid op before a Samples op whose buffers do not fit
// the series: the batch is refused as one, and nothing is applied.
TEST(FigureOps, StrictRefusesMismatchedSamplesOpWithoutApplyingTheBatch)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(a_id, 0u);
    ASSERT_NE(b_id, 0u);
    auto* a = dynamic_cast<LineSeries*>(axes_of(fig).series()[0].get());
    auto* b = dynamic_cast<LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    // A valid Points op rewriting a's first point.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{1.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = a_id;
    points_op.index   = 0;
    points_op.samples = {doc::encode_points(*sax.series()[0], 0, 1)};

    // A scatter buffer does not fit the line series b.
    Figure scatter_scratch;
    Axes&  sx = scatter_scratch.subplot(1, 1, 1);
    sx.scatter(std::vector<float>{0.f}, std::vector<float>{0.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = b_id;
    samples_op.samples = doc::encode_samples(*sx.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    const std::vector<ipc::SeriesOp> ops{points_op, samples_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(a->y_data()[0], 1.f);   // the Points op did not apply
    EXPECT_EQ(b->y_data()[0], 2.f);   // b is unchanged
}

// The mismatched Samples op alone is refused in Strict, leaving the series
// unchanged.
TEST(FigureOps, StrictRefusesMismatchedSamplesOpAlone)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);
    auto* b = dynamic_cast<LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(b, nullptr);

    Figure scatter_scratch;
    Axes&  sx = scatter_scratch.subplot(1, 1, 1);
    sx.scatter(std::vector<float>{0.f}, std::vector<float>{0.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = b_id;
    samples_op.samples = doc::encode_samples(*sx.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    const std::vector<ipc::SeriesOp> ops{samples_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(b->point_count(), 3u);
    EXPECT_EQ(b->y_data()[0], 2.f);
}

// A Strict batch with a valid Samples op on a line series and a second
// Samples op on the same series whose buffers are scatter: the second is
// checked against the series the figure has, so the batch is refused as one
// and the series keeps its points.
TEST(FigureOps, StrictRefusesMismatchedSamplesOpAfterASamplesOp)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);
    auto* b = dynamic_cast<LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(b, nullptr);

    // Five points on a scratch figure: the first Samples op grows b to them.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f},
             std::vector<float>{6.f, 7.f, 8.f, 9.f, 10.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = b_id;
    samples_op.samples = doc::encode_samples(*sax.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    // Scatter buffers do not fit the line series b.
    Figure scatter_scratch;
    Axes&  sx = scatter_scratch.subplot(1, 1, 1);
    sx.scatter(std::vector<float>{0.f}, std::vector<float>{0.f});
    ipc::SeriesOp scatter_op;
    scatter_op.kind    = ipc::SeriesOp::Kind::Samples;
    scatter_op.series  = b_id;
    scatter_op.samples = doc::encode_samples(*sx.series()[0]);
    ASSERT_EQ(scatter_op.samples.size(), 1u);

    const std::vector<ipc::SeriesOp> ops{samples_op, scatter_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(b->point_count(), 3u);
    EXPECT_EQ(b->y_data()[0], 2.f);
    EXPECT_EQ(b->y_data()[2], 4.f);
}

// The same two Samples ops on the same series, both fitting: they apply in
// order, and the series keeps the points of the second.
TEST(FigureOps, StrictAppliesTwoSamplesOpsOnTheSameSeries)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t c_id = id_of(fig, "c");
    ASSERT_NE(c_id, 0u);
    Series* const c_ptr = axes_of(fig).series()[2].get();
    ASSERT_NE(c_ptr, nullptr);

    // Five points on a scratch figure: the first Samples op grows c to them.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f},
             std::vector<float>{6.f, 7.f, 8.f, 9.f, 10.f});
    ipc::SeriesOp first_op;
    first_op.kind    = ipc::SeriesOp::Kind::Samples;
    first_op.series  = c_id;
    first_op.samples = doc::encode_samples(*sax.series()[0]);
    ASSERT_EQ(first_op.samples.size(), 1u);

    // Two points on another scratch figure: the second Samples op shrinks
    // c to them.
    Figure second_scratch;
    Axes&  sx = second_scratch.subplot(1, 1, 1);
    sx.line(std::vector<float>{0.f, 1.f}, std::vector<float>{8.f, 9.f});
    ipc::SeriesOp second_op;
    second_op.kind    = ipc::SeriesOp::Kind::Samples;
    second_op.series  = c_id;
    second_op.samples = doc::encode_samples(*sx.series()[0]);
    ASSERT_EQ(second_op.samples.size(), 1u);

    const std::vector<ipc::SeriesOp> ops{first_op, second_op};
    std::string                      why;
    ipc::FigureDocument              doc_after = *d;
    ASSERT_TRUE(ipc::apply_ops(doc_after, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    EXPECT_EQ(axes_of(fig).series()[2].get(), c_ptr);
    auto* line = dynamic_cast<LineSeries*>(c_ptr);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 2u);
    EXPECT_EQ(line->y_data()[1], 9.f);

    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, doc_after.doc);
    EXPECT_EQ(samples_by_series(after->samples), samples_by_series(doc_after.samples));
}

// A Strict batch that removes a series, makes one of another kind with the
// same ID and replaces its samples: the Samples op is checked against the
// series the batch makes, not against the removed line, so it applies.
TEST(FigureOps, StrictSamplesOpAfterARemoveAndCreateApplies)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);

    // The scatter the window made of "a", with its own node ID.
    Figure         other;
    Axes&          oax = other.subplot(1, 1, 1);
    ScatterSeries& sc  = oax.scatter(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f});
    sc.set_node_id(a_id);
    auto od = ipc::capture_figure_document(other, 1);
    ASSERT_TRUE(od);

    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(other, sc, create));
    create.axes  = axes_of(fig).node_id();
    create.index = 0;

    // Scatter buffers of three points for the new series: beyond the Create's
    // two, so the Samples op shows.
    Figure buffer_scratch;
    Axes&  bx = buffer_scratch.subplot(1, 1, 1);
    bx.scatter(std::vector<float>{0.f, 1.f, 2.f}, std::vector<float>{3.f, 4.f, 5.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = a_id;
    samples_op.samples = doc::encode_samples(*bx.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    const std::vector<ipc::SeriesOp> ops{remove_op(a_id), create, samples_op};
    std::string                      why;
    ipc::FigureDocument              doc_after = *d;
    ASSERT_TRUE(ipc::apply_ops(doc_after, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    const auto* now = dynamic_cast<const ScatterSeries*>(axes_of(fig).series()[0].get());
    ASSERT_TRUE(now);
    EXPECT_EQ(now->node_id(), a_id);
    EXPECT_EQ(now->point_count(), 3u);
}

// A Strict batch with a Samples op that shrinks a series and a Points op on
// it past the new last point: the Points op is checked against the samples
// the batch leaves, so the batch is refused as one and nothing is applied.
TEST(FigureOps, StrictRefusesPointsPastTheSamplesOfTheSameBatch)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);
    auto* a = dynamic_cast<LineSeries*>(axes_of(fig).series()[0].get());
    ASSERT_NE(a, nullptr);

    // One point on a scratch figure: the Samples op shrinks a to it, and the
    // Points op rewrites a point past its last.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{7.f}, std::vector<float>{8.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = a_id;
    samples_op.samples = doc::encode_samples(*sax.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = a_id;
    points_op.index   = 2;
    points_op.samples = {doc::encode_points(*sax.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{samples_op, points_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(a->point_count(), 3u);   // neither op applied
    EXPECT_EQ(a->y_data()[0], 1.f);
}

// A Strict batch that makes a series and a Points op past the new series'
// last point: the document checks the batch as one, so the Points op is
// refused before the Create leaves, and the figure keeps its series.
TEST(FigureOps, StrictRefusesPointsOnASeriesTheSameBatchMakes)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t new_id = 909090u;

    // A two-point line with its own node ID: the Create makes it in the figure.
    Figure      scratch;
    Axes&       sax = scratch.subplot(1, 1, 1);
    LineSeries& sc  = sax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{7.f, 8.f});
    sc.set_node_id(new_id);
    ASSERT_TRUE(ipc::capture_figure_document(scratch, 1));
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(scratch, sc, create));
    create.axes  = axes_of(fig).node_id();
    create.index = 3;

    // A Points op past the new series' last point (index 2 of two points).
    Figure point_scratch;
    Axes&  px = point_scratch.subplot(1, 1, 1);
    px.line(std::vector<float>{99.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = new_id;
    points_op.index   = 2;
    points_op.samples = {doc::encode_points(*px.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{create, points_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(axes_of(fig).series().size(), 3u);   // the Create did not leave
    bool made = false;
    for (const auto& s : axes_of(fig).series())
        made = made || (s && s->node_id() == new_id);
    EXPECT_FALSE(made);
}

// The same batch with the Points op inside the new series: it applies, the
// figure has the series, and its point 1 is the op's.
TEST(FigureOps, StrictAppliesPointsOnASeriesTheSameBatchMakes)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t new_id = 909090u;

    // A two-point line with its own node ID: the Create makes it in the figure.
    Figure      scratch;
    Axes&       sax = scratch.subplot(1, 1, 1);
    LineSeries& sc  = sax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{7.f, 8.f});
    sc.set_node_id(new_id);
    ASSERT_TRUE(ipc::capture_figure_document(scratch, 1));
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(scratch, sc, create));
    create.axes  = axes_of(fig).node_id();
    create.index = 3;

    // A Points op on the new series' second point (index 1 of two points).
    Figure point_scratch;
    Axes&  px = point_scratch.subplot(1, 1, 1);
    px.line(std::vector<float>{99.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = new_id;
    points_op.index   = 1;
    points_op.samples = {doc::encode_points(*px.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{create, points_op};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    LineSeries* made = nullptr;
    for (const auto& s : axes_of(fig).series())
        if (s && s->node_id() == new_id)
            made = dynamic_cast<LineSeries*>(s.get());
    ASSERT_NE(made, nullptr);
    EXPECT_EQ(made->point_count(), 2u);
    EXPECT_EQ(made->y_data()[0], 7.f);
    EXPECT_EQ(made->y_data()[1], 99.f);
}

// A Strict batch that removes a series, makes one of the same ID as a
// one-point line and a Points op past the new series' last point: the
// document checks the batch as one, so it is refused, and the series keeps
// its three points.
TEST(FigureOps, StrictRefusesPointsOnASeriesRemovedAndRemadeInOneBatch)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);
    auto* a = dynamic_cast<LineSeries*>(axes_of(fig).series()[0].get());
    ASSERT_NE(a, nullptr);

    // A one-point line with a's node ID: the Create remakes a with it.
    Figure      scratch;
    Axes&       sax = scratch.subplot(1, 1, 1);
    LineSeries& sc  = sax.line(std::vector<float>{0.f}, std::vector<float>{5.f});
    sc.set_node_id(a_id);
    ASSERT_TRUE(ipc::capture_figure_document(scratch, 1));
    ipc::SeriesOp create;
    ASSERT_TRUE(ipc::create_op_for(scratch, sc, create));
    create.axes  = axes_of(fig).node_id();
    create.index = 0;

    // A Points op past the new series' last point (index 2 of one point).
    Figure point_scratch;
    Axes&  px = point_scratch.subplot(1, 1, 1);
    px.line(std::vector<float>{99.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = a_id;
    points_op.index   = 2;
    points_op.samples = {doc::encode_points(*px.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{remove_op(a_id), create, points_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(a->point_count(), 3u);   // a is still the original line
    EXPECT_EQ(a->y_data()[0], 1.f);
    EXPECT_EQ(a->y_data()[2], 3.f);
}

// A Samples op of another kind than the series, alone on a document: it is
// refused, and the document and its samples are unchanged.
TEST(FigureOps, DocRefusesMismatchedSamplesOpAndKeepsDocAndSamples)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);

    // A scatter buffer does not fit the line series b.
    Figure scatter_scratch;
    Axes&  sx = scatter_scratch.subplot(1, 1, 1);
    sx.scatter(std::vector<float>{0.f}, std::vector<float>{0.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = b_id;
    samples_op.samples = doc::encode_samples(*sx.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    const auto                       before_doc     = d->doc;
    const auto                       before_samples = samples_by_series(d->samples);
    const std::vector<ipc::SeriesOp> ops{samples_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(d->doc, &d->samples, ops, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(d->doc, before_doc);
    EXPECT_EQ(samples_by_series(d->samples), before_samples);
}

// The same batch within the new samples: a Samples op that grows a series and
// a Points op inside it apply, on both forms.
TEST(FigureOps, StrictAppliesPointsWithinTheSamplesOfTheSameBatch)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t c_id = id_of(fig, "c");
    ASSERT_NE(c_id, 0u);
    Series* const c_ptr = axes_of(fig).series()[2].get();
    ASSERT_NE(c_ptr, nullptr);

    // Five points on a scratch figure: the Samples op grows c to them.
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f},
             std::vector<float>{6.f, 7.f, 8.f, 9.f, 10.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = c_id;
    samples_op.samples = doc::encode_samples(*sax.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    // A Points op on the fifth point (index 4, the new last).
    Figure point_scratch;
    Axes&  sx = point_scratch.subplot(1, 1, 1);
    sx.line(std::vector<float>{99.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = c_id;
    points_op.index   = 4;
    points_op.samples = {doc::encode_points(*sx.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{samples_op, points_op};
    std::string                      why;
    ipc::FigureDocument              doc_after = *d;
    ASSERT_TRUE(ipc::apply_ops(doc_after, ops, &why)) << why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;

    auto* line = dynamic_cast<LineSeries*>(c_ptr);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 5u);
    EXPECT_EQ(line->y_data()[4], 99.f);
    auto after = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->doc, doc_after.doc);
}

// A Strict batch with a Layout op adding a subplot and a Points op past the
// last point of an existing series: the check runs the document applier with
// the samples, so the Points op is refused, and the figure keeps its axes
// and its points.
TEST(FigureOps, StrictLayoutBatchRefusesPointsPastTheLastPoint)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);
    auto* a = dynamic_cast<LineSeries*>(axes_of(fig).series()[0].get());
    ASSERT_NE(a, nullptr);

    // A Points op past a's last point (index 3 of three points).
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{99.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = a_id;
    points_op.index   = 3;
    points_op.samples = {doc::encode_points(*sax.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{add_subplot_layout(fig), points_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(fig.axes().size(), 1u);   // the layout did not apply
    EXPECT_EQ(a->point_count(), 3u);    // the Points op did not apply
    EXPECT_EQ(a->y_data()[2], 3.f);
}

// A Strict batch with a Layout op adding a subplot and a Samples op whose
// buffers do not fit the series: the batch is refused as one, and the figure
// is unchanged.
TEST(FigureOps, StrictLayoutBatchRefusesMismatchedSamplesOp)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    ASSERT_NE(b_id, 0u);
    auto* b = dynamic_cast<LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(b, nullptr);

    // A scatter buffer does not fit the line series b.
    Figure scatter_scratch;
    Axes&  sx = scatter_scratch.subplot(1, 1, 1);
    sx.scatter(std::vector<float>{0.f}, std::vector<float>{0.f});
    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = b_id;
    samples_op.samples = doc::encode_samples(*sx.series()[0]);
    ASSERT_EQ(samples_op.samples.size(), 1u);

    const std::vector<ipc::SeriesOp> ops{add_subplot_layout(fig), samples_op};
    std::string                      why;
    EXPECT_FALSE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(fig.axes().size(), 1u);   // the layout did not apply
    EXPECT_EQ(b->point_count(), 3u);
    EXPECT_EQ(b->y_data()[0], 2.f);
}

// The same batch with a Points op inside the series: it applies, the figure
// has the new axes, and the series keeps its points but the rewritten one.
TEST(FigureOps, StrictLayoutBatchAppliesPointsInsideTheSeries)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t a_id = id_of(fig, "a");
    ASSERT_NE(a_id, 0u);
    auto* a = dynamic_cast<LineSeries*>(axes_of(fig).series()[0].get());
    ASSERT_NE(a, nullptr);

    // A Points op rewriting a's second point (index 1).
    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{99.f}, std::vector<float>{99.f});
    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = a_id;
    points_op.index   = 1;
    points_op.samples = {doc::encode_points(*sax.series()[0], 0, 1)};

    const std::vector<ipc::SeriesOp> ops{add_subplot_layout(fig), points_op};
    std::string                      why;
    ASSERT_TRUE(ipc::apply_ops(fig, ops, ipc::OpsMode::Strict, &why)) << why;
    EXPECT_EQ(fig.axes().size(), 2u);
    EXPECT_EQ(a->point_count(), 3u);
    EXPECT_EQ(a->y_data()[0], 1.f);
    EXPECT_EQ(a->y_data()[1], 99.f);
    EXPECT_EQ(a->y_data()[2], 3.f);
}

// The inverses of the two in-place ops: Points with the points overwritten,
// Samples with the samples before.  A document that keeps no samples refuses
// the Points inverse.
TEST(FigureOps, SamplesAndPointsInvert)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    const uint64_t c_id = id_of(fig, "c");
    ASSERT_NE(b_id, 0u);
    ASSERT_NE(c_id, 0u);

    Figure scratch;
    Axes&  sax = scratch.subplot(1, 1, 1);
    sax.line(std::vector<float>{1.f}, std::vector<float>{42.f});
    sax.line(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f},
             std::vector<float>{6.f, 7.f, 8.f, 9.f, 10.f});

    ipc::SeriesOp points_op;
    points_op.kind    = ipc::SeriesOp::Kind::Points;
    points_op.series  = b_id;
    points_op.index   = 1;
    points_op.samples = {doc::encode_points(*sax.series()[0], 0, 1)};
    expect_invert_restores(*d, std::vector<ipc::SeriesOp>{points_op});

    ipc::SeriesOp samples_op;
    samples_op.kind    = ipc::SeriesOp::Kind::Samples;
    samples_op.series  = c_id;
    samples_op.samples = doc::encode_samples(*sax.series()[1]);
    expect_invert_restores(*d, std::vector<ipc::SeriesOp>{samples_op});

    // A document that keeps no samples refuses the Points inverse.
    ipc::FigureDocument nd;
    nd.doc = d->doc;
    std::vector<ipc::SeriesOp> inv;
    std::string                why;
    EXPECT_FALSE(ipc::invert_ops(nd, std::vector<ipc::SeriesOp>{points_op}, inv, &why));
    EXPECT_FALSE(why.empty());
}

// structure_ops() reports an in-place data change as a Samples op (for the
// resampled series) and a Points op (for the rewritten points), never a
// Remove/Create pair; applied to the before document they give the figure's
// document.
TEST(FigureOps, StructureOpsGivesSamplesAndPointsNotRemoveCreate)
{
    Figure fig;
    build(fig);
    auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    const uint64_t b_id = id_of(fig, "b");
    const uint64_t c_id = id_of(fig, "c");
    ASSERT_NE(b_id, 0u);
    ASSERT_NE(c_id, 0u);

    // "c" takes five points in place; "b" gets its first point rewritten.
    auto* c = dynamic_cast<LineSeries*>(axes_of(fig).series()[2].get());
    ASSERT_NE(c, nullptr);
    c->set_x(std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f});
    c->set_y(std::vector<float>{6.f, 7.f, 8.f, 9.f, 10.f});
    auto* b = dynamic_cast<LineSeries*>(axes_of(fig).series()[1].get());
    ASSERT_NE(b, nullptr);
    ASSERT_TRUE(b->set_point_y(0, 99.f));

    std::vector<const Series*>   resampled{axes_of(fig).series()[2].get()};
    std::vector<ipc::PointsEdit> edits{{axes_of(fig).series()[1].get(), 0, 1}};
    ipc::StructureDiff           diff;
    diff.resampled = resampled;
    diff.points    = edits;
    std::vector<ipc::SeriesOp> ops;
    std::string                why;
    ASSERT_TRUE(ipc::structure_ops(fig, *d, ops, diff, &why)) << why;
    ASSERT_EQ(ops.size(), 2u);

    const ipc::SeriesOp* samples = nullptr;
    const ipc::SeriesOp* points  = nullptr;
    for (const auto& op : ops)
    {
        if (op.kind == ipc::SeriesOp::Kind::Samples)
        {
            EXPECT_EQ(op.series, c_id);
            samples = &op;
        }
        else if (op.kind == ipc::SeriesOp::Kind::Points)
        {
            EXPECT_EQ(op.series, b_id);
            EXPECT_EQ(op.index, 0u);
            points = &op;
        }
        else
        {
            FAIL() << "structure_ops() gave a Remove or Create for an in-place change";
        }
    }
    ASSERT_NE(samples, nullptr);
    ASSERT_NE(points, nullptr);

    // Applied to the before document they give the figure's document.
    ipc::FigureDocument after = *d;
    std::string         why2;
    ASSERT_TRUE(ipc::apply_ops(after, ops, &why2)) << why2;
    auto fresh = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(fresh);
    EXPECT_EQ(fresh->doc, after.doc);
    EXPECT_EQ(samples_by_series(fresh->samples), samples_by_series(after.samples));
}