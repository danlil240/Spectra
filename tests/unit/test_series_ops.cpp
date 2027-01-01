// Undoable series add / remove / move (cut, paste, delete, plot) and the
// selection check that keeps stale entries away from them.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "computed_curves.hpp"
#include "core/computed_from.hpp"
#include "ipc/figure_document.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/input/selection_context.hpp"

using namespace spectra;

namespace
{

// Two figures, removal applied at once (the app defers it to the frame end).
struct Fixture
{
    std::map<FigureId, std::unique_ptr<Figure>> figures;
    UndoManager                                 undo;
    series_ops::Host                            host;

    Fixture()
    {
        figures[1] = std::make_unique<Figure>();
        figures[2] = std::make_unique<Figure>();
        figures[1]->subplot(1, 1, 1);
        figures[2]->subplot(1, 1, 1);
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
        // As the app: structure steps hold figure IDs (a closed figure's do
        // nothing), not pointers.
        OpsUndo::install(undo, OpsUndo::Figures{host.figure_ids, host.figure});
    }

    Axes&               ax(FigureId id) { return *figures[id]->axes_mut()[0]; }
    series_ops::AxesRef ref(FigureId id) { return {id, &ax(id)}; }

    LineSeries& add_line(FigureId id, float y0, float y1, const char* label)
    {
        std::vector<float> x = {0.0f, 1.0f, 2.0f};
        std::vector<float> y = {y0, (y0 + y1) * 0.5f, y1};
        auto&              s = ax(id).line(x, y);
        s.label(label);
        return s;
    }
};

}   // namespace

TEST(SeriesOps, RemoveIsUndoableAndRedoable)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    f.add_line(1, 5.0f, 6.0f, "b");

    EXPECT_EQ(series_ops::remove_series(f.host, {{f.ref(1), &a}}, "Cut series"), 1u);
    ASSERT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "b");
    EXPECT_EQ(f.undo.undo_description(), "Cut series");

    EXPECT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax(1).series().size(), 2u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "a");   // back at its place (X2)

    EXPECT_TRUE(f.undo.redo());
    ASSERT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "b");
}

TEST(SeriesOps, PasteIsUndoableAndFitsEmptyTarget)
{
    Fixture f;
    auto&   a = f.add_line(1, 100.0f, 200.0f, "a");
    // The empty target sits on a stale explicit view.
    f.ax(2).xlim(-1.0, 1.0);
    f.ax(2).ylim(-1.0, 1.0);

    const auto snaps   = std::vector<SeriesSnapshot>{SeriesClipboard::snapshot(a)};
    const auto created = series_ops::add_series(f.host, f.ref(2), snaps, "Paste series");
    ASSERT_EQ(created.size(), 1u);
    ASSERT_EQ(f.ax(2).series().size(), 1u);
    // The pasted data is in view without pressing A.
    EXPECT_LE(f.ax(2).y_limits().min, 100.0);
    EXPECT_GE(f.ax(2).y_limits().max, 200.0);
    EXPECT_GE(f.ax(2).x_limits().max, 2.0);

    EXPECT_TRUE(f.undo.undo());
    EXPECT_TRUE(f.ax(2).series().empty());
    EXPECT_TRUE(f.undo.redo());
    ASSERT_EQ(f.ax(2).series().size(), 1u);
    EXPECT_EQ(f.ax(2).series()[0]->label(), "a");
}

TEST(SeriesOps, SnapshotKeepsOffsets)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    a.x_offset(1.7e9);
    a.y_offset(2.5e6);
    const auto created =
        series_ops::add_series(f.host, f.ref(2), {SeriesClipboard::snapshot(a)}, "Paste series");
    ASSERT_EQ(created.size(), 1u);
    EXPECT_DOUBLE_EQ(created[0]->x_offset(), 1.7e9);
    EXPECT_DOUBLE_EQ(created[0]->y_offset(), 2.5e6);
}

TEST(SeriesOps, CutRefitsAutoFittedSource)
{
    Fixture f;
    f.add_line(1, 20.0f, 23.0f, "temp");
    auto& rpm = f.add_line(1, 0.0f, 3000.0f, "rpm");
    f.ax(1).autoscale_mode(AutoscaleMode::Tight);
    // An explicit view equal to the fit counts as "not zoomed by the user".
    f.ax(1).ylim(0.0, 3000.0);
    f.ax(1).xlim(0.0, 2.0);

    series_ops::remove_series(f.host, {{f.ref(1), &rpm}}, "Cut series");
    EXPECT_DOUBLE_EQ(f.ax(1).y_limits().min, 20.0);
    EXPECT_DOUBLE_EQ(f.ax(1).y_limits().max, 23.0);
}

TEST(SeriesOps, CutKeepsUserZoomedSource)
{
    Fixture f;
    f.add_line(1, 20.0f, 23.0f, "temp");
    auto& rpm = f.add_line(1, 0.0f, 3000.0f, "rpm");
    f.ax(1).ylim(100.0, 200.0);   // user zoom
    series_ops::remove_series(f.host, {{f.ref(1), &rpm}}, "Cut series");
    EXPECT_DOUBLE_EQ(f.ax(1).y_limits().min, 100.0);
    EXPECT_DOUBLE_EQ(f.ax(1).y_limits().max, 200.0);
}

TEST(SeriesOps, MoveBetweenAxesIsOneUndoStep)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    EXPECT_EQ(series_ops::transfer_series(f.host, {{f.ref(1), &a}}, f.ref(2), false, "Move series"),
              1u);
    EXPECT_TRUE(f.ax(1).series().empty());
    ASSERT_EQ(f.ax(2).series().size(), 1u);
    EXPECT_EQ(f.undo.undo_count(), 1u);

    EXPECT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_TRUE(f.ax(2).series().empty());

    EXPECT_TRUE(f.undo.redo());
    EXPECT_TRUE(f.ax(1).series().empty());
    EXPECT_EQ(f.ax(2).series().size(), 1u);
}

