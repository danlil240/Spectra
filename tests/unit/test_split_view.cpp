#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

#include "ui/docking/split_view.hpp"

using namespace spectra;

// ─── SplitPane Construction ──────────────────────────────────────────────────

TEST(SplitPaneConstruction, DefaultIsLeaf)
{
    SplitPane pane(0);
    EXPECT_TRUE(pane.is_leaf());
    EXPECT_FALSE(pane.is_split());
    EXPECT_EQ(pane.figure_index(), 0u);
    EXPECT_EQ(pane.count_nodes(), 1u);
    EXPECT_EQ(pane.count_leaves(), 1u);
    EXPECT_EQ(pane.parent(), nullptr);
}

TEST(SplitPaneConstruction, UniqueIds)
{
    SplitPane a(0);
    SplitPane b(1);
    EXPECT_NE(a.id(), b.id());
}

TEST(SplitPaneConstruction, FigureIndexAssignment)
{
    SplitPane pane(42);
    EXPECT_EQ(pane.figure_index(), 42u);
    pane.set_figure_index(7);
    EXPECT_EQ(pane.figure_index(), 7u);
}

// ─── SplitPane Split ─────────────────────────────────────────────────────────

TEST(SplitPaneSplit, HorizontalSplit)
{
    SplitPane pane(0);
    auto*     second = pane.split(SplitDirection::Horizontal, 1, 0.5f);

    EXPECT_NE(second, nullptr);
    EXPECT_TRUE(pane.is_split());
    EXPECT_FALSE(pane.is_leaf());
    EXPECT_EQ(pane.count_nodes(), 3u);
    EXPECT_EQ(pane.count_leaves(), 2u);

    EXPECT_TRUE(pane.first()->is_leaf());
    EXPECT_TRUE(pane.second()->is_leaf());
    EXPECT_EQ(pane.first()->figure_index(), 0u);
    EXPECT_EQ(pane.second()->figure_index(), 1u);
    EXPECT_EQ(pane.split_direction(), SplitDirection::Horizontal);
    EXPECT_FLOAT_EQ(pane.split_ratio(), 0.5f);
}

TEST(SplitPaneSplit, VerticalSplit)
{
    SplitPane pane(0);
    auto*     second = pane.split(SplitDirection::Vertical, 1, 0.3f);

    EXPECT_NE(second, nullptr);
    EXPECT_EQ(pane.split_direction(), SplitDirection::Vertical);
    EXPECT_FLOAT_EQ(pane.split_ratio(), 0.3f);
}

TEST(SplitPaneSplit, CannotSplitTwice)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1);
    auto* result = pane.split(SplitDirection::Vertical, 2);
    EXPECT_EQ(result, nullptr);
}

TEST(SplitPaneSplit, RatioClampedToRange)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1, 0.01f);
    EXPECT_GE(pane.split_ratio(), SplitPane::MIN_RATIO);

    SplitPane pane2(0);
    pane2.split(SplitDirection::Horizontal, 1, 0.99f);
    EXPECT_LE(pane2.split_ratio(), SplitPane::MAX_RATIO);
}

TEST(SplitPaneSplit, ParentPointers)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1);

    EXPECT_EQ(pane.first()->parent(), &pane);
    EXPECT_EQ(pane.second()->parent(), &pane);
    EXPECT_EQ(pane.parent(), nullptr);
}

TEST(SplitPaneSplit, NestedSplit)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);
    auto* nested = root.first()->split(SplitDirection::Vertical, 2);

    EXPECT_NE(nested, nullptr);
    EXPECT_EQ(root.count_nodes(), 5u);
    EXPECT_EQ(root.count_leaves(), 3u);
}

// ─── SplitPane Unsplit ───────────────────────────────────────────────────────

TEST(SplitPaneUnsplit, UnsplitKeepFirst)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1);
    EXPECT_TRUE(pane.unsplit(true));
    EXPECT_TRUE(pane.is_leaf());
    EXPECT_EQ(pane.figure_index(), 0u);
}

TEST(SplitPaneUnsplit, UnsplitKeepSecond)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1);
    EXPECT_TRUE(pane.unsplit(false));
    EXPECT_TRUE(pane.is_leaf());
    EXPECT_EQ(pane.figure_index(), 1u);
}

