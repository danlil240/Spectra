// Nav rail "Markers" popover actions: list the current figure's data tips,
// remove one / clear all with undo, and pan the view to a tip.

#include <gtest/gtest.h>
#include <imgui.h>
#include <map>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <vector>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/data_interaction.hpp"
#include "ui/overlay/marker_actions.hpp"
#include "ui/overlay/marker_table.hpp"

using namespace spectra;

namespace
{

class MarkerActions : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ax1_ = &fig_.subplot(1, 2, 1);
        ax2_ = &fig_.subplot(1, 2, 2);
        s1_  = &ax1_->line(x_, y_).label("alpha");
        s2_  = &ax2_->line(x_, y_);
        oax_ = &other_.subplot(1, 1, 1);
        os_  = &oax_->line(x_, y_).label("other");

        di_.add_marker(1.0, 10.0, s1_, 1, ax1_);
        di_.add_marker(3.0, 30.0, os_, 3, oax_);   // belongs to another figure
        di_.add_marker(2.0, 20.0, s2_, 2, ax2_);
        di_.add_marker(4.0, 40.0, s1_, 4, ax1_);
    }

    CurrentFigureFn current()
    {
        return [this]() { return current_; };
    }

    std::vector<float> x_ = {0, 1, 2, 3, 4, 5};
    std::vector<float> y_ = {0, 10, 20, 30, 40, 50};
    Figure             fig_;
    Figure             other_;
    Axes*              ax1_ = nullptr;
    Axes*              ax2_ = nullptr;
    Axes*              oax_ = nullptr;
    Series*            s1_  = nullptr;
    Series*            s2_  = nullptr;
    Series*            os_  = nullptr;
    DataInteraction    di_;
    UndoManager        undo_;
    Figure*            current_ = &fig_;
};

}   // namespace

TEST_F(MarkerActions, ListsOnlyTipsOfTheFigure)
{
    EXPECT_EQ(figure_marker_indices(di_.markers(), fig_), (std::vector<size_t>{0, 2, 3}));
    EXPECT_EQ(figure_marker_indices(di_.markers(), other_), (std::vector<size_t>{1}));
    EXPECT_EQ(marker_series_name(di_.markers()[0]), "alpha");
    EXPECT_EQ(marker_series_name(di_.markers()[2]), "Series");   // unnamed
}

// Copy as TSV and Export CSV... of the Data Tips list.
TEST_F(MarkerActions, TheTableHasTheDifferencesToOneTip)
{
    const std::vector<size_t> rows = figure_marker_indices(di_.markers(), fig_);
    EXPECT_EQ(marker_table(di_.markers(), rows, '\t'),
              "series\tx\ty\tdx\tdy\n"
              "alpha\t1\t10\t0\t0\n"
              "Series\t2\t20\t1\t10\n"
              "alpha\t4\t40\t3\t30\n");
    EXPECT_EQ(marker_reference(di_.markers(), rows), 0u);

    // From the one chosen, until it is removed.
    di_.set_reference_marker(rows, rows[2]);
    di_.set_reference_marker(rows, rows[1]);
    EXPECT_EQ(marker_reference(di_.markers(), rows), 1u);
    s1_->label("a, \"b\"");
    di_.clear_markers();
    di_.add_marker(1.0, 10.0, s1_, 1, ax1_);
    di_.add_marker(2.0, 20.0, s2_, 2, ax2_);
    di_.set_reference_marker({0, 1}, 1);
    EXPECT_EQ(marker_table(di_.markers(), {0, 1}, ','),
              "series,x,y,dx,dy\n"
              "\"a, \"\"b\"\"\",1,10,-1,-10\n"
              "Series,2,20,0,0\n");
    di_.remove_marker(1);
    EXPECT_EQ(marker_reference(di_.markers(), {0}), 0u);
    EXPECT_EQ(marker_table(di_.markers(), {}, ','), "");
}