// Wherever a result goes, it is computed from the curves it was made of.
TEST(SeriesOps, AComputedCurveKeepsItsInputsWhereTheyCanBeFound)
{
    Fixture f;
    auto&   a     = f.add_line(1, 0.0f, 1.0f, "a");
    Series& twice = test::add_formula(*f.figures[1], f.undo, "a * 2", f.ax(1), a);
    f.add_line(2, 5.0f, 6.0f, "other");
    const std::vector<Figure*> figures{f.figures[1].get(), f.figures[2].get()};
    const auto                 input_of = [&](const Series& s) -> const Series*
    {
        for (const ComputedCurve& c : computed_curves(figures))
            if (c.series == &s)
                return c.target;
        return nullptr;
    };
    const auto transfer = [&](FigureId from, Series& s, FigureId to, bool copy) -> Series&
    {
        series_ops::transfer_series(f.host, {{f.ref(from), &s}}, f.ref(to), copy, "Move");
        return *f.ax(to).series_mut().back();
    };
    ASSERT_EQ(input_of(twice), &a);
    Series& again = transfer(1, twice, 1, true);
    EXPECT_NE(&again, &twice);
    EXPECT_EQ(input_of(again), &a);
    Series& there = transfer(1, twice, 2, true);
    EXPECT_EQ(input_of(there), &a) << there.computed_from();
    Series& moved = transfer(1, twice, 2, false);
    EXPECT_EQ(input_of(moved), &a) << moved.computed_from();
    Series& back = transfer(2, moved, 1, false);
    EXPECT_EQ(input_of(back), &a) << back.computed_from();
    EXPECT_EQ(parse_computed_from(back.computed_from())->figure, 0u);

    // Without the figure of its inputs it is a picture.
    const SeriesSnapshot copied = SeriesClipboard::snapshot(back);
    f.figures.erase(1);
    const auto pasted = series_ops::add_series(f.host, f.ref(2), {copied}, "Paste");
    ASSERT_EQ(pasted.size(), 1u);
    EXPECT_EQ(pasted[0]->computed_from(), "");
    const std::vector<Figure*> left{f.figures[2].get()};
    EXPECT_TRUE(computed_curves(left).empty());
}

TEST(SeriesOps, CopyKeepsTheSource)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    series_ops::transfer_series(f.host, {{f.ref(1), &a}}, f.ref(2), true, "Copy series");
    EXPECT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.ax(2).series().size(), 1u);
    f.undo.undo();
    EXPECT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_TRUE(f.ax(2).series().empty());
}

// Two plots start with the same palette colour: a series moved to the other gets
// one that is free there, and keeps a colour the user gave it.
TEST(SeriesOps, AMovedSeriesGetsAFreeColour)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    auto&   r = f.add_line(1, 0.0f, 1.0f, "red").color(Color{1.0f, 0.0f, 0.0f});
    f.add_line(2, 0.0f, 2.0f, "a");
    f.ax(2).twinx().line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    const auto moved = [&](size_t i) { return f.ax(2).series()[i].get(); };

    series_ops::transfer_series(f.host, {{f.ref(1), &a}, {f.ref(1), &r}}, f.ref(2), false, "Move");
    ASSERT_EQ(f.ax(2).series().size(), 3u);
    EXPECT_EQ(moved(1)->auto_color_index(), 2);   // 0 is the plot's, 1 its right axis'
    EXPECT_EQ(moved(1)->label(), "a");
    EXPECT_FALSE(moved(2)->has_auto_color());
    EXPECT_FLOAT_EQ(moved(2)->color().r, 1.0f);

    ASSERT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax(1).series().size(), 2u);
    EXPECT_EQ(f.ax(1).series()[0]->auto_color_index(), 0);
    ASSERT_TRUE(f.undo.redo());
    ASSERT_EQ(f.ax(2).series().size(), 3u);
    EXPECT_EQ(moved(1)->auto_color_index(), 2);
}

// Pasted into its own plot, a series lies on the original: it gets another colour
// and a number.
TEST(SeriesOps, APastedSeriesDiffersFromItsOriginal)
{
    Fixture    f;
    auto&      a     = f.add_line(1, 0.0f, 1.0f, "a");
    const auto paste = [&](const Series& s) {
        return series_ops::add_series(f.host, f.ref(1), {SeriesClipboard::snapshot(s)}, "Paste")
            .at(0);
    };
    const Series* second = paste(a);
    EXPECT_EQ(second->label(), "a (2)");
    EXPECT_EQ(second->auto_color_index(), 1);
    EXPECT_EQ(paste(*second)->label(), "a (3)");

    auto&         red  = f.add_line(1, 0.0f, 1.0f, "x (m)").color(Color{1.0f, 0.0f, 0.0f});
    const Series* copy = paste(red);
    EXPECT_EQ(copy->label(), "x (m) (2)");
    EXPECT_TRUE(copy->has_auto_color());

    // Cut and pasted back, it is the same series.
    const auto snap = SeriesClipboard::snapshot(red);
    series_ops::remove_series(f.host, {{f.ref(1), &red}}, "Cut");
    const auto back = series_ops::add_series(f.host, f.ref(1), {snap}, "Paste");
    EXPECT_EQ(back.at(0)->label(), "x (m)");
    EXPECT_FLOAT_EQ(back.at(0)->color().r, 1.0f);
}

// Ctrl+V without a selection goes to the plot pressed last, not to the first one.
TEST(SeriesOps, PasteGoesToTheCurrentPlot)
{
    Fixture f;
    Figure& fig    = *f.figures[1];
    Axes&   first  = f.ax(1);
    Axes&   second = fig.subplot(2, 1, 2);
    Axes&   third  = f.ax(2);   // of the other figure

    ui::SelectionContext sel;
    EXPECT_EQ(series_ops::paste_target(fig, sel, {&second, &first}), &second);
    EXPECT_EQ(series_ops::paste_target(fig, sel, {nullptr, &second}), &second);
    EXPECT_EQ(series_ops::paste_target(fig, sel, {&third}), &first);

    auto& a = f.add_line(1, 0.0f, 1.0f, "a");
    sel.select_series(&fig, &first, 0, &a, 0);
    EXPECT_EQ(series_ops::paste_target(fig, sel, {&second}), &first);
    EXPECT_EQ(series_ops::paste_target(*f.figures[2], sel, {}), &third);
}