TEST(SplitPaneUnsplit, CannotUnsplitLeaf)
{
    SplitPane pane(0);
    EXPECT_FALSE(pane.unsplit());
}

TEST(SplitPaneUnsplit, UnsplitNestedKeepsSubtree)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);
    root.first()->split(SplitDirection::Vertical, 2);

    // Root has 3 leaves: [2, 0] on left, [1] on right
    EXPECT_EQ(root.count_leaves(), 3u);

    // Unsplit root keeping first child (which is itself split)
    EXPECT_TRUE(root.unsplit(true));

    // Root should now be the internal node from the first child
    EXPECT_TRUE(root.is_split());
    EXPECT_EQ(root.count_leaves(), 2u);
    EXPECT_EQ(root.split_direction(), SplitDirection::Vertical);
}

// ─── SplitPane Layout ────────────────────────────────────────────────────────

TEST(SplitPaneLayout, LeafBounds)
{
    SplitPane pane(0);
    Rect      bounds{100.0f, 50.0f, 800.0f, 600.0f};
    pane.compute_layout(bounds);

    EXPECT_FLOAT_EQ(pane.bounds().x, 100.0f);
    EXPECT_FLOAT_EQ(pane.bounds().y, 50.0f);
    EXPECT_FLOAT_EQ(pane.bounds().w, 800.0f);
    EXPECT_FLOAT_EQ(pane.bounds().h, 600.0f);
}

TEST(SplitPaneLayout, HorizontalSplitLayout)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1, 0.5f);
    pane.compute_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    auto* first  = pane.first();
    auto* second = pane.second();

    // First child should be on the left
    EXPECT_FLOAT_EQ(first->bounds().x, 0.0f);
    EXPECT_GT(first->bounds().w, 0.0f);

    // Second child should be on the right
    EXPECT_GT(second->bounds().x, first->bounds().x);
    EXPECT_GT(second->bounds().w, 0.0f);

    // Heights should be the same
    EXPECT_FLOAT_EQ(first->bounds().h, 600.0f);
    EXPECT_FLOAT_EQ(second->bounds().h, 600.0f);

    // Total width should account for splitter
    float total = first->bounds().w + second->bounds().w + SplitPane::SPLITTER_WIDTH;
    EXPECT_NEAR(total, 1000.0f, 1.0f);
}

TEST(SplitPaneLayout, VerticalSplitLayout)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Vertical, 1, 0.5f);
    pane.compute_layout(Rect{0.0f, 0.0f, 800.0f, 1000.0f});

    auto* first  = pane.first();
    auto* second = pane.second();

    // First child should be on top
    EXPECT_FLOAT_EQ(first->bounds().y, 0.0f);
    EXPECT_GT(first->bounds().h, 0.0f);

    // Second child should be below
    EXPECT_GT(second->bounds().y, first->bounds().y);
    EXPECT_GT(second->bounds().h, 0.0f);

    // Widths should be the same
    EXPECT_FLOAT_EQ(first->bounds().w, 800.0f);
    EXPECT_FLOAT_EQ(second->bounds().w, 800.0f);
}

TEST(SplitPaneLayout, SplitterRect)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1, 0.5f);
    pane.compute_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    Rect sr = pane.splitter_rect();
    EXPECT_GT(sr.w, 0.0f);
    EXPECT_FLOAT_EQ(sr.h, 600.0f);
    EXPECT_NEAR(sr.x + sr.w * 0.5f, 500.0f, 1.0f);
}

TEST(SplitPaneLayout, LeafSplitterRectIsZero)
{
    SplitPane pane(0);
    Rect      sr = pane.splitter_rect();
    EXPECT_FLOAT_EQ(sr.w, 0.0f);
    EXPECT_FLOAT_EQ(sr.h, 0.0f);
}

// ─── SplitPane Traversal ─────────────────────────────────────────────────────

TEST(SplitPaneTraversal, CollectLeaves)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);
    root.first()->split(SplitDirection::Vertical, 2);

    std::vector<SplitPane*> leaves;
    root.collect_leaves(leaves);
    EXPECT_EQ(leaves.size(), 3u);
}

TEST(SplitPaneTraversal, FindByFigure)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);

    auto* found = root.find_by_figure(1);
    EXPECT_NE(found, nullptr);
    EXPECT_EQ(found->figure_index(), 1u);

    EXPECT_EQ(root.find_by_figure(99), nullptr);
}

