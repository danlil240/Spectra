// The in-process app's undo steps as operations (OpsUndo): a property edit
// pushed to the UndoManager becomes a step of ops by node ID, which reaches a
// series made again with the same ID and does nothing once its figure is
// closed; a plugin's action, one with no document change, one that asks to
// and one that changed structure keep their callbacks.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <memory>
#include <string>
#include <vector>

#include "ui/commands/ops_undo.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/commands/undoable_property.hpp"

using namespace spectra;

namespace
{

const std::vector<float> XS{0.f, 1.f, 2.f};
const std::vector<float> YS{1.f, 2.f, 3.f};

// A figure in a registry with one axes (limits 0..10, title "T0") and two
// line series, and an UndoManager with OpsUndo as its push hook.  The hook
// also notes whether the last action pushed became ops.
struct Fixture
{
    FigureRegistry           registry;
    std::vector<FigureId>    ids;
    Axes*                    ax = nullptr;
    std::shared_ptr<OpsUndo> undo;
    UndoManager              mgr;
    bool                     last_by_ops = false;

    Fixture()
    {
        auto fig = std::make_unique<Figure>();
        ax       = &fig->subplot(1, 1, 1);
        ax->line(XS, YS);
        ax->line(XS, YS);
        ax->xlim(0.0, 10.0);
        ax->ylim(0.0, 10.0);
        ax->title("T0");
        ids.push_back(registry.register_figure(std::move(fig)));
        undo = std::make_shared<OpsUndo>(OpsUndo::Figures{[this] { return ids; },
                                                          [this](FigureId id)
                                                          { return registry.get(id); }});
        mgr.set_push_hook(
            [this](UndoAction& a)
            {
                undo->pushed(a);
                last_by_ops = a.by_ops;
            });
    }

    Series* series(size_t i) const { return ax->series()[i].get(); }
};

void expect_color(const Color& got, const Color& want)
{
    EXPECT_FLOAT_EQ(got.r, want.r);
    EXPECT_FLOAT_EQ(got.g, want.g);
    EXPECT_FLOAT_EQ(got.b, want.b);
}

void expect_xlim(const Axes& ax, double lo, double hi)
{
    const AxisLimits x = ax.x_limits();
    EXPECT_DOUBLE_EQ(x.min, lo);
    EXPECT_DOUBLE_EQ(x.max, hi);
}

// Pushes an action whose callbacks set @p called.
void push_tracked(UndoManager& mgr, bool& called, const void* owner = nullptr, bool keep = false)
{
    UndoAction a;
    a.description    = "edit";
    a.undo_fn        = [&called]() { called = true; };
    a.redo_fn        = [&called]() { called = true; };
    a.owner          = owner;
    a.keep_callbacks = keep;
    mgr.push(std::move(a));
}

}   // namespace

// 1. The undoable_property helpers become ops; undo and redo restore.
TEST(OpsUndo, PropertyHelpersUndoAndRedoByOps)
{
    Fixture     app;
    Series*     s   = app.series(0);
    const Color old = s->color();
    const Color red{1.f, 0.f, 0.f};

    undoable_set_series_color(&app.mgr, *s, red);
    EXPECT_TRUE(app.last_by_ops);
    undoable_xlim(&app.mgr, *app.ax, 2.f, 5.f);
    EXPECT_TRUE(app.last_by_ops);
    undoable_set_title(&app.mgr, *app.ax, "New");
    EXPECT_TRUE(app.last_by_ops);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
    ASSERT_TRUE(app.mgr.undo());
    expect_xlim(*app.ax, 0.0, 10.0);
    ASSERT_TRUE(app.mgr.undo());
    expect_color(s->color(), old);

    ASSERT_TRUE(app.mgr.redo());
    expect_color(s->color(), red);
    ASSERT_TRUE(app.mgr.redo());
    expect_xlim(*app.ax, 2.0, 5.0);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.ax->title(), "New");
}

// 2. A series removed and made again with the same node ID (cut, then undo):
// undo reaches the new object by ID, not the freed one.
TEST(OpsUndo, UndoReachesSeriesMadeAgainWithSameId)
{
    Fixture     app;
    Series*     s   = app.series(0);
    const Color old = s->color();
    const Color red{1.f, 0.f, 0.f};
    undoable_set_series_color(&app.mgr, *s, red);
    ASSERT_TRUE(app.last_by_ops);

    const uint64_t id = s->node_id();
    ASSERT_NE(id, 0u);
    ASSERT_TRUE(app.ax->remove_series(0));   // frees s
    auto fresh = std::make_unique<LineSeries>(XS, YS);
    fresh->set_node_id(id);
    fresh->set_color(red);
    Series& again = app.ax->adopt_series(std::move(fresh));

    ASSERT_TRUE(app.mgr.undo());
    expect_color(again.color(), old);
}

