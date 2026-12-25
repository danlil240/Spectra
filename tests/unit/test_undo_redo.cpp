#include <gtest/gtest.h>
#include <string>

#include "ui/commands/undo_manager.hpp"

using namespace spectra;

// ─── Initial state ───────────────────────────────────────────────────────────

TEST(UndoManager, InitiallyEmpty)
{
    UndoManager mgr;
    EXPECT_FALSE(mgr.can_undo());
    EXPECT_FALSE(mgr.can_redo());
    EXPECT_EQ(mgr.undo_count(), 0u);
    EXPECT_EQ(mgr.redo_count(), 0u);
}

// ─── Push / Undo / Redo ──────────────────────────────────────────────────────

TEST(UndoManager, PushMakesUndoAvailable)
{
    UndoManager mgr;
    mgr.push({"Test", []() {}, []() {}});
    EXPECT_TRUE(mgr.can_undo());
    EXPECT_EQ(mgr.undo_count(), 1u);
}

TEST(UndoManager, UndoCallsUndoFn)
{
    UndoManager mgr;
    int         value = 10;
    mgr.push({"Set to 10", [&]() { value = 0; }, [&]() { value = 10; }});

    EXPECT_TRUE(mgr.undo());
    EXPECT_EQ(value, 0);
}

TEST(UndoManager, RedoCallsRedoFn)
{
    UndoManager mgr;
    int         value = 10;
    mgr.push({"Set to 10", [&]() { value = 0; }, [&]() { value = 10; }});

    mgr.undo();
    EXPECT_EQ(value, 0);

    EXPECT_TRUE(mgr.redo());
    EXPECT_EQ(value, 10);
}

TEST(UndoManager, UndoEmptyReturnsFalse)
{
    UndoManager mgr;
    EXPECT_FALSE(mgr.undo());
}

TEST(UndoManager, RedoEmptyReturnsFalse)
{
    UndoManager mgr;
    EXPECT_FALSE(mgr.redo());
}

TEST(UndoManager, UndoMakesRedoAvailable)
{
    UndoManager mgr;
    mgr.push({"Test", []() {}, []() {}});
    EXPECT_FALSE(mgr.can_redo());

    mgr.undo();
    EXPECT_TRUE(mgr.can_redo());
}

TEST(UndoManager, NewPushClearsRedoStack)
{
    UndoManager mgr;
    int         value = 0;
    mgr.push({"A", [&]() { value = 0; }, [&]() { value = 1; }});
    mgr.push({"B", [&]() { value = 1; }, [&]() { value = 2; }});

    mgr.undo();   // Undo B
    EXPECT_TRUE(mgr.can_redo());

    mgr.push({"C", [&]() { value = 1; }, [&]() { value = 3; }});
    EXPECT_FALSE(mgr.can_redo());   // Redo stack cleared
}

// ─── Multiple undo/redo ──────────────────────────────────────────────────────

TEST(UndoManager, MultipleUndoRedo)
{
    UndoManager mgr;
    int         value = 0;

    mgr.push({"Set 1", [&]() { value = 0; }, [&]() { value = 1; }});
    value = 1;
    mgr.push({"Set 2", [&]() { value = 1; }, [&]() { value = 2; }});
    value = 2;
    mgr.push({"Set 3", [&]() { value = 2; }, [&]() { value = 3; }});
    value = 3;

    EXPECT_EQ(mgr.undo_count(), 3u);

    mgr.undo();   // value = 2
    EXPECT_EQ(value, 2);
    mgr.undo();   // value = 1
    EXPECT_EQ(value, 1);
    mgr.undo();   // value = 0
    EXPECT_EQ(value, 0);

    EXPECT_FALSE(mgr.can_undo());
    EXPECT_EQ(mgr.redo_count(), 3u);

    mgr.redo();   // value = 1
    EXPECT_EQ(value, 1);
    mgr.redo();   // value = 2
    EXPECT_EQ(value, 2);
    mgr.redo();   // value = 3
    EXPECT_EQ(value, 3);

    EXPECT_FALSE(mgr.can_redo());
}

