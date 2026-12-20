// OpsTouches: what changes from elsewhere touched in a figure, and when; a
// step's fresh() drops what a note() after the step's stamp touched (a
// series' structure, the props of a Set, the layout) and keeps the rest, in
// order, with every other field as it was.

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "ipc/message.hpp"
#include "ipc/ops_touches.hpp"

using namespace spectra::ipc;

namespace
{

SeriesOp remove_op(uint64_t series)
{
    SeriesOp op;
    op.kind   = SeriesOp::Kind::Remove;
    op.series = series;
    return op;
}

SeriesOp create_op(uint64_t series)
{
    SeriesOp op;
    op.kind   = SeriesOp::Kind::Create;
    op.series = series;
    return op;
}

SeriesOp move_op(uint64_t series)
{
    SeriesOp op;
    op.kind   = SeriesOp::Kind::Move;
    op.series = series;
    return op;
}

SeriesOp set_op(PropertyNode          node,
                uint64_t              series,
                uint64_t              axes,
                std::vector<uint16_t> props,
                uint32_t              annotation = 0)
{
    SeriesOp op;
    op.kind       = SeriesOp::Kind::Set;
    op.node       = static_cast<uint8_t>(node);
    op.series     = series;
    op.axes       = axes;
    op.annotation = annotation;
    op.props      = std::move(props);
    return op;
}

SeriesOp layout_op()
{
    SeriesOp op;
    op.kind = SeriesOp::Kind::Layout;
    return op;
}

}   // namespace

TEST(OpsTouches, NothingNotedKeepsOps)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> ops   = {remove_op(7),
                                         set_op(PropertyNode::Series, 5, 0, {1}),
                                         layout_op()};
    EXPECT_EQ(t.fresh(5, since, ops), ops);
}

TEST(OpsTouches, NoteAfterTheStampDropsTheSeriesItTouched)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> noted = {remove_op(7)};
    t.note(5, noted);
    const std::vector<SeriesOp> ops   = {create_op(7),
                                         move_op(7),
                                         remove_op(7),
                                         create_op(8),
                                         move_op(8)};
    const auto                  fresh = t.fresh(5, since, ops);
    ASSERT_EQ(fresh.size(), 2u);
    EXPECT_EQ(fresh[0], create_op(8));
    EXPECT_EQ(fresh[1], move_op(8));
}

TEST(OpsTouches, NoteBeforeTheStepStampDropsNothing)
{
    OpsTouches                  t;
    const std::vector<SeriesOp> noted = {remove_op(7), set_op(PropertyNode::Series, 7, 0, {1})};
    t.note(5, noted);
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> ops   = {remove_op(7),
                                         create_op(7),
                                         set_op(PropertyNode::Series, 7, 0, {1})};
    EXPECT_EQ(t.fresh(5, since, ops), ops);
}

TEST(OpsTouches, SetKeepsOnlyThePropsNotTouched)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> noted = {set_op(PropertyNode::Series, 5, 0, {1, 2})};
    t.note(5, noted);
    const std::vector<SeriesOp> step = {
        set_op(PropertyNode::Series, 5, 0, {2, 3}),       // keeps {3}
        set_op(PropertyNode::Series, 5, 0, {1}),          // dropped: no prop left
        set_op(PropertyNode::Series, 6, 0, {1, 2}),       // other series: stays
        set_op(PropertyNode::SeriesKind, 5, 0, {1, 2}),   // other node: stays
    };
    const auto fresh = t.fresh(5, since, step);
    ASSERT_EQ(fresh.size(), 3u);
    EXPECT_EQ(fresh[0], set_op(PropertyNode::Series, 5, 0, {3}));
    EXPECT_EQ(fresh[1], step[2]);
    EXPECT_EQ(fresh[2], step[3]);
}

TEST(OpsTouches, AnnotationTargetsTheAnnotation)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> noted = {set_op(PropertyNode::Annotation, 0, 3, {1}, 0)};
    t.note(5, noted);
    const std::vector<SeriesOp> step = {
        set_op(PropertyNode::Annotation, 0, 3, {1}, 1),   // annotation 1: untouched
        set_op(PropertyNode::Annotation, 0, 3, {1}, 0),   // annotation 0: dropped
        set_op(PropertyNode::Axes, 0, 3, {1}),            // Axes node: other target
    };
    const auto fresh = t.fresh(5, since, step);
    ASSERT_EQ(fresh.size(), 2u);
    EXPECT_EQ(fresh[0], step[0]);
    EXPECT_EQ(fresh[1], step[2]);
}

TEST(OpsTouches, FigureNodeIgnoresTheSeriesAndAxesFields)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> noted = {set_op(PropertyNode::Figure, 9, 8, {1})};
    t.note(5, noted);
    const std::vector<SeriesOp> step  = {set_op(PropertyNode::Figure, 7, 6, {1}),
                                         set_op(PropertyNode::Figure, 7, 6, {2})};
    const auto                  fresh = t.fresh(5, since, step);
    ASSERT_EQ(fresh.size(), 1u);
    EXPECT_EQ(fresh[0], step[1]);
}

TEST(OpsTouches, LayoutNoteDropsTheLayoutKeepsTheSets)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> noted = {layout_op()};
    t.note(5, noted);
    const std::vector<SeriesOp> step  = {layout_op(), set_op(PropertyNode::Axes, 0, 3, {1})};
    const auto                  fresh = t.fresh(5, since, step);
    ASSERT_EQ(fresh.size(), 1u);
    EXPECT_EQ(fresh[0], step[1]);
}

TEST(OpsTouches, NotesOnAnotherFigureNeverDrop)
{
    OpsTouches                  t;
    const std::vector<SeriesOp> noted = {remove_op(7), layout_op()};
    t.note(1, noted);
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> ops   = {remove_op(7), create_op(7), layout_op()};
    EXPECT_EQ(t.fresh(2, since, ops), ops);
}

TEST(OpsTouches, ForgetClearsOneFigureOnly)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> noted = {remove_op(7), layout_op()};
    t.note(1, noted);
    t.note(2, noted);
    t.forget(1);
    const std::vector<SeriesOp> ops = {remove_op(7), layout_op()};
    EXPECT_EQ(t.fresh(1, since, ops), ops);
    EXPECT_TRUE(t.fresh(2, since, ops).empty());
}

TEST(OpsTouches, KeepsTheOrder)
{
    OpsTouches                  t;
    const uint64_t              since = t.stamp();
    const std::vector<SeriesOp> ops   = {remove_op(1),
                                         set_op(PropertyNode::Axes, 0, 3, {1}),
                                         move_op(2),
                                         layout_op()};
    EXPECT_EQ(t.fresh(5, since, ops), ops);
}