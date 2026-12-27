// Second (right) Y axis from the UI: moving series to the twinx() twin and
// back, removing the empty twin, undo / redo, and a save / load round trip.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/style.hpp>

#include <map>
#include <memory>
#include <sstream>
#include <vector>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/style_undo.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/commands/y_axis_ops.hpp"
#include "ui/input/view_history.hpp"
#include "ui/input/view_nav.hpp"
#include "core/legend_layout.hpp"
#include "ui/overlay/series_probe.hpp"
#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;
using y_axis_ops::Side;

namespace
{

struct Fixture
{
    std::map<FigureId, std::unique_ptr<Figure>> figures;
    UndoManager                                 undo;
    series_ops::Host                            host;

    Fixture()
    {
        figures[1] = std::make_unique<Figure>();
        figures[1]->subplot(1, 1, 1);
        host.figure_ids = [this]()
        {
            std::vector<FigureId> ids;
            for (const auto& [id, fig] : figures)
                ids.push_back(id);
            return ids;
        };
        host.figure = [this](FigureId id) -> Figure*
        {
            auto it = figures.find(id);
            return it != figures.end() ? it->second.get() : nullptr;
        };
        host.remove = [](AxesBase* owner, Series* series)
        {
            auto& list = owner->series_mut();
            for (size_t i = 0; i < list.size(); ++i)
            {
                if (list[i].get() == series)
                {
                    owner->remove_series(i);
                    return;
                }
            }
        };
        host.undo = &undo;
        // As the app: structure steps hold figure IDs, not pointers.
        OpsUndo::install(undo, OpsUndo::Figures{host.figure_ids, host.figure});
    }

    Axes& ax() { return *figures[1]->axes_mut()[0]; }

    // sensors.csv-like: motor_rpm in thousands, temp_c in tens.
    LineSeries& add(float lo, float hi, const char* label, Axes* on = nullptr)
    {
        std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f};
        std::vector<float> y = {lo, hi, (lo + hi) * 0.5f, lo};
        auto&              s = (on ? *on : ax()).line(x, y);
        s.label(label);
        return s;
    }

    series_ops::SeriesRef ref(Series& s, AxesBase* owner) { return {{1, owner}, &s}; }
};

}   // namespace