TEST_F(MarkerActions, TheTableKeepsEveryDigitAndShowsDates)
{
    constexpr double T = 1766750000.0;   // 2025-12-26 11:53:20
    Figure           fig;
    Axes&            ax = fig.subplot(1, 2, 1);
    ax.xaxis_datetime(true);
    LineSeries& s =
        ax.line(std::vector<double>{T, T + 0.25}, std::vector<double>{2700754.125, 2700755.0});
    s.label("p");
    fig.time_zone("+02:00");
    fig.compute_layout();
    di_.clear_markers();
    di_.add_marker(T, 2700754.125, &s, 0, &ax);
    di_.add_marker(T + 0.25, 2700755.0, &s, 1, &ax);
    EXPECT_EQ(marker_table(di_.markers(), {0, 1}, ','),
              "series,x (UTC+2),y,dx (s),dy\n"
              "p,2025-12-26 13:53:20,2700754.125,0,0\n"
              "p,2025-12-26 13:53:20.250000,2700755,0.25,0.875\n");

    // A date and a number have no difference.
    Axes&   plain = fig.subplot(1, 2, 2);
    Series& n     = plain.line(std::vector<double>{5.0}, std::vector<double>{1.0}).label("n");
    di_.add_marker(5.0, 1.0, &n, 0, &plain);
    EXPECT_EQ(marker_table(di_.markers(), {0, 2}, ','),
              "series,x,y,dx,dy\n"
              "p,2025-12-26 13:53:20,2700754.125,0,0\n"
              "n,5,1,,-2700753.125\n");
}

TEST_F(MarkerActions, ClearAllIsUndoableAndKeepsOtherFigures)
{
    EXPECT_EQ(clear_figure_markers_undoable(di_, fig_, &undo_, current()), 3u);
    ASSERT_EQ(di_.markers().size(), 1u);
    EXPECT_EQ(di_.markers()[0].series.get(), os_);
    EXPECT_EQ(undo_.undo_description(), "Clear data tips");

    ASSERT_TRUE(undo_.undo());
    ASSERT_EQ(di_.markers().size(), 4u);
    // Original order is restored.
    EXPECT_EQ(di_.markers()[0].point_index, 1u);
    EXPECT_EQ(di_.markers()[1].series.get(), os_);
    EXPECT_EQ(di_.markers()[2].point_index, 2u);
    EXPECT_EQ(di_.markers()[3].point_index, 4u);

    ASSERT_TRUE(undo_.redo());
    EXPECT_EQ(di_.markers().size(), 1u);
}

TEST_F(MarkerActions, ClearAllWithNoTipsPushesNothing)
{
    Figure empty;
    EXPECT_EQ(clear_figure_markers_undoable(di_, empty, &undo_, current()), 0u);
    EXPECT_FALSE(undo_.can_undo());
}

TEST_F(MarkerActions, RemoveOneIsUndoable)
{
    ASSERT_TRUE(remove_marker_undoable(di_, 2, &undo_, current()));
    ASSERT_EQ(di_.markers().size(), 3u);
    EXPECT_EQ(di_.markers()[2].point_index, 4u);
    ASSERT_TRUE(undo_.undo());
    ASSERT_EQ(di_.markers().size(), 4u);
    EXPECT_EQ(di_.markers()[2].series.get(), s2_);
    ASSERT_TRUE(undo_.redo());
    EXPECT_EQ(di_.markers().size(), 3u);
    EXPECT_FALSE(remove_marker_undoable(di_, 99, &undo_, current()));
}

TEST_F(MarkerActions, UndoDoesNotRestoreTipsOfARemovedSeries)
{
    ASSERT_TRUE(remove_marker_undoable(di_, 2, &undo_, current()));
    // The series goes away (as on series deletion) before the undo.
    ax2_->clear_series();
    di_.drop_dead_targets();
    ASSERT_TRUE(undo_.undo());
    EXPECT_EQ(di_.markers().size(), 3u);
}

TEST_F(MarkerActions, UndoAfterSwitchingFigureRestoresNothing)
{
    clear_figure_markers_undoable(di_, fig_, &undo_, current());
    current_ = &other_;
    ASSERT_TRUE(undo_.undo());
    EXPECT_EQ(di_.markers().size(), 1u);
}