TEST(SplitPaneTraversal, FindAtPoint)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1, 0.5f);
    root.compute_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    // Point in left half
    auto* left = root.find_at_point(100.0f, 300.0f);
    EXPECT_NE(left, nullptr);
    EXPECT_EQ(left->figure_index(), 0u);

    // Point in right half
    auto* right = root.find_at_point(800.0f, 300.0f);
    EXPECT_NE(right, nullptr);
    EXPECT_EQ(right->figure_index(), 1u);

    // Point outside
    EXPECT_EQ(root.find_at_point(-10.0f, 300.0f), nullptr);
}

TEST(SplitPaneTraversal, FindById)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);
    auto id = root.second()->id();

    auto* found = root.find_by_id(id);
    EXPECT_NE(found, nullptr);
    EXPECT_EQ(found->id(), id);
}

// ─── SplitPane Serialization ─────────────────────────────────────────────────

TEST(SplitPaneSerialization, LeafRoundTrip)
{
    SplitPane   pane(42);
    std::string data     = pane.serialize();
    auto        restored = SplitPane::deserialize(data);

    ASSERT_NE(restored, nullptr);
    EXPECT_TRUE(restored->is_leaf());
    EXPECT_EQ(restored->figure_index(), 42u);
}

TEST(SplitPaneSerialization, SplitRoundTrip)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1, 0.6f);
    std::string data     = root.serialize();
    auto        restored = SplitPane::deserialize(data);

    ASSERT_NE(restored, nullptr);
    EXPECT_TRUE(restored->is_split());
    EXPECT_EQ(restored->split_direction(), SplitDirection::Horizontal);
    EXPECT_NEAR(restored->split_ratio(), 0.6f, 0.01f);
    EXPECT_EQ(restored->first()->figure_index(), 0u);
    EXPECT_EQ(restored->second()->figure_index(), 1u);
}

TEST(SplitPaneSerialization, NestedRoundTrip)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);
    root.first()->split(SplitDirection::Vertical, 2);

    std::string data     = root.serialize();
    auto        restored = SplitPane::deserialize(data);

    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->count_leaves(), 3u);
    EXPECT_TRUE(restored->first()->is_split());
    EXPECT_TRUE(restored->second()->is_leaf());
}

TEST(SplitPaneSerialization, EmptyStringReturnsNull)
{
    EXPECT_EQ(SplitPane::deserialize(""), nullptr);
    EXPECT_EQ(SplitPane::deserialize("invalid"), nullptr);
}

// ─── SplitViewManager Construction ───────────────────────────────────────────

TEST(SplitViewManager, DefaultState)
{
    SplitViewManager mgr;
    EXPECT_FALSE(mgr.is_split());
    EXPECT_EQ(mgr.pane_count(), 1u);
    EXPECT_EQ(mgr.active_figure_index(), 0u);
    EXPECT_NE(mgr.root(), nullptr);
}

// ─── SplitViewManager Split Operations ───────────────────────────────────────

TEST(SplitViewManagerSplit, SplitActive)
{
    SplitViewManager mgr;
    auto*            pane = mgr.split_active(SplitDirection::Horizontal, 1);

    EXPECT_NE(pane, nullptr);
    EXPECT_TRUE(mgr.is_split());
    EXPECT_EQ(mgr.pane_count(), 2u);
}

TEST(SplitViewManagerSplit, SplitByFigure)
{
    SplitViewManager mgr;
    auto*            pane = mgr.split_pane(0, SplitDirection::Vertical, 1, 0.4f);

    EXPECT_NE(pane, nullptr);
    EXPECT_EQ(mgr.pane_count(), 2u);
}

TEST(SplitViewManagerSplit, SplitNonExistentFigure)
{
    SplitViewManager mgr;
    auto*            pane = mgr.split_pane(99, SplitDirection::Horizontal, 1);
    EXPECT_EQ(pane, nullptr);
}

TEST(SplitViewManagerSplit, MaxPanesEnforced)
{
    SplitViewManager mgr;
    // Split until we hit the max
    for (size_t i = 1; i < SplitViewManager::MAX_PANES; ++i)
    {
        mgr.split_pane(i - 1, SplitDirection::Horizontal, i);
    }
    EXPECT_EQ(mgr.pane_count(), SplitViewManager::MAX_PANES);

    // One more should fail
    auto* result = mgr.split_pane(0, SplitDirection::Horizontal, 100);
    EXPECT_EQ(result, nullptr);
}