// Tab and Shift+Tab go through the visible series of all plots, those of the
// right Y axis included.
TEST(SeriesOps, TabReachesEverySeriesOfTheFigure)
{
    Fixture            f;
    Figure&            fig  = *f.figures[1];
    std::vector<float> x    = {0.0f, 1.0f};
    auto&              big  = f.ax(1).line(x, x).label("big");
    auto&              gone = f.ax(1).line(x, x).label("hidden");
    auto&              left = f.ax(1).twinx().line(x, x).label("small");
    Axes&              low  = fig.subplot(2, 1, 2);
    auto&              last = low.line(x, x).label("other plot");
    gone.visible(false);

    const auto next = [&](const Series* s)
    { return series_ops::next_series(fig, s, nullptr, false); };
    const auto back = [&](const Series* s)
    { return series_ops::next_series(fig, s, nullptr, true); };
    EXPECT_EQ(next(&big), &left);
    EXPECT_EQ(next(&left), &last);
    EXPECT_EQ(next(&last), &big);
    EXPECT_EQ(back(&big), &last);
    EXPECT_EQ(back(&last), &left);
    EXPECT_EQ(back(&left), &big);

    // Nothing selected: from the current plot.
    EXPECT_EQ(next(nullptr), &big);
    EXPECT_EQ(series_ops::next_series(fig, nullptr, &low, false), &last);
    EXPECT_EQ(series_ops::next_series(fig, nullptr, &f.ax(1), true), &left);
    EXPECT_EQ(series_ops::next_series(*f.figures[2], nullptr, nullptr, false), nullptr);
}

// Series context menu "Move to > New Subplot Below" (QA S2-05).
TEST(SeriesOps, MoveToNewSubplotAddsARowAndIsOneUndoStep)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    f.add_line(1, 5.0f, 6.0f, "b");

    Axes* made = series_ops::transfer_to_new_subplot(f.host,
                                                     {f.ref(1), &a},
                                                     false,
                                                     "Move series to new subplot");
    ASSERT_NE(made, nullptr);
    ASSERT_EQ(f.figures[1]->axes().size(), 2u);
    EXPECT_EQ(f.figures[1]->axes()[1].get(), made);
    ASSERT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "b");
    ASSERT_EQ(made->series().size(), 1u);
    EXPECT_EQ(made->series()[0]->label(), "a");
    EXPECT_EQ(f.undo.undo_count(), 1u);
    EXPECT_EQ(f.undo.undo_description(), "Move series to new subplot");
    const uint64_t made_node = made->node_id();

    EXPECT_TRUE(f.undo.undo());
    ASSERT_EQ(f.ax(1).series().size(), 2u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "a");
    // X3: the new subplot goes away again.
    EXPECT_EQ(f.figures[1]->axes().size(), 1u);
    EXPECT_EQ(f.figures[1]->grid_rows(), 1);

    // Redo brings the subplot back (made again by node ID) with the series in
    // it.
    EXPECT_TRUE(f.undo.redo());
    ASSERT_EQ(f.figures[1]->axes().size(), 2u);
    made = f.figures[1]->axes_mut()[1].get();
    EXPECT_EQ(made->node_id(), made_node);
    EXPECT_EQ(f.figures[1]->grid_rows(), 2);
    ASSERT_EQ(made->series().size(), 1u);
    EXPECT_EQ(made->series()[0]->label(), "a");
    EXPECT_EQ(f.ax(1).series().size(), 1u);
}

// The new subplot has the x axis of its source: its label, its view and its zoom
// and pan, also after a redo.
TEST(SeriesOps, ANewSubplotIsLinkedInXWithItsSource)
{
    for (const bool copy : {false, true})
    {
        SCOPED_TRACE(copy);
        Fixture f;
        auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
        f.add_line(1, 5.0f, 6.0f, "b");
        f.ax(1).xlabel("time (s)");
        f.ax(1).ylabel("speed (m/s)");
        f.ax(1).xlim(0.5, 1.5);
        // A window sends the new axes to its backend as they are here.
        bool linked  = false;
        f.host.added = [&](AxesBase& owner, Series&, bool, size_t)
        { linked = dynamic_cast<Axes&>(owner).x_shared(); };

        Axes* made = series_ops::transfer_to_new_subplot(f.host, {f.ref(1), &a}, copy, "Move");
        ASSERT_NE(made, nullptr);
        EXPECT_TRUE(linked);
        EXPECT_EQ(made->xlabel(), "time (s)");
        EXPECT_EQ(made->ylabel(), "speed (m/s)");
        EXPECT_EQ(f.undo.undo_count(), 1u);
        for (const Axes* axes : {made, &f.ax(1)})   // the view stays
        {
            EXPECT_DOUBLE_EQ(axes->x_limits().min, 0.5);
            EXPECT_DOUBLE_EQ(axes->x_limits().max, 1.5);
        }
        f.ax(1).xlim(0.25, 0.75);
        EXPECT_DOUBLE_EQ(made->x_limits().min, 0.25);
        made->xlim(1.0, 2.0);
        EXPECT_DOUBLE_EQ(f.ax(1).x_limits().min, 1.0);

        ASSERT_TRUE(f.undo.undo());
        ASSERT_EQ(f.figures[1]->axes().size(), 1u);
        EXPECT_FALSE(f.ax(1).x_shared());
        EXPECT_EQ(f.ax(1).series().size(), 2u);
        f.ax(1).xlim(0.1, 0.9);

        ASSERT_TRUE(f.undo.redo());
        ASSERT_EQ(f.figures[1]->axes().size(), 2u);
        made = f.figures[1]->axes_mut()[1].get();
        EXPECT_DOUBLE_EQ(f.ax(1).x_limits().max, 0.9);
        EXPECT_DOUBLE_EQ(made->x_limits().max, 0.9);
        f.ax(1).xlim(0.25, 0.75);
        EXPECT_DOUBLE_EQ(made->x_limits().min, 0.25);
    }
}

