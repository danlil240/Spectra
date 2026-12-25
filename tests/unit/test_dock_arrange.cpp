// Pane arranging: complete snapshots (undo), side by side / stacked / grid
// layouts, equal sizes, closing a pane without losing its tabs.

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "ui/docking/dock_arrange.hpp"

using namespace spectra;

namespace
{

std::vector<const SplitPane*> leaves(const DockSystem& dock)
{
    return dock.split_view().all_panes();
}

std::vector<FigureId> all_tabs(const DockSystem& dock)
{
    std::vector<FigureId> out;
    for (const SplitPane* p : leaves(dock))
        out.insert(out.end(), p->figure_indices().begin(), p->figure_indices().end());
    std::sort(out.begin(), out.end());
    return out;
}

DockSystem& with_canvas(DockSystem& dock)
{
    dock.update_layout(Rect{0.0f, 0.0f, 1200.0f, 800.0f});
    return dock;
}

}   // namespace

TEST(DockArrange, SideBySideGivesEqualColumns)
{
    DockSystem dock;
    with_canvas(dock);
    ASSERT_TRUE(dock_arrange::arrange(dock, {1, 2, 3}, dock_arrange::Mode::SideBySide, 2));
    const auto panes = leaves(dock);
    ASSERT_EQ(panes.size(), 3u);
    for (const SplitPane* p : panes)
    {
        EXPECT_NEAR(p->bounds().w, 400.0f, 8.0f);
        EXPECT_NEAR(p->bounds().h, 800.0f, 1.0f);
        EXPECT_EQ(p->figure_count(), 1u);
    }
    EXPECT_EQ(dock.active_figure_index(), 2u);
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{1, 2, 3}));
}

TEST(DockArrange, StackedGivesEqualRows)
{
    DockSystem dock;
    with_canvas(dock);
    ASSERT_TRUE(dock_arrange::arrange(dock, {1, 2, 3, 4}, dock_arrange::Mode::Stacked, 1));
    const auto panes = leaves(dock);
    ASSERT_EQ(panes.size(), 4u);
    for (const SplitPane* p : panes)
        EXPECT_NEAR(p->bounds().h, 200.0f, 8.0f);
}

TEST(DockArrange, GridOfSixIsThreeByTwo)
{
    DockSystem dock;
    with_canvas(dock);
    ASSERT_TRUE(dock_arrange::arrange(dock, {1, 2, 3, 4, 5, 6}, dock_arrange::Mode::Grid, 1));
    const auto panes = leaves(dock);
    ASSERT_EQ(panes.size(), 6u);
    for (const SplitPane* p : panes)
    {
        EXPECT_NEAR(p->bounds().w, 400.0f, 8.0f);
        EXPECT_NEAR(p->bounds().h, 400.0f, 8.0f);
    }
}

TEST(DockArrange, MoreFiguresThanPanesBecomeTabs)
{
    DockSystem            dock;
    std::vector<FigureId> ids;
    for (FigureId i = 1; i <= 11; ++i)
        ids.push_back(i);
    with_canvas(dock);
    ASSERT_TRUE(dock_arrange::arrange(dock, ids, dock_arrange::Mode::Grid, 1));
    EXPECT_EQ(leaves(dock).size(), SplitViewManager::MAX_PANES);
    EXPECT_EQ(all_tabs(dock), ids);
}

TEST(DockArrange, FewerThanTwoFiguresDoesNothing)
{
    DockSystem dock;
    EXPECT_FALSE(dock_arrange::arrange(dock, {1}, dock_arrange::Mode::Grid, 1));
    EXPECT_FALSE(dock.is_split());
}