TEST(YAxisOps, MoveToRightCreatesTheRightAxisAndKeepsTheSeries)
{
    Fixture f;
    auto&   rpm  = f.add(0.0f, 3500.0f, "motor_rpm");
    auto&   temp = f.add(14.0f, 26.0f, "temp_c");
    EXPECT_EQ(y_axis_ops::side_of(&f.ax()), Side::Left);
    EXPECT_TRUE(y_axis_ops::can_move(f.host, f.ref(temp, &f.ax())));

    EXPECT_EQ(y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right"), 1u);

    Axes* twin = f.ax().twin();
    ASSERT_NE(twin, nullptr);
    ASSERT_EQ(f.ax().series().size(), 1u);
    EXPECT_EQ(f.ax().series()[0].get(), &rpm);
    ASSERT_EQ(twin->series().size(), 1u);
    EXPECT_EQ(twin->series()[0].get(), &temp);   // the same series object
    EXPECT_EQ(y_axis_ops::side_of(twin), Side::Right);
    EXPECT_EQ(f.undo.undo_description(), "Right");

    // Each side fits its own data: temp is no longer a flat line at the
    // bottom of the rpm axis.
    EXPECT_GT(f.ax().y_limits().max, 3000.0);
    EXPECT_GT(twin->y_limits().min, 10.0);
    EXPECT_LT(twin->y_limits().max, 30.0);
    // X stays shared.
    EXPECT_DOUBLE_EQ(twin->x_limits().min, f.ax().x_limits().min);
    EXPECT_DOUBLE_EQ(twin->x_limits().max, f.ax().x_limits().max);

    // Already on the right: nothing to do, no undo step.
    EXPECT_EQ(y_axis_ops::move_to_side(f.host, {f.ref(temp, twin)}, Side::Right, "Again"), 0u);
    EXPECT_EQ(f.undo.undo_description(), "Right");
}

TEST(YAxisOps, MovingTheLastSeriesBackRemovesTheRightAxis)
{
    Fixture f;
    f.add(0.0f, 3500.0f, "motor_rpm");
    auto& temp = f.add(14.0f, 26.0f, "temp_c");
    auto& volt = f.add(11.9f, 12.1f, "battery_v");
    y_axis_ops::move_to_side(f.host,
                             {f.ref(temp, &f.ax()), f.ref(volt, &f.ax())},
                             Side::Right,
                             "Right");
    Axes* twin = f.ax().twin();
    ASSERT_NE(twin, nullptr);
    ASSERT_EQ(twin->series().size(), 2u);

    // One of two back: the right axis stays.
    EXPECT_EQ(y_axis_ops::move_to_side(f.host, {f.ref(temp, twin)}, Side::Left, "Left"), 1u);
    ASSERT_EQ(f.ax().twin(), twin);
    EXPECT_EQ(twin->series().size(), 1u);
    EXPECT_EQ(f.ax().series().size(), 2u);

    // The last one back: the right axis goes.
    EXPECT_EQ(y_axis_ops::move_to_side(f.host, {f.ref(volt, twin)}, Side::Left, "Left"), 1u);
    EXPECT_EQ(f.ax().twin(), nullptr);
    EXPECT_EQ(f.ax().series().size(), 3u);
    EXPECT_FALSE(f.ax().x_shared());   // the twin left the x share group
}

TEST(YAxisOps, UndoAndRedoMoveTheSeriesAndTheRightAxis)
{
    Fixture f;
    auto&   a = f.add(0.0f, 1.0f, "a");
    auto&   b = f.add(100.0f, 200.0f, "b");
    auto&   c = f.add(2.0f, 3.0f, "c");
    y_axis_ops::move_to_side(f.host, {f.ref(b, &f.ax())}, Side::Right, "Move to right Y axis");
    Axes* twin = f.ax().twin();
    ASSERT_NE(twin, nullptr);
    // Labelled and zoomed as the inspector does it: a step of its own.
    edit(&f.undo,
         *f.figures[1],
         "Right axis",
         [&]
         {
             twin->ylabel("speed");
             twin->ylim(50.0, 250.0);
         });
    const auto labels = [](const Axes& ax)
    {
        std::vector<std::string> out;
        for (const auto& s : ax.series())
            out.push_back(s->label());
        return out;
    };

    // Undo both: b is back in its old place, the right axis is gone.
    ASSERT_TRUE(f.undo.undo());
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.ax().twin(), nullptr);
    EXPECT_EQ(labels(f.ax()), (std::vector<std::string>{"a", "b", "c"}));
    EXPECT_EQ(f.ax().series()[0].get(), &a);   // a and c never moved
    EXPECT_EQ(f.ax().series()[2].get(), &c);

    // Redo both: the right axis comes back (by node ID), with its label and
    // range.
    ASSERT_TRUE(f.undo.redo());
    ASSERT_TRUE(f.undo.redo());
    twin = f.ax().twin();
    ASSERT_NE(twin, nullptr);
    EXPECT_EQ(twin->ylabel(), "speed");
    EXPECT_DOUBLE_EQ(twin->y_limits().min, 50.0);
    EXPECT_EQ(labels(*twin), (std::vector<std::string>{"b"}));
    EXPECT_EQ(labels(f.ax()), (std::vector<std::string>{"a", "c"}));
    EXPECT_TRUE(f.ax().x_shared());

    // Back to the left, then undo that: the right axis is restored as it was.
    Series& b2 = *twin->series_mut()[0];
    y_axis_ops::move_to_side(f.host, {f.ref(b2, twin)}, Side::Left, "Move to left Y axis");
    EXPECT_EQ(f.ax().twin(), nullptr);
    ASSERT_TRUE(f.undo.undo());
    twin = f.ax().twin();
    ASSERT_NE(twin, nullptr);
    EXPECT_EQ(twin->ylabel(), "speed");
    EXPECT_DOUBLE_EQ(twin->y_limits().max, 250.0);
    EXPECT_EQ(labels(*twin), (std::vector<std::string>{"b"}));
}