// A view of all the data goes on showing all of it, also of the curve that left.
TEST(SeriesOps, ANewSubplotShowsAllOfItsCurveWhenTheSourceDid)
{
    Fixture f;
    auto&   a = f.ax(1).line(std::vector<float>{0.0f, 10.0f}, std::vector<float>{0.0f, 1.0f});
    f.add_line(1, 5.0f, 6.0f, "b");
    const AxisLimits all = f.ax(1).x_limits();
    f.ax(1).xlim(all.min, all.max);
    Axes* made = series_ops::transfer_to_new_subplot(f.host, {f.ref(1), &a}, false, "Move");
    ASSERT_NE(made, nullptr);
    EXPECT_TRUE(made->x_shared());
    EXPECT_GE(made->x_limits().max, 10.0);
    EXPECT_GE(f.ax(1).x_limits().max, 10.0);
}

// The links the source has are as before after an undo.
TEST(SeriesOps, UndoOfANewSubplotKeepsTheLinksOfItsSource)
{
    for (const bool by_mode : {false, true})
    {
        SCOPED_TRACE(by_mode);
        Fixture f;
        auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
        f.add_line(1, 5.0f, 6.0f, "b");
        Axes& low = f.figures[1]->subplot(2, 1, 2);
        low.line(std::vector<float>{0.0f, 2.0f}, std::vector<float>{0.0f, 1.0f});
        if (by_mode)
            f.figures[1]->share_x(ShareAxes::All);
        else
            low.sharex(f.ax(1));
        f.ax(1).xlim(0.5, 1.5);

        Axes* made = series_ops::transfer_to_new_subplot(f.host, {f.ref(1), &a}, false, "Move");
        ASSERT_NE(made, nullptr);
        EXPECT_EQ(made->shared_x_axes().size(), 2u);
        EXPECT_DOUBLE_EQ(low.x_limits().min, 0.5);
        ASSERT_TRUE(f.undo.undo());
        ASSERT_EQ(f.figures[1]->axes().size(), 2u);
        EXPECT_EQ(f.ax(1).shared_x_axes(), std::vector<Axes*>{f.figures[1]->axes_mut()[1].get()});
        EXPECT_DOUBLE_EQ(f.ax(1).x_limits().min, 0.5);
        ASSERT_TRUE(f.undo.redo());
        ASSERT_EQ(f.figures[1]->axes().size(), 3u);
        EXPECT_EQ(f.ax(1).shared_x_axes().size(), 2u);
    }
}

// A plot of a file has the y label of its first curve, also with more curves on it.
TEST(SeriesOps, ANewSubplotHasNoYLabelOfAnotherCurve)
{
    for (const bool second : {false, true})
    {
        SCOPED_TRACE(second);
        Fixture f;
        auto&   speed   = f.add_line(1, 0.0f, 1.0f, "speed");
        auto&   current = f.add_line(1, 5.0f, 6.0f, "current");
        f.ax(1).ylabel("speed (rpm)");
        Axes* made = series_ops::transfer_to_new_subplot(f.host,
                                                         {f.ref(1), second ? &current : &speed},
                                                         false,
                                                         "Move");
        ASSERT_NE(made, nullptr);
        EXPECT_EQ(made->ylabel(), second ? "" : "speed (rpm)");
    }
}

TEST(SeriesOps, ANewSubplotOfACurveOnTheRightAxisHasTheLabelsOfThatSide)
{
    Fixture f;
    f.figures[1]->subplot(1, 2, 2);   // the plot is not the first one
    Axes& plot = *f.figures[1]->axes_mut()[1];
    plot.line(std::vector<float>{0.0f, 2.0f}, std::vector<float>{0.0f, 1.0f});
    plot.xlabel("time (s)");
    plot.ylabel("left");
    Axes& right = plot.twinx();
    right.ylabel("right");
    auto& s    = right.line(std::vector<float>{0.0f, 2.0f}, std::vector<float>{0.0f, 1.0f});
    Axes* made = series_ops::transfer_to_new_subplot(f.host, {{1, &right}, &s}, false, "Move");
    ASSERT_NE(made, nullptr);
    EXPECT_EQ(made->xlabel(), "time (s)");
    EXPECT_EQ(made->ylabel(), "right");
    plot.xlim(0.5, 1.0);
    EXPECT_DOUBLE_EQ(made->x_limits().min, 0.5);
}

// X3 with the app's deferred removal and shared x axes: undo still takes the
// subplot out, and it leaves no share group pointing at it.  As in the app,
// the undo (ops by node ID) waits for the frame end, after the removals.
TEST(SeriesOps, UndoMoveToNewSubplotWithDeferredRemovalAndSharedX)
{
    Fixture f;
    f.figures[1]->share_x(ShareAxes::All);
    auto& a = f.add_line(1, 0.0f, 1.0f, "a");
    f.add_line(1, 5.0f, 6.0f, "b");
    std::vector<std::pair<AxesBase*, Series*>> pending;
    f.host.remove = [&](AxesBase* owner, Series* series) { pending.emplace_back(owner, series); };
    AxesBase*  detached = nullptr;
    const auto ops      = OpsUndo::install(
        f.undo,
        OpsUndo::Figures{
            f.host.figure_ids,
            f.host.figure,
            [&](FigureId, std::span<const Series* const>, std::span<AxesBase* const> axes)
            {
                if (!axes.empty())
                    detached = axes.front();
            }});
    ops->set_deferred(true);

    Axes* made = series_ops::transfer_to_new_subplot(f.host, {f.ref(1), &a}, false, "Move");
    ASSERT_NE(made, nullptr);
    EXPECT_TRUE(f.ax(1).x_shared());
    EXPECT_TRUE(f.undo.undo());
    EXPECT_TRUE(ops->deferred());   // not before the frame end
    EXPECT_EQ(f.figures[1]->axes().size(), 2u);
    // The deferred removals run on axes that are still alive.
    for (auto& [owner, series] : pending)
    {
        auto& list = owner->series_mut();
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].get() == series)
            {
                owner->remove_series(i);
                break;
            }
    }
    ops->apply_deferred();
    EXPECT_EQ(detached, made);
    EXPECT_EQ(f.figures[1]->axes().size(), 1u);
    EXPECT_FALSE(f.ax(1).x_shared());   // the only subplot left
    ASSERT_EQ(f.ax(1).series().size(), 2u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "a");
}