// ─── Descriptions ────────────────────────────────────────────────────────────

TEST(UndoManager, UndoDescription)
{
    UndoManager mgr;
    mgr.push({"Change color", []() {}, []() {}});
    EXPECT_EQ(mgr.undo_description(), "Change color");
}

TEST(UndoManager, RedoDescription)
{
    UndoManager mgr;
    mgr.push({"Change color", []() {}, []() {}});
    mgr.undo();
    EXPECT_EQ(mgr.redo_description(), "Change color");
}

TEST(UndoManager, EmptyDescriptions)
{
    UndoManager mgr;
    EXPECT_EQ(mgr.undo_description(), "");
    EXPECT_EQ(mgr.redo_description(), "");
}

// ─── push_value convenience ──────────────────────────────────────────────────

TEST(UndoManager, PushValueUndoRedo)
{
    UndoManager mgr;
    float       line_width = 2.0f;

    mgr.push_value<float>("Change line width",
                          2.0f,
                          4.0f,
                          [&line_width](const float& v) { line_width = v; });
    line_width = 4.0f;

    mgr.undo();
    EXPECT_FLOAT_EQ(line_width, 2.0f);

    mgr.redo();
    EXPECT_FLOAT_EQ(line_width, 4.0f);
}

TEST(UndoManager, PushValueString)
{
    UndoManager mgr;
    std::string label = "new label";

    mgr.push_value<std::string>("Change label",
                                "old label",
                                "new label",
                                [&label](const std::string& v) { label = v; });

    mgr.undo();
    EXPECT_EQ(label, "old label");

    mgr.redo();
    EXPECT_EQ(label, "new label");
}

// ─── Stack size limit ────────────────────────────────────────────────────────

TEST(UndoManager, StackSizeLimit)
{
    UndoManager mgr;

    for (size_t i = 0; i < UndoManager::MAX_STACK_SIZE + 20; ++i)
    {
        mgr.push({"Action " + std::to_string(i), []() {}, []() {}});
    }

    EXPECT_EQ(mgr.undo_count(), UndoManager::MAX_STACK_SIZE);
}

// ─── Clear ───────────────────────────────────────────────────────────────────

TEST(UndoManager, ClearRemovesAll)
{
    UndoManager mgr;
    mgr.push({"A", []() {}, []() {}});
    mgr.push({"B", []() {}, []() {}});
    mgr.undo();

    EXPECT_TRUE(mgr.can_undo());
    EXPECT_TRUE(mgr.can_redo());

    mgr.clear();
    EXPECT_FALSE(mgr.can_undo());
    EXPECT_FALSE(mgr.can_redo());
    EXPECT_EQ(mgr.undo_count(), 0u);
    EXPECT_EQ(mgr.redo_count(), 0u);
}

// ─── Grouping ────────────────────────────────────────────────────────────────

TEST(UndoManager, GroupCombinesActions)
{
    UndoManager mgr;
    int         a = 0, b = 0;

    mgr.begin_group("Multi-change");
    mgr.push({"Set A", [&]() { a = 0; }, [&]() { a = 1; }});
    mgr.push({"Set B", [&]() { b = 0; }, [&]() { b = 1; }});
    mgr.end_group();

    a = 1;
    b = 1;

    EXPECT_EQ(mgr.undo_count(), 1u);   // Single grouped action

    mgr.undo();
    EXPECT_EQ(a, 0);
    EXPECT_EQ(b, 0);

    mgr.redo();
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
}