// The move calls back with the series it moved.  Undo and redo do not: they
// take the series out and make it again by node ID (ops), which reaches the
// axes' series-removed callbacks instead.
TEST(YAxisOps, CallsBackForTheMoveAndUndoMovesByNodeId)
{
    Fixture             f;
    auto&               s = f.add(0.0f, 1.0f, "s");
    std::vector<Axes*>  to;
    y_axis_ops::MovedFn cb = [&](Series* moved, Axes* from, Axes* dst)
    {
        EXPECT_EQ(moved, &s);
        EXPECT_NE(from, dst);
        to.push_back(dst);
    };
    y_axis_ops::move_to_side(f.host, {f.ref(s, &f.ax())}, Side::Right, "Right", cb);
    ASSERT_EQ(to.size(), 1u);
    Axes* twin = to[0];
    EXPECT_TRUE(twin->is_twin());
    const uint64_t node = s.node_id();
    EXPECT_NE(node, 0u);
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(to.size(), 1u);
    EXPECT_EQ(f.ax().twin(), nullptr);
    ASSERT_EQ(f.ax().series().size(), 1u);
    EXPECT_EQ(f.ax().series()[0]->node_id(), node);
    ASSERT_TRUE(f.undo.redo());
    EXPECT_EQ(to.size(), 1u);
    ASSERT_NE(f.ax().twin(), nullptr);
    ASSERT_EQ(f.ax().twin()->series().size(), 1u);
    EXPECT_EQ(f.ax().twin()->series()[0]->node_id(), node);
    EXPECT_TRUE(f.ax().series().empty());
}

TEST(YAxisOps, RightAxisSeriesWorkWithOtherSeriesOperations)
{
    Fixture f;
    f.add(0.0f, 1.0f, "a");
    auto& b = f.add(10.0f, 20.0f, "b");
    y_axis_ops::move_to_side(f.host, {f.ref(b, &f.ax())}, Side::Right, "Right");
    Axes* twin = f.ax().twin();
    ASSERT_NE(twin, nullptr);
    const uint64_t b_node = b.node_id();

    // The right axis belongs to the figure, so delete / cut find its series.
    EXPECT_TRUE(series_ops::figure_owns_axes(*f.figures[1], twin));
    EXPECT_EQ(series_ops::find_axes(f.host, twin).axes, twin);
    EXPECT_EQ(series_ops::remove_series(f.host, {f.ref(b, twin)}, "Delete"), 1u);
    EXPECT_TRUE(twin->series().empty());

    // Undo the delete (b comes back as a new object on the right axis), then
    // undo the move: the move step still finds it.
    ASSERT_TRUE(f.undo.undo());
    ASSERT_EQ(twin->series().size(), 1u);
    const uint64_t back = twin->series()[0]->node_id();
    EXPECT_EQ(back, b_node);
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.ax().twin(), nullptr);
    ASSERT_EQ(f.ax().series().size(), 2u);
    EXPECT_EQ(f.ax().series()[1]->node_id(), back);
    EXPECT_EQ(f.ax().series()[1]->label(), "b");
}

// A strip of states is read on no y axis.
TEST(YAxisOps, StatesStayWhereTheyAre)
{
    Fixture                        f;
    const std::vector<double>      x{0.0, 1.0, 2.0};
    const std::vector<std::string> words{"OK", "FAULT", "OK"};
    auto&                          states = f.ax().states(x, words);
    EXPECT_FALSE(y_axis_ops::can_move(f.host, f.ref(states, &f.ax())));
    EXPECT_EQ(y_axis_ops::move_to_side(f.host, {f.ref(states, &f.ax())}, Side::Right, "Right"), 0u);
    EXPECT_EQ(f.ax().twin(), nullptr);
}