namespace
{

std::vector<std::string> labels_of(const Axes& ax)
{
    std::vector<std::string> out;
    for (const auto& s : ax.series())
        out.push_back(s->label());
    return out;
}

// The app's host: removal waits for the end of the frame (flush()).
struct DeferredFixture : Fixture
{
    std::vector<std::pair<AxesBase*, Series*>> pending;

    DeferredFixture()
    {
        host.remove = [this](AxesBase* owner, Series* series)
        { pending.emplace_back(owner, series); };
    }
    void flush()
    {
        for (auto& [owner, series] : pending)
        {
            auto& list = owner->series_mut();
            for (size_t i = 0; i < list.size(); ++i)
            {
                if (list[i].get() == series)
                {
                    owner->remove_series(i);
                    break;
                }
            }
        }
        pending.clear();
    }
};

const std::vector<std::string> ABCD = {"a", "b", "c", "d"};

}   // namespace

// X2: undoing a Move / Cut / Delete puts each series back at its old legend
// place, not at the end; whatever order the series were selected in.
TEST(SeriesOps, UndoRestoresLegendOrder)
{
    Fixture f;
    f.add_line(1, 0.0f, 1.0f, "a");
    auto& b = f.add_line(1, 1.0f, 2.0f, "b");
    f.add_line(1, 2.0f, 3.0f, "c");
    auto& d = f.add_line(1, 3.0f, 4.0f, "d");

    series_ops::remove_series(f.host, {{f.ref(1), &d}, {f.ref(1), &b}}, "Delete");
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "c"}));
    f.undo.undo();
    EXPECT_EQ(labels_of(f.ax(1)), ABCD);
    f.undo.redo();
    f.undo.undo();
    EXPECT_EQ(labels_of(f.ax(1)), ABCD);

    Series* a = f.ax(1).series()[0].get();
    series_ops::transfer_series(f.host, {{f.ref(1), a}}, f.ref(2), false, "Move");
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"b", "c", "d"}));
    f.undo.undo();
    EXPECT_EQ(labels_of(f.ax(1)), ABCD);
}

// X2 with the app's deferred removal, for removals and for replacements
// (Plot as ...) of series that are not next to each other.
TEST(SeriesOps, UndoRestoresLegendOrderWithDeferredRemoval)
{
    DeferredFixture f;
    auto&           a = f.add_line(1, 0.0f, 1.0f, "a");
    auto&           b = f.add_line(1, 1.0f, 2.0f, "b");
    auto&           c = f.add_line(1, 2.0f, 3.0f, "c");
    f.add_line(1, 3.0f, 4.0f, "d");

    series_ops::remove_series(f.host, {{f.ref(1), &c}, {f.ref(1), &a}, {f.ref(1), &b}}, "Delete");
    f.flush();
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"d"}));
    f.undo.undo();
    f.flush();
    EXPECT_EQ(labels_of(f.ax(1)), ABCD);

    // Replace b and d by copies named B and D.
    Series* b2 = f.ax(1).series()[1].get();
    Series* d2 = f.ax(1).series()[3].get();
    auto    sb = SeriesClipboard::snapshot(*b2);
    auto    sd = SeriesClipboard::snapshot(*d2);
    sb.label   = "B";
    sd.label   = "D";
    series_ops::replace_series(f.host, {{{f.ref(1), b2}, sb}, {{f.ref(1), d2}, sd}}, "Plot as");
    f.flush();
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "B", "c", "D"}));
    f.undo.undo();
    f.flush();
    EXPECT_EQ(labels_of(f.ax(1)), ABCD);
    f.undo.redo();
    f.flush();
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "B", "c", "D"}));
}

// QA S2-16 / X3: "Plot in New Subplot" from the Data panel.  The subplot
// goes away when nothing was plotted into it, and with the plot's undo.
TEST(SeriesOps, FillNewSubplotIsOneStepAndLeavesNoEmptySubplot)
{
    Fixture f;
    f.add_line(1, 0.0f, 1.0f, "a");
    EXPECT_EQ(
        series_ops::fill_new_subplot(f.host, 1, &f.ax(1), "Plot", [](Axes&) { return false; }),
        nullptr);
    EXPECT_EQ(f.figures[1]->axes().size(), 1u);
    EXPECT_EQ(f.figures[1]->grid_rows(), 1);
    EXPECT_EQ(f.undo.undo_count(), 0u);

    const auto counts = series_ops::count_series(f.host);
    Axes*      made   = series_ops::fill_new_subplot(
        f.host,
        1,
        &f.ax(1),
        "Plot in New Subplot",
        [&](Axes& ax)
        {
            ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{2.0f, 3.0f});
            series_ops::record_added_since(f.host, counts, "Plot");
            return true;
        });
    ASSERT_NE(made, nullptr);
    ASSERT_EQ(f.figures[1]->axes().size(), 2u);
    EXPECT_EQ(made->series().size(), 1u);
    EXPECT_EQ(f.undo.undo_count(), 1u);
    EXPECT_EQ(f.undo.undo_description(), "Plot in New Subplot");
    const uint64_t made_node = made->node_id();

    EXPECT_TRUE(f.undo.undo());
    EXPECT_EQ(f.figures[1]->axes().size(), 1u);
    EXPECT_EQ(f.figures[1]->grid_rows(), 1);
    EXPECT_TRUE(f.undo.redo());
    ASSERT_EQ(f.figures[1]->axes().size(), 2u);
    made = f.figures[1]->axes_mut()[1].get();
    EXPECT_EQ(made->node_id(), made_node);
    EXPECT_EQ(made->series().size(), 1u);
}

TEST(SeriesOps, CopyToNewSubplotKeepsTheSource)
{
    Fixture f;
    auto&   a    = f.add_line(1, 0.0f, 1.0f, "a");
    Axes*   made = series_ops::transfer_to_new_subplot(f.host, {f.ref(1), &a}, true, "Copy");
    ASSERT_NE(made, nullptr);
    EXPECT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(made->series().size(), 1u);

    // A stale ref adds nothing.
    EXPECT_EQ(series_ops::transfer_to_new_subplot(f.host, {f.ref(2), &a}, false, "Move"), nullptr);
    EXPECT_EQ(f.figures[2]->axes().size(), 1u);
}