TEST(SplitViewManagerSplit, MultipleSplits)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);
    mgr.split_pane(1, SplitDirection::Vertical, 2);

    EXPECT_EQ(mgr.pane_count(), 3u);
}

// ─── SplitViewManager Close ──────────────────────────────────────────────────

TEST(SplitViewManagerClose, ClosePane)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);
    EXPECT_EQ(mgr.pane_count(), 2u);

    EXPECT_TRUE(mgr.close_pane(1));
    EXPECT_EQ(mgr.pane_count(), 1u);
    EXPECT_FALSE(mgr.is_split());
}

TEST(SplitViewManagerClose, CannotCloseLastPane)
{
    SplitViewManager mgr;
    EXPECT_FALSE(mgr.close_pane(0));
}

TEST(SplitViewManagerClose, CloseNonExistent)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);
    EXPECT_FALSE(mgr.close_pane(99));
}

TEST(SplitViewManagerClose, CloseUpdatesActive)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);
    mgr.set_active_figure_index(1);

    mgr.close_pane(1);
    // Active should switch to the remaining pane
    EXPECT_EQ(mgr.active_figure_index(), 0u);
}

TEST(SplitViewManagerClose, UnsplitAll)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);
    mgr.split_pane(1, SplitDirection::Vertical, 2);
    EXPECT_EQ(mgr.pane_count(), 3u);

    mgr.unsplit_all();
    EXPECT_EQ(mgr.pane_count(), 1u);
    EXPECT_FALSE(mgr.is_split());
}

// ─── SplitViewManager Active Pane ────────────────────────────────────────────

TEST(SplitViewManagerActive, SetActive)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);

    mgr.set_active_figure_index(1);
    EXPECT_EQ(mgr.active_figure_index(), 1u);

    auto* active = mgr.active_pane();
    EXPECT_NE(active, nullptr);
    EXPECT_EQ(active->figure_index(), 1u);
}

TEST(SplitViewManagerActive, ActiveCallback)
{
    SplitViewManager mgr;
    size_t           callback_idx = SIZE_MAX;
    mgr.set_on_active_changed([&](size_t idx) { callback_idx = idx; });

    mgr.split_active(SplitDirection::Horizontal, 1);
    mgr.set_active_figure_index(1);
    EXPECT_EQ(callback_idx, 1u);
}

// ─── SplitViewManager Layout ─────────────────────────────────────────────────

TEST(SplitViewManagerLayout, UpdateLayout)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    auto panes = mgr.all_panes();
    EXPECT_EQ(panes.size(), 2u);

    // Both panes should have valid bounds
    for (auto* p : panes)
    {
        EXPECT_GT(p->bounds().w, 0.0f);
        EXPECT_GT(p->bounds().h, 0.0f);
    }
}

TEST(SplitViewManagerLayout, PaneAtPoint)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    auto* left = mgr.pane_at_point(100.0f, 300.0f);
    EXPECT_NE(left, nullptr);
    EXPECT_EQ(left->figure_index(), 0u);

    auto* right = mgr.pane_at_point(800.0f, 300.0f);
    EXPECT_NE(right, nullptr);
    EXPECT_EQ(right->figure_index(), 1u);
}

TEST(SplitViewManagerLayout, PaneForFigure)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);

    auto* pane = mgr.pane_for_figure(1);
    EXPECT_NE(pane, nullptr);
    EXPECT_EQ(pane->figure_index(), 1u);

    EXPECT_EQ(mgr.pane_for_figure(99), nullptr);
}

TEST(SplitViewManagerLayout, IsFigureVisible)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);

    EXPECT_TRUE(mgr.is_figure_visible(0));
    EXPECT_TRUE(mgr.is_figure_visible(1));
    EXPECT_FALSE(mgr.is_figure_visible(2));
}

// ─── SplitViewManager Splitter Interaction ───────────────────────────────────

TEST(SplitViewManagerSplitter, HitTest)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    // Center of the split should hit the splitter
    auto* splitter = mgr.splitter_at_point(500.0f, 300.0f);
    EXPECT_NE(splitter, nullptr);

    // Far left should not hit
    EXPECT_EQ(mgr.splitter_at_point(100.0f, 300.0f), nullptr);
}