TEST(YAxisOps, StaleReferencesAreSkipped)
{
    Fixture f;
    auto&   s = f.add(0.0f, 1.0f, "s");
    Axes    elsewhere;   // in no open figure
    auto&   stray = f.add(0.0f, 1.0f, "stray", &elsewhere);
    EXPECT_FALSE(y_axis_ops::can_move(f.host, f.ref(stray, &f.ax())));      // not in that axes
    EXPECT_FALSE(y_axis_ops::can_move(f.host, f.ref(stray, &elsewhere)));   // axes not open
    EXPECT_FALSE(y_axis_ops::can_move(f.host, {{2, &f.ax()}, &s}));         // figure 2 not open
    EXPECT_EQ(y_axis_ops::move_to_side(f.host, {f.ref(stray, &f.ax())}, Side::Right, "Right"), 0u);
    EXPECT_EQ(f.ax().twin(), nullptr);
    EXPECT_FALSE(f.undo.can_undo());
}

TEST(YAxisOps, RightAxisSurvivesSaveAndLoad)
{
    Fixture f;
    f.add(0.0f, 3500.0f, "motor_rpm");
    auto& temp = f.add(14.0f, 26.0f, "temp_c");
    y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right");
    f.ax().twin()->ylabel("temp_c");

    std::stringstream buf;
    ASSERT_TRUE(FigureSerializer::save(buf, *f.figures[1]));
    Figure dst;
    ASSERT_TRUE(FigureSerializer::load(buf, dst));
    ASSERT_EQ(dst.axes().size(), 1u);
    const Axes* t = dst.axes()[0]->twin();
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(t->ylabel(), "temp_c");
    ASSERT_EQ(t->series().size(), 1u);
    EXPECT_EQ(t->series()[0]->label(), "temp_c");
    ASSERT_EQ(dst.axes()[0]->series().size(), 1u);
    EXPECT_EQ(dst.axes()[0]->series()[0]->label(), "motor_rpm");
}

TEST(YAxisOps, ToggleLabelNamesTheOtherSide)
{
    EXPECT_STREQ(y_axis_ops::toggle_label(Side::Left), "Move to Right Y Axis");
    EXPECT_STREQ(y_axis_ops::toggle_label(Side::Right), "Move to Left Y Axis");
}

// ─── Legend ─────────────────────────────────────────────────────────────────

TEST(YAxisOps, LegendMarksRightAxisSeries)
{
    Fixture f;
    auto&   rpm  = f.add(0.0f, 3500.0f, "motor_rpm");
    auto&   temp = f.add(14.0f, 26.0f, "temp_c");
    EXPECT_EQ(legend_layout::entry_label(f.ax(), temp), "temp_c");

    y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right");
    const auto entries = legend_layout::legend_entries(f.ax());
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[1], &temp);
    EXPECT_EQ(legend_layout::entry_label(f.ax(), rpm), "motor_rpm");
    EXPECT_EQ(legend_layout::entry_label(f.ax(), temp), "temp_c (R)");
}

// ─── Reading values on the right axis ───────────────────────────────────────

TEST(YAxisOps, CompareAtXReadsRightAxisSeriesInTheirOwnUnits)
{
    Fixture f;
    f.add(0.0f, 3500.0f, "motor_rpm");
    auto& temp = f.add(14.0f, 26.0f, "temp_c");
    y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right");

    const auto rows = probe::compare_at_x_both_axes(f.ax(),
                                                    1.0,
                                                    probe::ProbeMode::Nearest,
                                                    probe::CompareSort::ValueDescending);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].series->label(), "motor_rpm");
    EXPECT_FALSE(rows[0].right_axis);
    EXPECT_DOUBLE_EQ(rows[0].sample.y, 3500.0);
    EXPECT_EQ(rows[1].series, &temp);
    EXPECT_TRUE(rows[1].right_axis);
    EXPECT_DOUBLE_EQ(rows[1].sample.y, 26.0);
}

// ─── Zoom, pan and view history ────────────────────────────────────────────