TEST(DockArrange, SnapshotRoundTripKeepsTabsAndSizes)
{
    DockSystem dock;
    with_canvas(dock);
    dock_arrange::arrange(dock, {1, 2, 3}, dock_arrange::Mode::SideBySide, 1);
    // Pane of figure 2 gets a second tab, and an uneven size.
    dock.split_view().pane_for_figure(2)->add_figure(9);
    dock.split_view().root()->set_split_ratio(0.2f);
    const auto snap = dock_arrange::capture(dock);

    dock.reset_splits();
    EXPECT_FALSE(dock.is_split());

    dock_arrange::restore(dock, snap, {1, 2, 3, 9});
    EXPECT_TRUE(dock_arrange::capture(dock) == snap);
    EXPECT_EQ(leaves(dock).size(), 3u);
    EXPECT_NEAR(dock.split_view().root()->split_ratio(), 0.2f, 1e-4f);
    EXPECT_EQ(dock.split_view().pane_for_figure(9), dock.split_view().pane_for_figure(2));
}

TEST(DockArrange, RestoreDropsClosedFiguresAndAdoptsNewOnes)
{
    DockSystem dock;
    with_canvas(dock);
    dock_arrange::arrange(dock, {1, 2, 3}, dock_arrange::Mode::SideBySide, 1);
    const auto snap = dock_arrange::capture(dock);

    // Figure 2 was closed since, figure 7 was created.
    dock_arrange::restore(dock, snap, {1, 3, 7});
    EXPECT_EQ(leaves(dock).size(), 2u);
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{1, 3, 7}));
    EXPECT_EQ(dock.active_figure_index(), 1u);
    // The active pane still shows its figure, with the new one as a tab.
    EXPECT_EQ(dock.split_view().pane_for_figure(1)->figure_index(), 1u);
}

// Ctrl+Z while a divider is held.
TEST(DockArrange, RestoreEndsTheSplitterDrag)
{
    DockSystem dock;
    with_canvas(dock);
    dock_arrange::arrange(dock, {1, 2}, dock_arrange::Mode::SideBySide, 1);
    const auto two = dock_arrange::capture(dock);
    dock.split_figure_down(2, 3);
    dock.begin_splitter_drag(600.0f, 400.0f);
    ASSERT_TRUE(dock.is_dragging_splitter());

    dock_arrange::restore(dock, two, {1, 2});
    ASSERT_FALSE(dock.is_dragging_splitter());
    dock.update_splitter_drag(300.0f);
    EXPECT_NEAR(dock.split_view().root()->split_ratio(), 0.5f, 1e-4f);
}

// The dock state of a file has figure positions; the figures have other ids
// when it is opened.
TEST(DockArrange, SavedPanesComeBackWithTheFiguresOfThisWindow)
{
    const char* saved = R"({"active":1,"root":{"id":1,"leaf":false,"dir":"v","ratio":0.3,)"
                        R"("first":{"id":2,"leaf":true,"figure":1,"figures":[0,1],)"
                        R"("active_local":1},"second":{"id":3,"leaf":true,"figure":2,)"
                        R"("figures":[2],"active_local":0}}})";
    DockSystem  dock;
    with_canvas(dock);
    ASSERT_TRUE(dock_arrange::restore_saved(dock, saved, {7, 4, 9}));
    const auto panes = leaves(dock);
    ASSERT_EQ(panes.size(), 2u);
    EXPECT_EQ(panes[0]->figure_indices(), (std::vector<FigureId>{7, 4}));
    EXPECT_EQ(panes[0]->figure_index(), 4u);
    EXPECT_EQ(panes[1]->figure_indices(), (std::vector<FigureId>{9}));
    EXPECT_EQ(dock.active_figure_index(), 4u);
    EXPECT_NEAR(dock.split_view().root()->split_ratio(), 0.3f, 1e-4f);

    // A figure that could not be loaded leaves the other panes as they were.
    ASSERT_TRUE(dock_arrange::restore_saved(dock, saved, {INVALID_FIGURE_ID, 4, 9}));
    ASSERT_EQ(leaves(dock).size(), 2u);
    EXPECT_EQ(leaves(dock)[0]->figure_indices(), (std::vector<FigureId>{4}));
    EXPECT_EQ(leaves(dock)[1]->figure_indices(), (std::vector<FigureId>{9}));
    ASSERT_TRUE(dock_arrange::restore_saved(dock, saved, {7, 4, INVALID_FIGURE_ID}));
    EXPECT_FALSE(dock.is_split());
    EXPECT_EQ(leaves(dock)[0]->figure_indices(), (std::vector<FigureId>{7, 4}));
    ASSERT_TRUE(dock_arrange::restore_saved(dock, saved, {7, 4, 9}));

    EXPECT_FALSE(dock_arrange::restore_saved(dock, "", {7, 4, 9}));
    EXPECT_EQ(leaves(dock).size(), 2u);
}

