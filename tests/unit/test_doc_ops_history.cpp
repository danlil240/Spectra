// Undo history for the phase 2a prototype (src/doc/ops/history.hpp): the steps
// record() stores, how note_other() makes take_undo() / take_redo() skip series
// someone else touched, and forget(), max_steps and clear() on both stacks.
// History is tested alone, with hand-made Transactions; no document is needed.

#include <gtest/gtest.h>
#include <cstdint>
#include <string>
#include <vector>

#include "doc/ops/history.hpp"

using namespace spectra::doc::ops;

namespace
{

// A transaction from client 1, number @p id, made by a person.
Transaction step(uint64_t id, std::vector<Op> ops, std::string label = "step")
{
    return Transaction{1, id, 0, Origin::User, std::move(label), std::move(ops)};
}

// A MoveSeries change of @p s, as note_other() takes them.
Change touched(NodeId s)
{
    Change c;
    c.kind   = OpKind::MoveSeries;
    c.series = s;
    return c;
}

}   // namespace

TEST(DocOpsHistory, UndoGivesTheRecordedInverse)
{
    History h;
    h.record(step(1, {create_series(101, 7, 0, {})}), step(1, {remove_series(101)}, "Add"));
    EXPECT_TRUE(h.can_undo());
    EXPECT_EQ(h.undo_label(), "Add");

    const auto undo = h.take_undo();
    ASSERT_TRUE(undo.has_value());
    EXPECT_EQ(undo->ops, std::vector<Op>{remove_series(101)});
    EXPECT_EQ(undo->client, 0u);
    EXPECT_EQ(undo->id, 0u);
    EXPECT_EQ(undo->base_revision, 0u);
    EXPECT_EQ(undo->label, "Add");
    EXPECT_EQ(undo->origin, Origin::User);

    EXPECT_FALSE(h.can_undo());
    EXPECT_FALSE(h.take_undo().has_value());
}

TEST(DocOpsHistory, RecordClearsRedo)
{
    History h;
    h.record(step(1, {remove_series(101)}), step(1, {move_series(102, 7, 0)}, "Add"));
    h.take_undo();
    h.undone(10, step(10, {remove_series(101)}, "Ten"));
    EXPECT_TRUE(h.can_redo());

    h.record(step(2, {move_series(103, 7, 0)}), step(2, {remove_series(103)}, "Move"));
    EXPECT_FALSE(h.can_redo());
}

TEST(DocOpsHistory, UndoneAndRedoneMoveBetweenStacks)
{
    History           h;
    const Transaction X = step(10, {move_series(102, 7, 0)}, "X");
    const Transaction Y = step(11, {move_series(103, 7, 0)}, "Y");

    h.record(step(1, {remove_series(101)}), step(1, {remove_series(101)}, "A"));
    h.take_undo();
    h.undone(10, X);
    EXPECT_EQ(h.redo_size(), 1u);
    EXPECT_EQ(h.undo_size(), 0u);

    const auto redo = h.take_redo();
    ASSERT_TRUE(redo.has_value());
    EXPECT_EQ(redo->ops, X.ops);
    h.redone(11, Y);
    EXPECT_EQ(h.undo_size(), 1u);

    h.record(step(2, {remove_series(101)}), step(2, {remove_series(101)}, "B"));
    h.record(step(3, {remove_series(102)}), step(3, {remove_series(102)}, "C"));
    const auto undo_c = h.take_undo();
    ASSERT_TRUE(undo_c.has_value());
    EXPECT_EQ(undo_c->label, "C");
    h.undone(12, step(12, {remove_series(102)}, "C2"));
    const auto undo_b = h.take_undo();
    ASSERT_TRUE(undo_b.has_value());
    EXPECT_EQ(undo_b->label, "B");
    h.undone(13, step(13, {remove_series(101)}, "B2"));
    EXPECT_EQ(h.redo_size(), 2u);

    const auto redo2 = h.take_redo();
    ASSERT_TRUE(redo2.has_value());
    EXPECT_EQ(redo2->label, "B2");
    h.redone(14, step(14, {remove_series(101)}, "Z"));
    EXPECT_EQ(h.redo_size(), 1u);
}