// Else it goes on showing the old data when its file is read again.
TEST(SeriesOps, AMovedOrCopiedCurveStaysWithItsFile)
{
    const std::string uri = "csv://run.csv?x=t#v";
    for (const bool copy : {false, true})
    {
        Fixture f;
        auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
        a.set_data_binding(uri);
        ASSERT_EQ(series_ops::transfer_series(f.host, {{f.ref(1), &a}}, f.ref(2), copy, "Move"),
                  1u);
        const auto binding = [&] { return f.ax(2).series().at(0)->data_binding(); };
        EXPECT_EQ(binding(), uri);
        ASSERT_TRUE(f.undo.undo());
        ASSERT_EQ(f.ax(1).series().size(), 1u);
        EXPECT_EQ(f.ax(1).series()[0]->data_binding(), uri);
        ASSERT_TRUE(f.undo.redo());
        EXPECT_EQ(binding(), uri);

        Series* now  = f.ax(2).series()[0].get();
        Axes*   made = series_ops::transfer_to_new_subplot(f.host, {f.ref(2), now}, copy, "Move");
        ASSERT_NE(made, nullptr);
        ASSERT_EQ(made->series().size(), 1u);
        EXPECT_EQ(made->series()[0]->data_binding(), uri);
    }
}

TEST(SeriesOps, RecordAddedSinceMakesPlotUndoable)
{
    Fixture f;
    f.add_line(1, 0.0f, 1.0f, "old");
    const auto before = series_ops::count_series(f.host);
    f.add_line(1, 2.0f, 3.0f, "new1");
    f.add_line(2, 2.0f, 3.0f, "new2");
    EXPECT_EQ(series_ops::record_added_since(f.host, before, "Plot CSV columns"), 2u);
    EXPECT_EQ(f.undo.undo_count(), 1u);

    f.undo.undo();
    ASSERT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "old");
    EXPECT_TRUE(f.ax(2).series().empty());

    f.undo.redo();
    EXPECT_EQ(f.ax(1).series().size(), 2u);
    EXPECT_EQ(f.ax(2).series().size(), 1u);
}

// Undoing a cut re-creates the series at a new address; the older "plot"
// step must still remove it when it is undone next.
TEST(SeriesOps, OlderStepFollowsRecreatedSeries)
{
    Fixture    f;
    const auto before = series_ops::count_series(f.host);
    f.add_line(1, 0.0f, 1.0f, "a");
    auto& b = f.add_line(1, 2.0f, 3.0f, "b");
    ASSERT_EQ(series_ops::record_added_since(f.host, before, "Plot"), 2u);
    ASSERT_EQ(series_ops::remove_series(f.host, {{f.ref(1), &b}}, "Cut series"), 1u);
    EXPECT_EQ(f.ax(1).series().size(), 1u);

    f.undo.undo();   // cut
    EXPECT_EQ(f.ax(1).series().size(), 2u);
    f.undo.undo();   // plot
    EXPECT_TRUE(f.ax(1).series().empty());
    f.undo.redo();
    EXPECT_EQ(f.ax(1).series().size(), 2u);
    f.undo.redo();
    ASSERT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.ax(1).series()[0]->label(), "a");
}

TEST(SeriesOps, AddedSeriesRecorderScope)
{
    Fixture f;
    {
        const series_ops::AddedSeriesRecorder rec(f.host, "Plot");
        f.add_line(1, 0.0f, 1.0f, "a");
    }
    EXPECT_EQ(f.undo.undo_description(), "Plot");
    {
        const series_ops::AddedSeriesRecorder rec(f.host, "Nothing");
    }
    EXPECT_EQ(f.undo.undo_count(), 1u);
}

// ─── Stale selections (crash on Ctrl+X, QA 2026-12) ─────────────────────────

TEST(SeriesOps, LiveSelectionDropsStaleEntries)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    auto&   b = f.add_line(1, 2.0f, 3.0f, "b");

    ui::SelectionContext sel;
    sel.add_series(f.figures[1].get(), &f.ax(1), &f.ax(1), 0, &a, 0);
    sel.add_series(f.figures[1].get(), &f.ax(1), &f.ax(1), 0, &b, 1);
    // An entry whose series never belonged to its axes, one with an axes
    // that no figure owns, and a null one: none may be dereferenced.
    Axes       stray_axes;
    LineSeries stray_series;
    sel.selected_series.push_back({&stray_series, &f.ax(1), &f.ax(1), 0, 7});
    sel.selected_series.push_back({&a, &stray_axes, &stray_axes, 3, 0});
    sel.selected_series.push_back({nullptr, nullptr, nullptr, -1, -1});
    // A series that dies before the check: its entry resolves to nothing and
    // is never read.
    auto& d = f.add_line(1, 4.0f, 5.0f, "d");
    sel.selected_series.push_back({&d, &f.ax(1), &f.ax(1), 0, 9});
    f.ax(1).remove_series(2);   // `d` is gone

    const auto live = series_ops::live_selection(f.host, sel);
    ASSERT_EQ(live.size(), 2u);
    EXPECT_EQ(live[0].series, &a);
    EXPECT_EQ(live[1].series, &b);
    EXPECT_EQ(live[0].owner.figure, 1u);
}

TEST(SeriesOps, LiveSelectionAfterSeriesWasRemoved)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    f.add_line(1, 2.0f, 3.0f, "b");

    ui::SelectionContext sel;
    sel.select_series(f.figures[1].get(), &f.ax(1), 0, &a, 0);
    f.ax(1).remove_series(0);   // `a` is gone; the selection still points at it

    EXPECT_TRUE(series_ops::live_selection(f.host, sel).empty());
    // Cutting the stale selection is a no-op, not a crash.
    EXPECT_EQ(series_ops::remove_series(f.host, {{f.ref(1), sel.series}}, "Cut series"), 0u);
    EXPECT_EQ(f.ax(1).series().size(), 1u);
    EXPECT_EQ(f.undo.undo_count(), 0u);
}