// Files up to 0.8.1 have positions in "figure" only, and in "figures" the ids
// the figures had when the file was written.
TEST(DockArrange, FilesWithForeignTabIdsKeepTheirPanes)
{
    const auto pane = [](FigureId shown, const char* tabs, size_t active)
    {
        return R"({"id":2,"leaf":true,"figure":)" + std::to_string(shown) + R"(,"figures":[)" + tabs
               + R"(],"active_local":)" + std::to_string(active) + "}";
    };
    const auto state = [](FigureId active, const std::string& first, const std::string& second)
    {
        return R"({"active":)" + std::to_string(active)
               + R"(,"root":{"id":1,"leaf":false,"dir":"h","ratio":0.5,"first":)" + first
               + R"(,"second":)" + second + "}}";
    };
    struct Case
    {
        const char*           what;
        std::string           state;
        std::vector<FigureId> figures, first, second;
        FigureId              first_shown;
    };
    const Case cases[] = {
        {"one figure per pane",
         state(0, pane(0, "2", 0), pane(1, "3", 0)),
         {11, 12},
         {11},
         {12},
         11},
        {"the ids are those of other figures now, and one figure had no tab",
         state(0, pane(0, "1", 0), pane(1, "2", 0)),
         {1, 2, 3},
         {1, 3},
         {2},
         1},
        {"positions follow the panes",
         state(1, pane(1, "2,5", 1), pane(2, "4", 0)),
         {11, 12, 13},
         {11, 12},
         {13},
         12},
        {"positions follow the age of the figures",
         state(2, pane(2, "2,5", 1), pane(1, "4", 0)),
         {11, 12, 13},
         {11, 13},
         {12},
         13},
        {"neither: only the shown figures are known",
         state(0, pane(0, "5,2", 1), pane(2, "4", 0)),
         {11, 12, 13},
         {11, 12},
         {13},
         11},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.what);
        DockSystem dock;
        with_canvas(dock);
        ASSERT_TRUE(dock_arrange::restore_saved(dock, c.state, c.figures));
        const auto panes = leaves(dock);
        ASSERT_EQ(panes.size(), 2u);
        EXPECT_EQ(panes[0]->figure_indices(), c.first);
        EXPECT_EQ(panes[0]->figure_index(), c.first_shown);
        EXPECT_EQ(panes[1]->figure_indices(), c.second);
    }

    // A pane without a figure is closed, and no figure is in two panes.
    DockSystem dock;
    with_canvas(dock);
    ASSERT_TRUE(
        dock_arrange::restore_saved(dock, state(1, pane(1, "2", 0), pane(3, "3", 0)), {11, 12}));
    EXPECT_FALSE(dock.is_split());
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{11, 12}));
    ASSERT_TRUE(
        dock_arrange::restore_saved(dock, state(1, pane(1, "2", 0), pane(1, "3", 0)), {11, 12}));
    EXPECT_FALSE(dock.is_split());
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{11, 12}));
}

TEST(DockArrange, EqualizeAfterRepeatedSplits)
{
    DockSystem dock;
    with_canvas(dock);
    // Repeated halving: 1/2, 1/4, 1/4.
    // The root pane starts with figure 0.
    ASSERT_NE(dock.split_figure_right(0, 1), nullptr);
    ASSERT_NE(dock.split_figure_right(1, 2), nullptr);
    EXPECT_TRUE(dock_arrange::equalize(dock));
    for (const SplitPane* p : leaves(dock))
        EXPECT_NEAR(p->bounds().w, 400.0f, 8.0f);
    EXPECT_FALSE(dock_arrange::equalize(dock));   // already equal
}