TEST(SplitViewManagerSplitter, DragSplitter)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    auto* splitter = mgr.splitter_at_point(500.0f, 300.0f);
    ASSERT_NE(splitter, nullptr);

    float original_ratio = splitter->split_ratio();
    mgr.begin_splitter_drag(splitter, 500.0f);
    EXPECT_TRUE(mgr.is_dragging_splitter());

    mgr.update_splitter_drag(600.0f);   // Drag right
    EXPECT_GT(splitter->split_ratio(), original_ratio);

    mgr.end_splitter_drag();
    EXPECT_FALSE(mgr.is_dragging_splitter());
}

TEST(SplitViewManagerSplitter, DragRespectsMinSize)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    auto* splitter = mgr.splitter_at_point(500.0f, 300.0f);
    ASSERT_NE(splitter, nullptr);

    mgr.begin_splitter_drag(splitter, 500.0f);
    mgr.update_splitter_drag(950.0f);   // Drag far right

    EXPECT_LE(splitter->split_ratio(), SplitPane::MAX_RATIO);
    mgr.end_splitter_drag();
}

// The panes can change while a divider is held (Ctrl+Z, Ctrl+W): the drag
// must not go on with a divider that is gone.
TEST(SplitViewManagerSplitter, DragEndsWhenItsDividerGoes)
{
    const std::string saved = R"({"active":0,"root":{"id":1,"leaf":false,"dir":"h","ratio":0.5,)"
                              R"("first":{"id":2,"leaf":true,"figure":0},)"
                              R"("second":{"id":3,"leaf":true,"figure":1}}})";
    const std::vector<std::function<void(SplitViewManager&)>> changes = {
        [](SplitViewManager& m) { m.unsplit_all(); },
        [](SplitViewManager& m) { m.close_pane(1); },
        [](SplitViewManager& m) { m.root()->unsplit(); },
        [&saved](SplitViewManager& m) { m.deserialize(saved); },
    };
    for (size_t i = 0; i < changes.size(); ++i)
    {
        SCOPED_TRACE(i);
        SplitViewManager mgr;
        mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
        mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});
        mgr.begin_splitter_drag(mgr.splitter_at_point(500.0f, 300.0f), 500.0f);
        ASSERT_TRUE(mgr.is_dragging_splitter());

        changes[i](mgr);
        ASSERT_FALSE(mgr.is_dragging_splitter());
        EXPECT_EQ(mgr.dragging_splitter(), nullptr);

        // Nor does it come back with the next split.
        if (!mgr.is_split())
            mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
        EXPECT_FALSE(mgr.is_dragging_splitter());
        mgr.update_splitter_drag(700.0f);
        EXPECT_FLOAT_EQ(mgr.root()->split_ratio(), 0.5f);
    }
}

// Pane 0 is left of 1 above 2: without 0 only the divider between 1 and 2 is
// there, and only a drag of that one goes on.
TEST(SplitViewManagerSplitter, DragStaysWithItsDividerWhenAPaneCloses)
{
    for (const bool inner : {false, true})
    {
        SCOPED_TRACE(inner);
        SplitViewManager mgr;
        mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
        mgr.split_pane(1, SplitDirection::Vertical, 2, 0.5f);
        mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});
        mgr.begin_splitter_drag(inner ? mgr.root()->second() : mgr.root(), inner ? 300.0f : 500.0f);

        ASSERT_TRUE(mgr.close_pane(0));
        ASSERT_EQ(mgr.dragging_splitter(), inner ? mgr.root() : nullptr);
        mgr.update_splitter_drag(360.0f);
        EXPECT_FLOAT_EQ(mgr.root()->split_ratio(), inner ? 0.6f : 0.5f);
        mgr.end_splitter_drag();
        EXPECT_FALSE(mgr.is_dragging_splitter());
    }
}

// ─── SplitViewManager Serialization ──────────────────────────────────────────

TEST(SplitViewManagerSerialization, RoundTrip)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.6f);
    mgr.set_active_figure_index(1);
    mgr.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});

    std::string data = mgr.serialize();
    EXPECT_FALSE(data.empty());

    SplitViewManager mgr2;
    mgr2.update_layout(Rect{0.0f, 0.0f, 1000.0f, 600.0f});
    EXPECT_TRUE(mgr2.deserialize(data));

    EXPECT_TRUE(mgr2.is_split());
    EXPECT_EQ(mgr2.pane_count(), 2u);
    EXPECT_EQ(mgr2.active_figure_index(), 1u);
}