TEST(SeriesOps, PruneDropsGoneSeriesAndPromotesLast)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    auto&   b = f.add_line(1, 2.0f, 3.0f, "b");

    ui::SelectionContext sel;
    sel.select_series(f.figures[1].get(), &f.ax(1), 0, &a, 0);
    sel.add_series(f.figures[1].get(), &f.ax(1), &f.ax(1), 0, &b, 1);
    ASSERT_EQ(sel.selected_count(), 2u);

    f.ax(1).remove_series(0);   // `a` is gone; its entry must drop itself
    sel.prune();
    ASSERT_EQ(sel.selected_count(), 1u);
    EXPECT_EQ(sel.type, ui::SelectionType::Series);
    EXPECT_EQ(sel.series.get(), &b);   // the last entry is primary now
    EXPECT_EQ(sel.series_index, 1);
}

TEST(SeriesOps, PruneClearsWhenLastSeriesGone)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");

    ui::SelectionContext sel;
    sel.select_series(f.figures[1].get(), &f.ax(1), 0, &a, 0);
    f.ax(1).remove_series(0);   // `a` is gone
    sel.prune();
    EXPECT_EQ(sel.type, ui::SelectionType::None);
}

TEST(SeriesOps, PruneClearsWhenSelectedAxesDestroyed)
{
    Fixture              f;
    auto                 ax = std::make_unique<Axes>();
    ui::SelectionContext sel;
    sel.select_axes(f.figures[1].get(), ax.get(), 0);
    sel.axes_base = ax.get();
    ax.reset();   // the axes is gone
    sel.prune();
    EXPECT_EQ(sel.type, ui::SelectionType::None);
}

TEST(SeriesOps, IsSelectedByReferenceComparesIds)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");
    auto&   b = f.add_line(1, 2.0f, 3.0f, "b");
    auto&   c = f.add_line(1, 4.0f, 5.0f, "c");

    ui::SelectionContext sel;
    sel.add_series(f.figures[1].get(), &f.ax(1), &f.ax(1), 0, &a, 0);
    sel.add_series(f.figures[1].get(), &f.ax(1), &f.ax(1), 0, &b, 1);

    EXPECT_TRUE(sel.is_selected(a));
    EXPECT_TRUE(sel.is_selected(b));
    EXPECT_FALSE(sel.is_selected(c));
    // The reference overload agrees with the pointer one.
    EXPECT_EQ(sel.is_selected(a), sel.is_selected(&a));
    EXPECT_EQ(sel.is_selected(b), sel.is_selected(&b));
    EXPECT_EQ(sel.is_selected(c), sel.is_selected(&c));
}

TEST(SeriesOps, IsSelectedIgnoresStalePointer)
{
    Fixture f;
    auto&   a = f.add_line(1, 0.0f, 1.0f, "a");

    ui::SelectionContext sel;
    sel.select_series(f.figures[1].get(), &f.ax(1), 0, &a, 0);
    f.ax(1).remove_series(0);   // `a` is gone; only its stale address is passed
    const Series* stale = &a;
    EXPECT_FALSE(sel.is_selected(stale));
}

TEST(SeriesOps, LiveSelectionAfterFigureClosed)
{
    Fixture f;
    auto&   a = f.add_line(2, 0.0f, 1.0f, "a");

    ui::SelectionContext sel;
    sel.select_series(f.figures[2].get(), &f.ax(2), 0, &a, 0);
    const series_ops::AxesRef gone = f.ref(2);
    f.figures.erase(2);

    EXPECT_TRUE(series_ops::live_selection(f.host, sel).empty());
    EXPECT_EQ(series_ops::resolve(f.host, gone), nullptr);
}

TEST(SeriesOps, UndoAfterFigureClosedIsHarmless)
{
    Fixture f;
    auto&   a = f.add_line(2, 0.0f, 1.0f, "a");
    series_ops::remove_series(f.host, {{f.ref(2), &a}}, "Cut series");
    f.figures.erase(2);
    EXPECT_TRUE(f.undo.undo());   // target figure is closed: nothing happens
    EXPECT_TRUE(f.undo.redo());
}

// Every plotted type comes back with its data, its place and the colour bar:
// a deleted heat map or contour used to be gone for good.
TEST(SeriesOps, RemovedHeatmapAndContourComeBack)
{
    const std::vector<float> grid = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    Fixture                  f;
    f.ax(1).heatmap(grid, 3, 2).label("map");
    f.ax(1).contour(grid, 3, 2).label("lines");
    f.ax(1).show_colorbar(true);
    f.ax(1).set_colorbar_label("T (K)");
    const auto before = ipc::encode_figure_doc(*f.figures[1]);

    for (const char* name : {"map", "lines"})
    {
        Series* s = nullptr;
        for (const auto& p : f.ax(1).series())
            if (p->label() == name)
                s = p.get();
        ASSERT_NE(s, nullptr) << name;
        EXPECT_EQ(series_ops::remove_series(f.host, {{f.ref(1), s}}, "Delete series"), 1u) << name;
        ASSERT_EQ(f.ax(1).series().size(), 1u);
        ASSERT_TRUE(f.undo.undo());
        ASSERT_EQ(f.ax(1).series().size(), 2u) << name;
        EXPECT_EQ(ipc::encode_figure_doc(*f.figures[1]), before) << name;
    }
    const auto* map = dynamic_cast<const ImageSeries*>(f.ax(1).series()[0].get());
    ASSERT_NE(map, nullptr);
    EXPECT_EQ(std::vector<float>(map->data().begin(), map->data().end()), grid);
    EXPECT_TRUE(f.ax(1).colorbar_visible());
    EXPECT_EQ(f.ax(1).colorbar_label(), "T (K)");
}

TEST(SeriesOps, TypesWithoutASnapshotAreRemovedButNotTransferred)
{
    // Bars and histograms are supported since S2-38; box plots are not.
    Fixture f;
    auto&   h = f.ax(1).box_plot();
    EXPECT_FALSE(series_ops::can_snapshot(h));
    EXPECT_EQ(series_ops::remove_series(f.host, {{f.ref(1), &h}}, "Remove series"), 1u);
    EXPECT_TRUE(f.ax(1).series().empty());
    ASSERT_TRUE(f.undo.undo());
    EXPECT_EQ(f.ax(1).series().size(), 1u);
}