TEST(UndoManager, GroupUndoReverseOrder)
{
    UndoManager      mgr;
    std::vector<int> order;

    mgr.begin_group("Ordered");
    mgr.push({"1", [&]() { order.push_back(1); }, [&]() {}});
    mgr.push({"2", [&]() { order.push_back(2); }, [&]() {}});
    mgr.push({"3", [&]() { order.push_back(3); }, [&]() {}});
    mgr.end_group();

    mgr.undo();

    // Undo should execute in reverse order
    ASSERT_EQ(order.size(), 3u);
    EXPECT_EQ(order[0], 3);
    EXPECT_EQ(order[1], 2);
    EXPECT_EQ(order[2], 1);
}

TEST(UndoManager, EmptyGroupIsNoOp)
{
    UndoManager mgr;
    mgr.begin_group("Empty");
    mgr.end_group();
    EXPECT_EQ(mgr.undo_count(), 0u);
}

TEST(UndoManager, InGroupQuery)
{
    UndoManager mgr;
    EXPECT_FALSE(mgr.in_group());

    mgr.begin_group("Test");
    EXPECT_TRUE(mgr.in_group());

    mgr.end_group();
    EXPECT_FALSE(mgr.in_group());
}

TEST(UndoManager, GroupDescription)
{
    UndoManager mgr;
    mgr.begin_group("Batch Edit");
    mgr.push({"A", []() {}, []() {}});
    mgr.push({"B", []() {}, []() {}});
    mgr.end_group();

    EXPECT_EQ(mgr.undo_description(), "Batch Edit");
}

TEST(UndoManager, NestedGroupsPreserveOuterActions)
{
    UndoManager mgr;
    int         a = 0, b = 0, c = 0;
    mgr.begin_group("Outer");
    mgr.push({"A", [&]() { a = 1; }, [&]() { a = 2; }});
    mgr.begin_group("Inner");
    mgr.push({"B", [&]() { b = 1; }, [&]() { b = 2; }});
    mgr.end_group();
    EXPECT_TRUE(mgr.in_group());
    mgr.push({"C", [&]() { c = 1; }, [&]() { c = 2; }});
    mgr.end_group();

    EXPECT_FALSE(mgr.in_group());
    EXPECT_EQ(mgr.undo_count(), 1u);
    EXPECT_EQ(mgr.undo_description(), "Outer");
    EXPECT_TRUE(mgr.undo());
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
    EXPECT_EQ(c, 1);
    EXPECT_TRUE(mgr.redo());
    EXPECT_EQ(a, 2);
    EXPECT_EQ(b, 2);
    EXPECT_EQ(c, 2);
}

// ─── Null function safety ────────────────────────────────────────────────────

TEST(UndoManager, NullUndoFnSafe)
{
    UndoManager mgr;
    mgr.push({"Test", nullptr, []() {}});
    EXPECT_TRUE(mgr.undo());   // Should not crash
}

TEST(UndoManager, NullRedoFnSafe)
{
    UndoManager mgr;
    mgr.push({"Test", []() {}, nullptr});
    mgr.undo();
    EXPECT_TRUE(mgr.redo());   // Should not crash
}

// ─── Owner removal (plugin unload) ──────────────────────────────────────────

namespace
{

// Stand-ins for two plugin module tokens.
char kPluginA = 'a';
char kPluginB = 'b';

// Pushes an action owned by `owner` whose callbacks count into `calls`.
void push_owned(UndoManager& mgr, const void* owner, int& calls)
{
    UndoAction a;
    a.description = "owned";
    a.owner       = owner;
    a.undo_fn     = [&calls]() { ++calls; };
    a.redo_fn     = [&calls]() { ++calls; };
    mgr.push(std::move(a));
}

// Builds a group holding one action of A and then one of B (+ a host action).
void push_mixed_group(UndoManager& mgr, int& a_calls, int& b_calls, int& host_calls)
{
    mgr.begin_group("Mixed");
    push_owned(mgr, &kPluginA, a_calls);
    mgr.push({"host", [&host_calls]() { ++host_calls; }, [&host_calls]() { ++host_calls; }});
    push_owned(mgr, &kPluginB, b_calls);
    mgr.end_group();
}

}   // namespace