TEST(YAxisOps, RightGutterIsTheBandRightOfThePlot)
{
    const Rect vp{100.0f, 50.0f, 800.0f, 400.0f};
    EXPECT_TRUE(hit_test_right_y_gutter(vp, 920.0, 200.0));
    EXPECT_FALSE(hit_test_right_y_gutter(vp, 880.0, 200.0));   // inside the plot
    EXPECT_FALSE(hit_test_right_y_gutter(vp, 920.0, 20.0));    // above it
    EXPECT_FALSE(hit_test_right_y_gutter(vp, 900.0 + AXIS_GUTTER_Y_BAND + 5.0, 200.0));
}

TEST(YAxisOps, ViewStatesRestoreBothYRanges)
{
    Fixture f;
    f.add(0.0f, 3500.0f, "motor_rpm");
    auto& temp = f.add(14.0f, 26.0f, "temp_c");
    y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right");
    Axes& host = f.ax();
    Axes* tw   = host.twin();
    ASSERT_NE(tw, nullptr);
    EXPECT_TRUE(figure_has_2d_axes(*f.figures[1], tw));

    host.xlim(0.0, 3.0);
    host.ylim(0.0, 4000.0);
    tw->ylim(10.0, 30.0);
    host.sync_twin_y();

    ViewState state;
    set_axes_view(state, &host, {0.0, 3.0}, {1000.0, 2000.0});
    set_axes_view(state, tw, {0.0, 3.0}, {20.0, 25.0});
    EXPECT_EQ(apply_view_state(*f.figures[1], state), 2u);
    // Next frame: the left axis change must not move the right axis again.
    host.sync_twin_y();
    EXPECT_DOUBLE_EQ(tw->y_limits().min, 20.0);
    EXPECT_DOUBLE_EQ(tw->y_limits().max, 25.0);
    EXPECT_DOUBLE_EQ(host.y_limits().min, 1000.0);
}

// ─── Figure-wide iteration and styles ───────────────────────────────────────

TEST(YAxisOps, ForEachAxesVisitsTheRightAxisAfterItsHost)
{
    Fixture f;
    f.add(0.0f, 3500.0f, "motor_rpm");
    auto& temp = f.add(14.0f, 26.0f, "temp_c");
    y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right");

    std::vector<const AxesBase*> seen;
    f.figures[1]->for_each_axes([&](AxesBase* ax) { seen.push_back(ax); });
    ASSERT_EQ(seen.size(), 2u);
    EXPECT_EQ(seen[0], &f.ax());
    EXPECT_EQ(seen[1], f.ax().twin());
}

TEST(YAxisOps, StylesReachRightAxisSeriesAndUndoRestoresThem)
{
    Fixture f;
    f.add(0.0f, 3500.0f, "motor_rpm");
    auto& temp = f.add(14.0f, 26.0f, "temp_c");
    y_axis_ops::move_to_side(f.host, {f.ref(temp, &f.ax())}, Side::Right, "Right");
    Axes*       tw     = f.ax().twin();
    const float before = temp.width();

    Figure&                   fig  = *f.figures[1];
    const FigureStyleSnapshot snap = capture_figure_style(fig);
    StyleSheet                sheet;
    sheet.line_width  = before + 3.0f;
    sheet.tick_length = 9.0f;
    sheet.grid        = true;
    sheet.minor_grid  = true;
    sheet.minor_ticks = true;
    fig.apply_style(sheet);

    EXPECT_FLOAT_EQ(temp.width(), before + 3.0f);
    EXPECT_FLOAT_EQ(tw->axis_style().tick_length, 9.0f);
    EXPECT_TRUE(tw->minor_ticks_enabled());
    // The host draws the grid; the right axis must not draw a second one.
    EXPECT_TRUE(f.ax().grid_enabled());
    EXPECT_FALSE(tw->grid_enabled());
    EXPECT_FALSE(tw->minor_grid_enabled());

    ASSERT_TRUE(restore_figure_style(snap));
    EXPECT_FLOAT_EQ(temp.width(), before);
    EXPECT_FALSE(tw->minor_ticks_enabled());
    EXPECT_FALSE(tw->grid_enabled());
}