TEST(SplitViewManagerSerialization, EmptyStringFails)
{
    SplitViewManager mgr;
    EXPECT_FALSE(mgr.deserialize(""));
}

// A damaged workspace file: refused, not an exception out of the open command.
TEST(SplitViewManagerSerialization, DamagedLayoutsAreRefused)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.6f);
    const std::string good     = mgr.serialize();
    const auto        replaced = [&good](const std::string& from, const std::string& to)
    {
        std::string  s  = good;
        const size_t at = s.find(from);
        EXPECT_NE(at, std::string::npos) << from << " in " << good;
        return at == std::string::npos ? s : s.replace(at, from.size(), to);
    };
    for (const std::string& bad : {replaced("\"figure\":1", "\"figure\":x"),
                                   replaced("\"figure\":1", "\"figure\":99999999999999999999999"),
                                   replaced("\"ratio\":0.6", "\"ratio\":half"),
                                   replaced("\"ratio\":0.6", "\"ratio\":nan"),
                                   replaced("\"figures\":[", "\"figures\":[a,")})
    {
        SplitViewManager other;
        EXPECT_FALSE(other.deserialize(bad)) << bad;
        EXPECT_FALSE(other.is_split());
    }

    SplitViewManager wide;
    ASSERT_TRUE(wide.deserialize(replaced("\"ratio\":0.6", "\"ratio\":7")));
    EXPECT_FLOAT_EQ(wide.root()->split_ratio(), SplitPane::MAX_RATIO);
    // An unreadable active figure is no reason to lose the panes.
    SplitViewManager active;
    EXPECT_TRUE(active.deserialize(replaced("\"active\":", "\"active\":x")));
    EXPECT_EQ(active.pane_count(), 2u);

    // Panes inside panes without an end.
    std::string deep = "{\"leaf\":true,\"figure\":1}";
    for (int i = 0; i < 2000; ++i)
        deep = "{\"leaf\":false,\"dir\":\"h\",\"ratio\":0.5,\"first\":" + deep
               + ",\"second\":{\"leaf\":true,\"figure\":2}}";
    EXPECT_EQ(SplitPane::deserialize(deep), nullptr);
}

// ─── SplitViewManager Callbacks ──────────────────────────────────────────────

TEST(SplitViewManagerCallbacks, OnSplit)
{
    SplitViewManager mgr;
    SplitPane*       split_pane = nullptr;
    mgr.set_on_split([&](SplitPane* p) { split_pane = p; });

    mgr.split_active(SplitDirection::Horizontal, 1);
    EXPECT_NE(split_pane, nullptr);
}

TEST(SplitViewManagerCallbacks, OnUnsplit)
{
    SplitViewManager mgr;
    bool             unsplit_called = false;
    mgr.set_on_unsplit([&](SplitPane*) { unsplit_called = true; });

    mgr.split_active(SplitDirection::Horizontal, 1);
    mgr.close_pane(1);
    EXPECT_TRUE(unsplit_called);
}

// ─── Edge Cases ──────────────────────────────────────────────────────────────

TEST(SplitViewEdgeCases, SplitAndCloseRepeatedly)
{
    SplitViewManager mgr;
    for (int i = 0; i < 10; ++i)
    {
        mgr.split_active(SplitDirection::Horizontal, static_cast<size_t>(i + 1));
        EXPECT_TRUE(mgr.is_split());
        mgr.close_pane(static_cast<size_t>(i + 1));
        EXPECT_FALSE(mgr.is_split());
    }
}

TEST(SplitViewEdgeCases, ZeroSizeBounds)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1);
    mgr.update_layout(Rect{0.0f, 0.0f, 0.0f, 0.0f});
    // Should not crash
    EXPECT_EQ(mgr.pane_count(), 2u);
}

TEST(SplitViewEdgeCases, SetSplitRatio)
{
    SplitPane pane(0);
    pane.split(SplitDirection::Horizontal, 1, 0.5f);
    pane.set_split_ratio(0.7f);
    EXPECT_FLOAT_EQ(pane.split_ratio(), 0.7f);

    // Clamped
    pane.set_split_ratio(0.0f);
    EXPECT_GE(pane.split_ratio(), SplitPane::MIN_RATIO);
    pane.set_split_ratio(1.0f);
    EXPECT_LE(pane.split_ratio(), SplitPane::MAX_RATIO);
}