TEST(UndoManagerOwners, MixedGroupDroppedWhenEitherOwnerRemoved)
{
    for (const void* removed :
         {static_cast<const void*>(&kPluginA), static_cast<const void*>(&kPluginB)})
    {
        UndoManager mgr;
        int         a = 0, b = 0, host = 0;
        push_mixed_group(mgr, a, b, host);
        ASSERT_EQ(mgr.undo_count(), 1u);

        EXPECT_EQ(mgr.remove_owned(removed), 1u);
        EXPECT_EQ(mgr.undo_count(), 0u);
        EXPECT_FALSE(mgr.undo());
        EXPECT_FALSE(mgr.redo());
        EXPECT_EQ(a + b + host, 0);   // no callback of the group was entered
    }
}

TEST(UndoManagerOwners, MixedGroupOnRedoStackDroppedForSecondOwner)
{
    UndoManager mgr;
    int         a = 0, b = 0, host = 0;
    push_mixed_group(mgr, a, b, host);
    ASSERT_TRUE(mgr.undo());
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
    ASSERT_EQ(mgr.redo_count(), 1u);

    EXPECT_EQ(mgr.remove_owned(&kPluginB), 1u);
    EXPECT_EQ(mgr.redo_count(), 0u);
    EXPECT_FALSE(mgr.redo());
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
}

TEST(UndoManagerOwners, GroupOwnedByAllChildOwners)
{
    UndoManager mgr;
    int         a = 0, b = 0, host = 0;
    push_mixed_group(mgr, a, b, host);
    // Unrelated owners (and the host's nullptr) remove nothing.
    static char other = 'o';
    EXPECT_EQ(mgr.remove_owned(&other), 0u);
    EXPECT_EQ(mgr.remove_owned(nullptr), 0u);
    EXPECT_EQ(mgr.undo_count(), 1u);
}

TEST(UndoManagerOwners, NestedCombinedActionKeepsEveryOwner)
{
    // A combined group carried inside another group (e.g. a recorded macro of
    // grouped edits) must still be dropped for any inner owner.
    int        b = 0;
    UndoAction nested;
    nested.description = "nested";
    nested.owner       = &kPluginA;
    nested.owners      = {&kPluginB};
    nested.undo_fn     = [&b]() { ++b; };

    UndoManager mgr;
    mgr.begin_group("Outer");
    mgr.push({"host", []() {}, []() {}});
    mgr.push(std::move(nested));
    mgr.end_group();
    ASSERT_EQ(mgr.undo_count(), 1u);
    EXPECT_EQ(mgr.remove_owned(&kPluginB), 1u);
    EXPECT_FALSE(mgr.undo());
    EXPECT_EQ(b, 0);
}

TEST(UndoManagerOwners, HostActionsSurviveOwnerRemoval)
{
    UndoManager mgr;
    int         a = 0, host = 0;
    mgr.push({"host", [&host]() { ++host; }, nullptr});
    push_owned(mgr, &kPluginA, a);
    mgr.begin_group("Host group");
    mgr.push({"h1", [&host]() { ++host; }, nullptr});
    mgr.end_group();

    EXPECT_EQ(mgr.remove_owned(&kPluginA), 1u);
    EXPECT_EQ(mgr.undo_count(), 2u);
    EXPECT_TRUE(mgr.undo());
    EXPECT_TRUE(mgr.undo());
    EXPECT_EQ(host, 2);
    EXPECT_EQ(a, 0);
}

TEST(UndoManagerOwners, PendingGroupActionsRemoved)
{
    UndoManager mgr;
    int         a = 0, b = 0;
    mgr.begin_group("Pending");
    push_owned(mgr, &kPluginA, a);
    push_owned(mgr, &kPluginB, b);
    EXPECT_EQ(mgr.remove_owned(&kPluginB), 1u);
    mgr.end_group();
    ASSERT_TRUE(mgr.undo());
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 0);
}