namespace
{

// The line series of `ax` with this label, or nullptr.  Series are found by
// label: a cross-figure move or an undo re-creates them, so old pointers go
// stale.
LineSeries* by_label(const Axes& ax, const char* label)
{
    for (const auto& s : ax.series())
        if (s->label() == label)
            return dynamic_cast<LineSeries*>(s.get());
    return nullptr;
}

}   // namespace

// A move between figures undoes under the app's deferred structure flips:
// the undo queues, and the figures change only at the frame end.
TEST(SeriesOps, MoveBetweenFiguresUndoesUnderDeferredOpsUndo)
{
    Fixture f;
    auto    ops = OpsUndo::install(f.undo, OpsUndo::Figures{f.host.figure_ids, f.host.figure});
    ops->set_deferred(true);

    f.add_line(1, 1.0f, 3.0f, "a");   // y = {1, 2, 3}
    f.add_line(1, 5.0f, 6.0f, "b");

    Series* a = by_label(f.ax(1), "a");
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(series_ops::transfer_series(f.host, {{f.ref(1), a}}, f.ref(2), false, "Move series"),
              1u);
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"b"}));
    LineSeries* moved = by_label(f.ax(2), "a");
    ASSERT_NE(moved, nullptr);
    EXPECT_FLOAT_EQ(moved->y_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(moved->y_data()[1], 2.0f);
    EXPECT_FLOAT_EQ(moved->y_data()[2], 3.0f);

    // The undo queues the flip; the figures change only at the frame end.
    EXPECT_TRUE(f.undo.undo());
    EXPECT_EQ(f.ax(2).series().size(), 1u);
    ops->apply_deferred();
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "b"}));
    LineSeries* a2 = by_label(f.ax(1), "a");   // made again: find it by label
    ASSERT_NE(a2, nullptr);
    EXPECT_FLOAT_EQ(a2->y_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(a2->y_data()[1], 2.0f);
    EXPECT_FLOAT_EQ(a2->y_data()[2], 3.0f);
    EXPECT_TRUE(f.ax(2).series().empty());

    // Redo: back to the moved state.
    EXPECT_TRUE(f.undo.redo());
    ops->apply_deferred();
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"b"}));
    moved = by_label(f.ax(2), "a");
    ASSERT_NE(moved, nullptr);
    EXPECT_FLOAT_EQ(moved->y_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(moved->y_data()[1], 2.0f);
    EXPECT_FLOAT_EQ(moved->y_data()[2], 3.0f);
}

// Removing a series undoes at its legend place, with its samples.
TEST(SeriesOps, RemoveSeriesUndoesAtItsIndexWithSamples)
{
    Fixture f;
    f.add_line(1, 0.0f, 1.0f, "a");   // y = {0, 0.5, 1}
    f.add_line(1, 2.0f, 4.0f, "b");   // y = {2, 3, 4}
    f.add_line(1, 6.0f, 8.0f, "c");   // y = {6, 7, 8}

    LineSeries* b = by_label(f.ax(1), "b");
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(series_ops::remove_series(f.host, {{f.ref(1), b}}, "Delete b"), 1u);
    ASSERT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "c"}));

    EXPECT_TRUE(f.undo.undo());
    ASSERT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "b", "c"}));
    LineSeries* b2 = by_label(f.ax(1), "b");
    ASSERT_NE(b2, nullptr);
    EXPECT_FLOAT_EQ(b2->y_data()[0], 2.0f);
    EXPECT_FLOAT_EQ(b2->y_data()[1], 3.0f);
    EXPECT_FLOAT_EQ(b2->y_data()[2], 4.0f);

    EXPECT_TRUE(f.undo.redo());
    EXPECT_EQ(labels_of(f.ax(1)), (std::vector<std::string>{"a", "c"}));
}

// Showing / hiding series (legend click, context menu) is one undoable step;
// an auto-fitted view stays fitted, and undo brings the limits back.
TEST(SeriesOps, ChangeVisibilityIsUndoableAndRefits)
{
    Fixture f;
    f.add_line(1, 0.0f, 1.0f, "a");                           // y = {0, 0.5, 1}
    LineSeries&  b        = f.add_line(1, 5.0f, 6.0f, "b");   // y = {5, 5.5, 6}
    const double both_max = f.ax(1).y_limits().max;
    ASSERT_GE(both_max, 5.0);

    EXPECT_TRUE(series_ops::change_visibility(f.host,
                                              &f.ax(1),
                                              "Hide series",
                                              [&]() { b.visible(false); }));
    EXPECT_FALSE(b.visible());
    EXPECT_EQ(f.undo.undo_count(), 1u);
    EXPECT_EQ(f.undo.undo_description(), "Hide series");
    // The auto-fitted view refits to the series left visible.
    EXPECT_LT(f.ax(1).y_limits().max, both_max);

    EXPECT_TRUE(f.undo.undo());
    EXPECT_TRUE(b.visible());
    EXPECT_GE(f.ax(1).y_limits().max, 5.0);

    EXPECT_TRUE(f.undo.redo());
    EXPECT_FALSE(b.visible());
    // Redo re-applies the step: the view refits to what stays visible.
    EXPECT_LT(f.ax(1).y_limits().max, both_max);
}

// An owner in no open figure: the change still runs, no step is pushed.
TEST(SeriesOps, ChangeVisibilityWithoutFigureRunsAndPushesNoStep)
{
    Fixture            f;
    Axes               standalone;
    std::vector<float> x = {0.0f, 1.0f, 2.0f};
    std::vector<float> y = {0.0f, 0.5f, 1.0f};
    LineSeries&        s = standalone.line(x, y);

    EXPECT_FALSE(series_ops::change_visibility(f.host,
                                               &standalone,
                                               "Hide series",
                                               [&]() { s.visible(false); }));
    EXPECT_FALSE(s.visible());
    EXPECT_EQ(f.undo.undo_count(), 0u);
}