TEST(SplitViewEdgeCases, ConstCollectLeaves)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);

    const SplitPane&              croot = root;
    std::vector<const SplitPane*> leaves;
    croot.collect_leaves(leaves);
    EXPECT_EQ(leaves.size(), 2u);
}

TEST(SplitViewEdgeCases, ConstFindByFigure)
{
    SplitPane root(0);
    root.split(SplitDirection::Horizontal, 1);

    const SplitPane& croot = root;
    const SplitPane* found = croot.find_by_figure(1);
    EXPECT_NE(found, nullptr);
}

// "Close Others" / "Close to the Right" act on the tabs as they are drawn.
TEST(SplitPaneTabs, HeaderHeightFollowsTheUiScale)
{
    SplitViewManager split;
    const Rect       canvas{0.0f, 0.0f, 800.0f, 600.0f};
    split.update_layout(canvas);
    EXPECT_FLOAT_EQ(split.all_panes()[0]->content_bounds().y, SplitPane::PANE_TAB_HEIGHT);
    split.set_ui_scale(2.0f);
    split.update_layout(canvas);
    ASSERT_NE(split.split_active(SplitDirection::Vertical, 7), nullptr);
    for (const SplitPane* pane : split.all_panes())
    {
        const Rect b = pane->bounds();
        const Rect c = pane->content_bounds();
        EXPECT_FLOAT_EQ(c.y - b.y, 2.0f * SplitPane::PANE_TAB_HEIGHT);
        EXPECT_FLOAT_EQ(c.y + c.h, b.y + b.h);
    }
}

TEST(SplitPaneTabs, NeighboursFollowTheDrawnOrder)
{
    SplitPane pane(10);
    pane.add_figure(20);
    pane.add_figure(30);
    pane.reorder_figure(30, 0);   // drawn: 30 10 20
    EXPECT_EQ(pane.tabs_besides(10), (std::vector<FigureId>{30, 20}));
    EXPECT_EQ(pane.tabs_right_of(10), (std::vector<FigureId>{20}));
    EXPECT_TRUE(pane.tabs_right_of(20).empty());
    EXPECT_TRUE(pane.tabs_besides(99).empty());
}

TEST(SplitPaneTabs, ReorderAndInsertAt)
{
    SplitPane pane(10);
    pane.add_figure(20);
    pane.add_figure(30);
    ASSERT_EQ(pane.figure_indices().size(), 3u);

    // Move 30 to front
    pane.reorder_figure(30, 0);
    EXPECT_EQ(pane.figure_indices()[0], 30u);
    EXPECT_EQ(pane.figure_indices()[1], 10u);
    EXPECT_EQ(pane.figure_indices()[2], 20u);
    EXPECT_EQ(pane.figure_index(), 30u);

    // Insert 40 at index 1
    pane.insert_figure_at(40, 1);
    ASSERT_EQ(pane.figure_indices().size(), 4u);
    EXPECT_EQ(pane.figure_indices()[1], 40u);
    EXPECT_EQ(pane.figure_index(), 40u);
}

TEST(SplitPaneSerialization, MultiTabRoundTrip)
{
    SplitPane root(10);
    root.add_figure(11);
    root.add_figure(12);
    root.set_active_local_index(1);
    SplitPane* right = root.split(SplitDirection::Horizontal, 20, 0.4f);
    ASSERT_NE(right, nullptr);
    right->add_figure(21);
    right->set_active_local_index(0);

    std::string data     = root.serialize();
    auto        restored = SplitPane::deserialize(data);
    ASSERT_NE(restored, nullptr);
    ASSERT_TRUE(restored->is_split());
    ASSERT_NE(restored->first(), nullptr);
    ASSERT_NE(restored->second(), nullptr);
    EXPECT_EQ(restored->first()->figure_indices(), (std::vector<FigureId>{10, 11, 12}));
    EXPECT_EQ(restored->first()->active_local_index(), 1u);
    EXPECT_EQ(restored->second()->figure_indices(), (std::vector<FigureId>{20, 21}));
    EXPECT_EQ(restored->second()->active_local_index(), 0u);
}