// ─── Push hook ───────────────────────────────────────────────────────────────

TEST(UndoManager, PushHookSeesEveryPushButNotDuringUndo)
{
    UndoManager mgr;
    int         count = 0;
    mgr.set_push_hook([&count](UndoAction&) { ++count; });

    mgr.push({"first", []() {}, []() {}});
    EXPECT_EQ(count, 1);

    bool inner = false;
    mgr.push({"second",
              [&mgr, &inner]()
              {
                  inner = true;
                  mgr.push({"inner", []() {}, []() {}});
              },
              []() {}});
    EXPECT_EQ(count, 2);

    ASSERT_TRUE(mgr.undo());
    EXPECT_TRUE(inner);
    EXPECT_EQ(count, 2) << "the hook does not run while a callback runs";
    EXPECT_TRUE(mgr.can_undo()) << "the inner push was stored";
}

TEST(UndoManager, PushHookCanReplaceTheCallbacks)
{
    UndoManager mgr;
    bool        swapped = false;
    mgr.set_push_hook([&swapped](UndoAction& a) { a.undo_fn = [&swapped]() { swapped = true; }; });
    bool original = false;
    mgr.push({"swapped", [&original]() { original = true; }, [&original]() { original = true; }});
    ASSERT_TRUE(mgr.undo());
    EXPECT_TRUE(swapped);
    EXPECT_FALSE(original);
}

// ─── by_ops and remove_if ────────────────────────────────────────────────────

TEST(UndoManager, GroupIsByOpsWhenAllActionsAre)
{
    UndoManager mgr;
    mgr.begin_group("ops group");
    UndoAction a;
    a.description = "a";
    a.by_ops      = true;
    mgr.push(std::move(a));
    UndoAction b;
    b.description = "b";
    b.by_ops      = true;
    mgr.push(std::move(b));
    mgr.end_group();
    ASSERT_EQ(mgr.undo_count(), 1u);
    EXPECT_TRUE(mgr.undo());
    EXPECT_TRUE(mgr.redo());
    EXPECT_EQ(mgr.remove_if([](const UndoAction& a) { return !a.by_ops; }), 0u)
        << "the combined action is by_ops";

    mgr.clear();
    mgr.begin_group("plain group");
    UndoAction c;
    c.description = "c";
    c.by_ops      = false;
    mgr.push(std::move(c));
    mgr.end_group();
    EXPECT_EQ(mgr.remove_if([](const UndoAction& a) { return !a.by_ops; }), 1u);
}

TEST(UndoManager, RemoveIfDropsFromBothStacks)
{
    UndoManager mgr;
    for (int i = 0; i < 3; ++i)
        mgr.push({"edit " + std::to_string(i), []() {}, []() {}});
    ASSERT_TRUE(mgr.undo());
    ASSERT_EQ(mgr.undo_count(), 2u);
    ASSERT_EQ(mgr.redo_count(), 1u);
    EXPECT_EQ(mgr.remove_if([](const UndoAction&) { return true; }), 3u);
    EXPECT_FALSE(mgr.can_undo());
    EXPECT_FALSE(mgr.can_redo());
}

// ─── The figure an action opened ─────────────────────────────────────────────

// While it is undone, closing the figure must not take the way back; once it is
// redone, it goes with its figure again.
TEST(UndoManager, AnActionThatOpenedAFigureNamesItOnlyWhileItIsOpen)
{
    UndoManager mgr;
    UndoAction  opened  = about_figure(7, {"New figure", [] {}, [] {}});
    opened.opens_figure = true;
    const auto about_it = [](const UndoAction& a) { return a.only_about(7); };
    mgr.push(std::move(opened));

    ASSERT_TRUE(mgr.undo());
    mgr.remove_if(about_it);
    ASSERT_TRUE(mgr.can_redo());
    ASSERT_TRUE(mgr.redo());
    mgr.remove_if(about_it);
    EXPECT_FALSE(mgr.can_undo());
}