TEST_F(MarkerActions, CenterViewKeepsSpanAndIsUndoable)
{
    ax1_->xlim(0.0, 2.0);
    ax1_->ylim(0.0, 100.0);
    FigureLookup lookup;
    lookup.id_of   = [this](const Figure* f) -> FigureId { return f == &fig_ ? 1 : 0; };
    lookup.resolve = [this](FigureId id) -> Figure* { return id == 1 ? &fig_ : nullptr; };
    ASSERT_TRUE(center_view_on_marker(di_.markers()[3], fig_, &undo_, lookup));   // (4, 40)
    EXPECT_DOUBLE_EQ(ax1_->x_limits().min, 3.0);
    EXPECT_DOUBLE_EQ(ax1_->x_limits().max, 5.0);
    EXPECT_DOUBLE_EQ(ax1_->y_limits().min, -10.0);
    EXPECT_DOUBLE_EQ(ax1_->y_limits().max, 90.0);
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(ax1_->x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(ax1_->x_limits().max, 2.0);
}

TEST_F(MarkerActions, CenterViewUndoAfterFigureClosedIsSafe)
{
    // Figures live in a registry-like map; the undo entry must re-resolve the
    // figure by id instead of keeping the (freed) Axes pointer.
    std::map<FigureId, std::unique_ptr<Figure>> figures;
    auto                                        owned = std::make_unique<Figure>();
    Figure*                                     f     = owned.get();
    figures[7]                                        = std::move(owned);
    auto&   ax                                        = f->subplot(1, 1, 1);
    Series* s                                         = &ax.line(x_, y_);
    ax.xlim(0.0, 2.0);
    ax.ylim(0.0, 100.0);
    DataInteraction di;
    di.add_marker(4.0, 40.0, s, 4, &ax);

    FigureLookup lookup;
    lookup.id_of = [&](const Figure* fig) -> FigureId
    {
        for (auto& [id, p] : figures)
            if (p.get() == fig)
                return id;
        return INVALID_FIGURE_ID;
    };
    lookup.resolve = [&](FigureId id) -> Figure*
    {
        auto it = figures.find(id);
        return it == figures.end() ? nullptr : it->second.get();
    };
    // As in the app: the step reaches the figure by its ID through OpsUndo.
    OpsUndo::install(undo_,
                     OpsUndo::Figures{[&]
                                      {
                                          std::vector<FigureId> ids;
                                          for (auto& [id, p] : figures)
                                              ids.push_back(id);
                                          return ids;
                                      },
                                      lookup.resolve});

    ASSERT_TRUE(center_view_on_marker(di.markers()[0], *f, &undo_, lookup));
    ASSERT_TRUE(undo_.can_undo());
    // While the figure is open undo restores the limits through the lookup.
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 0.0);
    ASSERT_TRUE(undo_.redo());
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 3.0);

    di.clear_figure_cache(f);
    figures.erase(7);            // tab closed: figure and axes are freed
    EXPECT_TRUE(undo_.undo());   // no-op, must not touch freed memory
    EXPECT_TRUE(undo_.redo());
}

TEST_F(MarkerActions, CenterViewWithoutLookupPushesNoUndo)
{
    ASSERT_TRUE(center_view_on_marker(di_.markers()[0], fig_, &undo_));
    EXPECT_FALSE(undo_.can_undo());
}

TEST_F(MarkerActions, CenterViewOnSqrtAxisUsesSignedSqrtSpace)
{
    ax1_->yscale(ScaleType::Sqrt);
    ax1_->xlim(0.0, 2.0);
    ax1_->ylim(0.0, 100.0);   // axis space [0, 10]
    DataMarker m = di_.markers()[0];
    m.data_y     = 1.0;   // axis space 1 -> [-4, 6] -> data [-16, 36]
    ASSERT_TRUE(center_view_on_marker(m, fig_, nullptr));
    EXPECT_NEAR(ax1_->y_limits().min, -16.0, 1e-9);
    EXPECT_NEAR(ax1_->y_limits().max, 36.0, 1e-9);
    // Negative centres are drawable on a signed-sqrt axis.
    m.data_y = -4.0;
    EXPECT_TRUE(center_view_on_marker(m, fig_, nullptr));
}