TEST(SplitViewManagerTabs, ClosePaneMigratesTabsToSibling)
{
    SplitViewManager mgr;
    mgr.root()->add_figure(10);
    SplitPane* right = mgr.split_active(SplitDirection::Horizontal, 20, 0.5f);
    ASSERT_NE(right, nullptr);
    right->add_figure(21);
    right->add_figure(22);

    // Closing the right pane should migrate its tabs (20, 21, 22) into the sibling
    // instead of orphaning them.
    EXPECT_TRUE(mgr.close_pane(20));
    EXPECT_FALSE(mgr.is_split());
    ASSERT_NE(mgr.root(), nullptr);
    EXPECT_TRUE(mgr.root()->has_figure(0));
    EXPECT_TRUE(mgr.root()->has_figure(10));
    EXPECT_TRUE(mgr.root()->has_figure(20));
    EXPECT_TRUE(mgr.root()->has_figure(21));
    EXPECT_TRUE(mgr.root()->has_figure(22));
}

TEST(SplitViewManagerTabs, SetActiveFigureSurfacesBackgroundTab)
{
    SplitViewManager mgr;
    mgr.root()->add_figure(10);
    mgr.root()->add_figure(20);
    EXPECT_EQ(mgr.root()->figure_index(), 20u);

    mgr.set_active_figure_index(10);
    EXPECT_EQ(mgr.active_figure_index(), 10u);
    EXPECT_EQ(mgr.root()->figure_index(), 10u);
}

TEST(SplitViewManagerTabs, FocusAdjacentPaneCyclesLeaves)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    mgr.set_active_figure_index(0);

    EXPECT_TRUE(mgr.focus_adjacent_pane(+1));
    EXPECT_EQ(mgr.active_figure_index(), 1u);

    EXPECT_TRUE(mgr.focus_adjacent_pane(+1));
    EXPECT_EQ(mgr.active_figure_index(), 0u);

    EXPECT_TRUE(mgr.focus_adjacent_pane(-1));
    EXPECT_EQ(mgr.active_figure_index(), 1u);
}

TEST(SplitViewManagerSplitter, NarrowViewportDragDoesNotInvertBounds)
{
    SplitViewManager mgr;
    mgr.split_active(SplitDirection::Horizontal, 1, 0.5f);
    // Narrower than 2 * MIN_PANE_SIZE (200px) — previously caused std::clamp UB.
    mgr.update_layout(Rect{0.0f, 0.0f, 120.0f, 300.0f});

    auto* splitter = mgr.splitter_at_point(60.0f, 150.0f);
    ASSERT_NE(splitter, nullptr);
    mgr.begin_splitter_drag(splitter, 60.0f);
    mgr.update_splitter_drag(10.0f);
    EXPECT_GE(splitter->split_ratio(), SplitPane::MIN_RATIO);
    EXPECT_LE(splitter->split_ratio(), SplitPane::MAX_RATIO);
    mgr.end_splitter_drag();
}

TEST(SplitPaneLayout, SplitterSitsOnTheGapInANarrowWindow)
{
    SplitViewManager svm;
    svm.update_layout(Rect{0, 0, 1000, 600});
    ASSERT_NE(svm.split_pane(0, SplitDirection::Horizontal, 1, 0.15f), nullptr);
    svm.update_layout(Rect{0, 0, 300, 600});   // 15 % is less than the smallest pane

    const auto* root = svm.root();
    const Rect  gap  = root->splitter_rect();
    EXPECT_FLOAT_EQ(gap.x, root->first()->bounds().x + root->first()->bounds().w);
    EXPECT_FLOAT_EQ(gap.x + gap.w, root->second()->bounds().x);
}

TEST(SplitPaneTabs, NewAndClosedFiguresKeepTheOrderOfTheUser)
{
    SplitPane pane(1);
    pane.add_figure(2);
    pane.add_figure(3);
    pane.reorder_figure(3, 0);
    ASSERT_EQ(pane.figure_indices(), (std::vector<FigureId>{3, 1, 2}));

    pane.sync_figures(std::vector<FigureId>{1, 2, 3, 4});
    EXPECT_EQ(pane.figure_indices(), (std::vector<FigureId>{3, 1, 2, 4}));
    pane.sync_figures(std::vector<FigureId>{2, 3, 4});
    EXPECT_EQ(pane.figure_indices(), (std::vector<FigureId>{3, 2, 4}));
}