TEST(DocOpsHistory, OtherChangeAfterStepSkipsItsSeries)
{
    History h;
    h.record(step(1, {create_series(101, 7, 0, {}), move_series(102, 4, 0)}, "Create and move"),
             step(1, {remove_series(101), move_series(102, 7, 0)}, "Restore"));
    h.note_other(std::vector<Change>{touched(101)});

    const auto undo = h.take_undo();
    ASSERT_TRUE(undo.has_value());
    EXPECT_EQ(undo->ops, std::vector<Op>{move_series(102, 7, 0)});
}

TEST(DocOpsHistory, OtherChangeBeforeStepDoesNotSkip)
{
    History h;
    h.note_other(std::vector<Change>{touched(101)});
    h.record(step(1, {remove_series(101)}), step(1, {move_series(101, 3, 1)}, "Restore"));

    const auto undo = h.take_undo();
    ASSERT_TRUE(undo.has_value());
    EXPECT_EQ(undo->ops, std::vector<Op>{move_series(101, 3, 1)});
}

TEST(DocOpsHistory, StepLeftEmptyIsDroppedAndTheOneBeforeIsTried)
{
    History h;
    h.record(step(1, {remove_series(101)}), step(1, {move_series(101, 3, 1)}, "One"));
    h.record(step(2, {remove_series(102)}), step(2, {move_series(102, 4, 1)}, "Two"));
    h.note_other(std::vector<Change>{touched(102)});

    const auto undo = h.take_undo();
    ASSERT_TRUE(undo.has_value());
    EXPECT_EQ(undo->label, "One");
    EXPECT_FALSE(h.can_undo());
}

TEST(DocOpsHistory, RedoAlsoSkipsSeriesChangedByOthers)
{
    History h;
    h.record(step(1, {remove_series(101)}), step(1, {move_series(101, 3, 1)}, "Restore"));
    h.take_undo();
    h.undone(10, step(10, {remove_series(101)}, "Ten"));
    h.note_other(std::vector<Change>{touched(101)});
    EXPECT_FALSE(h.take_redo().has_value());
}

TEST(DocOpsHistory, ForgetRemovesTheStepOnEitherStack)
{
    History h;
    h.record(step(1, {remove_series(101)}), step(1, {move_series(101, 3, 1)}, "One"));
    h.record(step(2, {remove_series(102)}), step(2, {move_series(102, 4, 1)}, "Two"));
    h.forget(1);
    EXPECT_EQ(h.undo_size(), 1u);
    const auto undo = h.take_undo();
    ASSERT_TRUE(undo.has_value());
    EXPECT_EQ(undo->ops, std::vector<Op>{move_series(102, 4, 1)});

    h.record(step(3, {remove_series(103)}), step(3, {move_series(103, 5, 1)}, "Three"));
    h.take_undo();
    h.undone(20, step(20, {remove_series(101)}, "Twenty"));
    h.forget(20);
    EXPECT_FALSE(h.can_redo());
}

TEST(DocOpsHistory, MaxStepsDropsTheOldest)
{
    History h(2);
    h.record(step(1, {remove_series(101)}), step(1, {move_series(101, 3, 1)}, "a"));
    h.record(step(2, {remove_series(102)}), step(2, {move_series(102, 4, 1)}, "b"));
    h.record(step(3, {remove_series(103)}), step(3, {move_series(103, 5, 1)}, "c"));
    EXPECT_EQ(h.undo_size(), 2u);

    const auto top = h.take_undo();
    ASSERT_TRUE(top.has_value());
    EXPECT_EQ(top->label, "c");
    const auto middle = h.take_undo();
    ASSERT_TRUE(middle.has_value());
    EXPECT_EQ(middle->label, "b");
    EXPECT_FALSE(h.take_undo().has_value());
}

TEST(DocOpsHistory, ClearEmptiesBothStacks)
{
    History h;
    h.record(step(1, {remove_series(101)}), step(1, {move_series(101, 3, 1)}, "One"));
    h.undone(10, step(10, {remove_series(101)}, "Ten"));
    EXPECT_TRUE(h.can_undo());
    EXPECT_TRUE(h.can_redo());

    h.clear();
    EXPECT_FALSE(h.can_undo());
    EXPECT_FALSE(h.can_redo());
    EXPECT_EQ(h.undo_size(), 0u);
    EXPECT_EQ(h.redo_size(), 0u);
    EXPECT_FALSE(h.take_undo().has_value());
    EXPECT_FALSE(h.take_redo().has_value());
}