TEST_F(MarkerActions, CenterViewOnLogAxisRejectsNonPositiveCentre)
{
    ax1_->yscale(ScaleType::Log10);
    ax1_->ylim(1.0, 100.0);
    DataMarker m = di_.markers()[0];
    m.data_y     = 0.0;
    EXPECT_FALSE(center_view_on_marker(m, fig_, nullptr));
}

TEST_F(MarkerActions, CenterViewOnLogAxisCentresInLogSpace)
{
    ax1_->yscale(ScaleType::Log10);
    ax1_->xlim(0.0, 2.0);
    ax1_->ylim(1.0, 100.0);
    ASSERT_TRUE(center_view_on_marker(di_.markers()[0], fig_, nullptr));   // y = 10
    EXPECT_NEAR(ax1_->y_limits().min, 1.0, 1e-9);
    EXPECT_NEAR(ax1_->y_limits().max, 100.0, 1e-9);
}

TEST_F(MarkerActions, CenterViewRejectsTipOfAnotherFigure)
{
    EXPECT_FALSE(center_view_on_marker(di_.markers()[1], fig_, &undo_));
    EXPECT_FALSE(undo_.can_undo());
}

// Remove / clear push steps owned by &UI_STATE_OWNER: window state, not
// document state, so a window process's push hook keeps their callbacks.
TEST_F(MarkerActions, RemoveAndClearAreUiState)
{
    std::vector<const void*> owners;
    undo_.set_push_hook([&](UndoAction& a) { owners.push_back(a.owner); });
    ASSERT_TRUE(remove_marker_undoable(di_, 2, &undo_, current()));
    EXPECT_EQ(clear_figure_markers_undoable(di_, fig_, &undo_, current()), 2u);
    ASSERT_EQ(owners.size(), 2u);
    EXPECT_EQ(owners[0], static_cast<const void*>(&UI_STATE_OWNER));
    EXPECT_EQ(owners[1], static_cast<const void*>(&UI_STATE_OWNER));
}

// Undo/redo after the DataInteraction is destroyed does nothing and still
// reports success: the step's alive token has expired.
TEST_F(MarkerActions, UndoAfterTheOverlayIsGoneDoesNothing)
{
    auto di = std::make_unique<DataInteraction>();
    di->add_marker(1.0, 10.0, s1_, 1, ax1_);
    ASSERT_TRUE(remove_marker_undoable(*di, 0, &undo_, current()));
    di.reset();   // overlay gone: the step's alive token expires
    EXPECT_TRUE(undo_.undo());
    EXPECT_TRUE(undo_.redo());
}

// find_series_by_id / rebind_tip resolve a tip's series by its id: a series of
// another figure is not found, and the rebind sets the series' live axes.
TEST_F(MarkerActions, FindSeriesByIdAndRebindTip)
{
    EXPECT_EQ(find_series_by_id(fig_, s1_->instance_id()), s1_);
    EXPECT_EQ(find_series_by_id(fig_, os_->instance_id()), nullptr);
    const std::optional<DataMarker> reb = rebind_tip(di_.markers()[0], s1_->instance_id(), fig_);
    ASSERT_TRUE(reb.has_value());
    EXPECT_EQ(reb->series, s1_);
    EXPECT_EQ(reb->axes, ax1_);
    EXPECT_FALSE(rebind_tip(di_.markers()[1], os_->instance_id(), fig_).has_value());
}