TEST(DockArrange, ClosePaneKeepsItsTabs)
{
    DockSystem dock;
    with_canvas(dock);
    dock_arrange::arrange(dock, {1, 2, 3}, dock_arrange::Mode::SideBySide, 3);
    dock.split_view().pane_for_figure(3)->add_figure(4);

    ASSERT_TRUE(dock_arrange::close_pane_keep_tabs(dock, 3));
    EXPECT_EQ(leaves(dock).size(), 2u);
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{1, 2, 3, 4}));
    // The neighbour keeps showing its own figure.
    EXPECT_EQ(dock.split_view().pane_for_figure(3)->figure_index(), 2u);
}

// QA S2-21: right-clicking the splitter between two panes opened no menu.
// Its menu offers Equal Sizes, Swap Panes and Close Left / Right Pane.
TEST(DockArrange, SplitterMenuActions)
{
    using dock_arrange::SplitterAction;
    DockSystem dock;
    with_canvas(dock);
    ASSERT_NE(dock.split_figure_right(0, 1), nullptr);
    SplitPane* split = dock.split_view().root();
    ASSERT_TRUE(split && !split->is_leaf());
    split->set_split_ratio(0.3f);
    dock.update_layout(dock.split_view().canvas_bounds());

    EXPECT_STREQ(dock_arrange::splitter_action_label(*split, SplitterAction::CloseFirst),
                 "Close Left Pane");
    EXPECT_STREQ(dock_arrange::splitter_action_label(*split, SplitterAction::CloseSecond),
                 "Close Right Pane");

    // Equal sizes.
    ASSERT_TRUE(dock_arrange::splitter_action_available(*split, SplitterAction::Equalize));
    EXPECT_TRUE(dock_arrange::apply_splitter_action(dock, *split, SplitterAction::Equalize));
    EXPECT_FLOAT_EQ(split->split_ratio(), 0.5f);
    EXPECT_FALSE(dock_arrange::splitter_action_available(*split, SplitterAction::Equalize));

    // Swap: figure 1 moves to the left pane, 0 to the right.
    EXPECT_TRUE(dock_arrange::apply_splitter_action(dock, *split, SplitterAction::Swap));
    EXPECT_EQ(split->first()->figure_index(), 1u);
    EXPECT_EQ(split->second()->figure_index(), 0u);
    EXPECT_LT(dock.split_view().pane_for_figure(1)->bounds().x,
              dock.split_view().pane_for_figure(0)->bounds().x);

    // Close the right pane: its tab moves to the left one.
    EXPECT_TRUE(dock_arrange::apply_splitter_action(dock, *split, SplitterAction::CloseSecond));
    EXPECT_EQ(leaves(dock).size(), 1u);
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{0, 1}));
}

TEST(DockArrange, SplitterSwapMovesNestedSplits)
{
    using dock_arrange::SplitterAction;
    DockSystem dock;
    with_canvas(dock);
    ASSERT_NE(dock.split_figure_right(0, 1), nullptr);
    ASSERT_NE(dock.split_figure_down(1, 2), nullptr);   // right side: 1 over 2
    SplitPane* root = dock.split_view().root();
    ASSERT_TRUE(root->second() && !root->second()->is_leaf());
    // The right side is a split: it cannot be closed as one pane.
    EXPECT_FALSE(dock_arrange::splitter_action_available(*root, SplitterAction::CloseSecond));
    EXPECT_TRUE(dock_arrange::splitter_action_available(*root, SplitterAction::CloseFirst));

    EXPECT_TRUE(dock_arrange::apply_splitter_action(dock, *root, SplitterAction::Swap));
    const Rect p0 = dock.split_view().pane_for_figure(0)->bounds();
    const Rect p1 = dock.split_view().pane_for_figure(1)->bounds();
    const Rect p2 = dock.split_view().pane_for_figure(2)->bounds();
    EXPECT_GT(p0.x, p1.x);   // figure 0 is now on the right
    EXPECT_FLOAT_EQ(p1.x, p2.x);
    EXPECT_LT(p1.y, p2.y);   // 1 still over 2
    EXPECT_EQ(all_tabs(dock), (std::vector<FigureId>{0, 1, 2}));
}