// 3. A plugin's action (an owner that is no figure) keeps its callbacks.
TEST(OpsUndo, PluginActionKeepsCallbacks)
{
    Fixture app;
    int     plugin = 0;
    bool    called = false;
    app.ax->title("Plugin");
    push_tracked(app.mgr, called, &plugin);
    EXPECT_FALSE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(called);
}

// 4. An action that changed nothing in the document (the theme) keeps them.
TEST(OpsUndo, ActionWithoutDocumentChangeKeepsCallbacks)
{
    Fixture app;
    bool    called = false;
    push_tracked(app.mgr, called);
    EXPECT_FALSE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(called);
}

// 5. keep_callbacks keeps them, also with a document change.
TEST(OpsUndo, KeepCallbacksIsHonoured)
{
    Fixture app;
    bool    called = false;
    app.ax->title("Kept");
    push_tracked(app.mgr, called, nullptr, true);
    EXPECT_FALSE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(called);
}

// A kept action's undo is no edit of the user's: the next step does not
// undo it again (the baselines follow the callbacks).
TEST(OpsUndo, KeptUndoIsNotPartOfTheNextStep)
{
    Fixture app;
    Axes*   ax = app.ax;
    ax->title("A");
    app.mgr.push(
        UndoAction::kept("retitle", [ax]() { ax->title("T0"); }, [ax]() { ax->title("A"); }));
    ASSERT_FALSE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax->title(), "T0");

    undoable_xlim(&app.mgr, *ax, 2.f, 5.f);
    ASSERT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    expect_xlim(*ax, 0.0, 10.0);
    EXPECT_EQ(ax->title(), "T0");
}

// 6. A structure change keeps the callbacks of that step; later ones convert.
TEST(OpsUndo, StructureChangeKeepsCallbacksForThatStep)
{
    Fixture app;
    app.ax->line(XS, YS);   // a series added without a push
    undoable_set_title(&app.mgr, *app.ax, "New");
    EXPECT_FALSE(app.last_by_ops);
    undoable_xlim(&app.mgr, *app.ax, 2.f, 5.f);
    EXPECT_TRUE(app.last_by_ops);

    ASSERT_TRUE(app.mgr.undo());
    expect_xlim(*app.ax, 0.0, 10.0);
    EXPECT_EQ(app.ax->series().size(), 3u);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
}

// 7. The step of a closed figure does nothing.
TEST(OpsUndo, StepOfClosedFigureDoesNothing)
{
    Fixture app;
    undoable_set_title(&app.mgr, *app.ax, "New");
    ASSERT_TRUE(app.last_by_ops);
    app.registry.unregister_figure(app.ids[0]);
    app.ax = nullptr;
    EXPECT_TRUE(app.mgr.undo());
    EXPECT_TRUE(app.mgr.redo());
}

// 8. A group of two helper pushes undoes as one.
TEST(OpsUndo, GroupUndoesAsOne)
{
    Fixture app;
    app.mgr.begin_group("both");
    undoable_set_title(&app.mgr, *app.ax, "New");
    undoable_xlim(&app.mgr, *app.ax, 2.f, 5.f);
    app.mgr.end_group();
    EXPECT_EQ(app.mgr.undo_count(), 1u);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
    expect_xlim(*app.ax, 0.0, 10.0);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.ax->title(), "New");
    expect_xlim(*app.ax, 2.0, 5.0);
}

// 9. A change over several frames without its own push, then a push: undo
// goes back to the state before both.
TEST(OpsUndo, UnpushedChangeJoinsTheNextStep)
{
    Fixture app;
    app.ax->title("Mid");   // a drag, say: no push of its own
    undoable_xlim(&app.mgr, *app.ax, 2.f, 5.f);
    ASSERT_TRUE(app.last_by_ops);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
    expect_xlim(*app.ax, 0.0, 10.0);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.ax->title(), "Mid");
    expect_xlim(*app.ax, 2.0, 5.0);
}