// Redo of a plot makes its series again, with the node ID it had: the tip that
// was pinned on it comes back with its own redo.
TEST_F(MarkerActions, RedoOfAPlotAndItsTipBringsTheTipBack)
{
    FigureRegistry registry;
    const FigureId id  = registry.register_figure(std::make_unique<Figure>());
    Figure&        fig = *registry.get(id);
    Axes&          ax  = fig.subplot(1, 1, 1);
    UndoManager    undo;
    OpsUndo::install(undo,
                     OpsUndo::Figures{[id] { return std::vector<FigureId>{id}; },
                                      [&](FigureId f) { return registry.get(f); }});
    DataInteraction di;
    di.set_undo_manager(&undo);
    di.set_figure_lookup({[&](const Figure* f) { return registry.find_id(f); },
                          [&](FigureId f) { return registry.get(f); }});

    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    di.update(CursorReadout{}, fig);   // the figure on show
    ImGui::DestroyContext();

    ASSERT_TRUE(edit_structure(&undo, fig, "Plot", [&](StructureChange&) { ax.line(x_, y_); }));
    const std::uint64_t first = ax.series()[0]->instance_id();
    ASSERT_TRUE(di.add_tip_near_x(ax, nullptr, 1.0));

    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(di.markers().empty());
    ASSERT_TRUE(undo.undo());
    ASSERT_TRUE(ax.series().empty());
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(ax.series().size(), 1u);
    ASSERT_NE(ax.series()[0]->instance_id(), first);
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_EQ(di.markers()[0].series, ax.series()[0].get());

    // Removed from the popover and brought back, it is that tip again.
    ASSERT_TRUE(remove_marker_undoable(di, 0, &undo, [&] { return &fig; }));
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(di.markers().size(), 1u);
}

// A sparse subplot grid has empty slots, and a twinx() series is in neither
// axes() nor all_axes(): the ID lookups skip the one and find the other.
TEST_F(MarkerActions, FindSeriesByIdInASparseGridAndOnATwin)
{
    Figure sparse;
    Axes&  host = sparse.subplot(2, 2, 4);
    ASSERT_GE(sparse.axes().size(), 4u);
    ASSERT_FALSE(sparse.axes()[0]);   // the empty slots the lookups must skip
    Axes&   twin = host.twinx();
    Series& ts   = twin.line(x_, y_);
    EXPECT_EQ(find_series_by_id(sparse, ts.instance_id()), &ts);
    EXPECT_EQ(find_series_by_id(sparse, s1_->instance_id()), nullptr);

    di_.add_marker(1.0, 10.0, &ts, 1, &twin);
    const std::optional<DataMarker> reb =
        rebind_tip(di_.markers().back(), ts.instance_id(), sparse);
    ASSERT_TRUE(reb.has_value());
    EXPECT_EQ(reb->series, &ts);
    EXPECT_EQ(reb->axes, &twin);
}

// Remove / clear steps act on the figure they were made on: with the app's
// lookup, undo after a tab switch puts the tips back in that figure; without
// one it does nothing while another figure is current.
TEST_F(MarkerActions, UndoAfterATabSwitchReachesTheTipsFigure)
{
    FigureLookup lookup;
    lookup.id_of = [this](const Figure* f) -> FigureId {
        return f == &fig_ ? 1 : f == &other_ ? 2 : 0;
    };
    lookup.resolve = [this](FigureId id) -> Figure* {
        return id == 1 ? &fig_ : id == 2 ? &other_ : nullptr;
    };
    di_.set_figure_lookup(lookup);
    ASSERT_TRUE(remove_marker_undoable(di_, 0, &undo_, current()));   // s1_ point 1
    EXPECT_EQ(clear_figure_markers_undoable(di_, fig_, &undo_, current()), 2u);
    ASSERT_EQ(di_.markers().size(), 1u);   // only other_'s tip

    current_ = &other_;
    ASSERT_TRUE(undo_.undo());   // the clear
    EXPECT_EQ(figure_marker_indices(di_.markers(), fig_).size(), 2u);
    ASSERT_TRUE(undo_.undo());   // the remove
    EXPECT_EQ(figure_marker_indices(di_.markers(), fig_).size(), 3u);
    EXPECT_EQ(di_.markers().size(), 4u);
}

// Without a lookup, undo while another figure is current does nothing.
TEST_F(MarkerActions, UndoWithoutALookupDoesNothingOnAnotherFigure)
{
    ASSERT_TRUE(remove_marker_undoable(di_, 0, &undo_, current()));
    current_ = &other_;
    ASSERT_TRUE(undo_.undo());
    EXPECT_EQ(figure_marker_indices(di_.markers(), fig_).size(), 2u);   // not restored
    EXPECT_EQ(figure_marker_indices(di_.markers(), other_).size(), 1u);
}
