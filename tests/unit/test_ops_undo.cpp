// The in-process app's undo steps as operations (OpsUndo): a property edit
// made with edit() (ui/commands/doc_edit.hpp, as the undoable_property
// helpers do) becomes a step of ops by node ID that holds exactly the edit's
// own change: it reaches a series made again with the same node ID, does
// nothing once its figure is closed, and leaves alone what changed without a
// push.  Any other action keeps its callbacks, and no figure is read for it.
// Without an edit hook (headless use) the step flips the ops by pointer.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/event_bus.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/style.hpp>
#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ui/commands/doc_edit.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/commands/undoable_property.hpp"
#include "ui/overlay/inspector_undo.hpp"
#include "ui/workspace/document_tracker.hpp"

using namespace spectra;

namespace
{

const std::vector<float> XS{0.f, 1.f, 2.f};
const std::vector<float> YS{1.f, 2.f, 3.f};

// A figure with one axes (limits 0..10 unless autoscaled, title "T0") and two
// line series.
std::unique_ptr<Figure> make_figure(bool autoscaled = false)
{
    auto  fig = std::make_unique<Figure>();
    Axes& ax  = fig->subplot(1, 1, 1);
    ax.line(XS, YS);
    ax.line(XS, YS);
    if (!autoscaled)
    {
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
    }
    ax.title("T0");
    return fig;
}

// A window: figures in a registry, and an UndoManager with OpsUndo as its
// edit hook.  A push hook notes whether the last action pushed is ops; the
// figure lookups count their calls.
struct Fixture
{
    FigureRegistry           registry;
    std::vector<FigureId>    ids;
    Axes*                    ax = nullptr;
    std::shared_ptr<OpsUndo> undo;
    UndoManager              mgr;
    bool                     last_by_ops = false;
    int                      lookups     = 0;

    explicit Fixture(bool autoscaled = false)
    {
        auto fig = make_figure(autoscaled);
        ax       = fig->axes_mut()[0].get();
        ids.push_back(registry.register_figure(std::move(fig)));
        undo = std::make_shared<OpsUndo>(OpsUndo::Figures{[this]
                                                          {
                                                              ++lookups;
                                                              return ids;
                                                          },
                                                          [this](FigureId id)
                                                          {
                                                              ++lookups;
                                                              return registry.get(id);
                                                          }});
        mgr.set_edit_hook([this](const DocEdit& e, UndoAction& a) { return undo->edited(e, a); });
        mgr.set_push_hook([this](UndoAction& a) { last_by_ops = a.by_ops; });
    }

    Series* series(size_t i) const { return ax->series()[i].get(); }
    Figure& fig() { return *registry.get(ids[0]); }
};

// The same, installed through OpsUndo::install(): the manager's wait check is
// OpsUndo's deferred() (no undo or redo while flips wait), and the dropped
// callback records what every flip took out (the series by their old address,
// the axes).
struct Installed
{
    struct Drop
    {
        FigureId                   id = 0;
        std::vector<const Series*> series;
        std::vector<AxesBase*>     axes;
    };

    FigureRegistry           registry;
    std::vector<FigureId>    ids;
    Axes*                    ax = nullptr;
    std::shared_ptr<OpsUndo> undo;
    UndoManager              mgr;
    std::vector<Drop>        drops;

    explicit Installed()
    {
        auto fig = make_figure();
        ax       = fig->axes_mut()[0].get();
        ids.push_back(registry.register_figure(std::move(fig)));
        undo = OpsUndo::install(mgr,
                                OpsUndo::Figures{[this] { return ids; },
                                                 [this](FigureId id) { return registry.get(id); },
                                                 [this](FigureId                       id,
                                                        std::span<const Series* const> series,
                                                        std::span<AxesBase* const>     axes)
                                                 {
                                                     Drop d;
                                                     d.id = id;
                                                     for (const Series* s : series)
                                                         d.series.push_back(s);
                                                     for (AxesBase* a : axes)
                                                         d.axes.push_back(a);
                                                     drops.push_back(std::move(d));
                                                 }});
    }

    Series* series(size_t i) const { return ax->series()[i].get(); }
    Figure& fig() { return *registry.get(ids[0]); }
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
void push_tracked(UndoManager& mgr, bool& called, const void* owner = nullptr)
{
    UndoAction a;
    a.description = "edit";
    a.undo_fn     = [&called]() { called = true; };
    a.redo_fn     = [&called]() { called = true; };
    a.owner       = owner;
    mgr.push(std::move(a));
}

}   // namespace

// The undoable_property helpers become ops; undo and redo restore.
TEST(OpsUndo, PropertyHelpersUndoAndRedoByOps)
{
    Fixture     app;
    Series*     s   = app.series(0);
    const Color old = s->color();
    const Color red{1.f, 0.f, 0.f};

    undoable_set_series_color(&app.mgr, app.fig(), *s, red);
    EXPECT_TRUE(app.last_by_ops);
    expect_color(s->color(), red);   // the push leaves the edit in place
    undoable_xlim(&app.mgr, app.fig(), *app.ax, 2.f, 5.f);
    EXPECT_TRUE(app.last_by_ops);
    expect_xlim(*app.ax, 2.0, 5.0);
    undoable_set_title(&app.mgr, app.fig(), *app.ax, "New");
    EXPECT_TRUE(app.last_by_ops);
    EXPECT_EQ(app.ax->title(), "New");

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

    // And undo again after the redo.
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
}

// A series removed and made again with the same node ID (cut, then undo):
// undo reaches the new object by ID, not the freed one.
TEST(OpsUndo, UndoReachesSeriesMadeAgainWithSameId)
{
    Fixture     app;
    Series*     s   = app.series(0);
    const Color old = s->color();
    const Color red{1.f, 0.f, 0.f};
    undoable_set_series_color(&app.mgr, app.fig(), *s, red);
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

// An action that does not opt in (a plugin's) keeps its callbacks, and no
// figure is looked up for it: it may come from another thread.
TEST(OpsUndo, ActionNotOptedInReadsNoFigure)
{
    Fixture app;
    int     plugin = 0;
    bool    called = false;
    app.ax->title("Plugin");
    app.lookups = 0;
    push_tracked(app.mgr, called, &plugin);
    EXPECT_FALSE(app.last_by_ops);
    EXPECT_EQ(app.lookups, 0);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(called);
}

// An action that does not opt in (the theme), pushed while a figure drifted
// (limits changed without a push), keeps its callbacks; undo leaves the
// drift alone.
TEST(OpsUndo, ActionNotOptedInLeavesDriftAlone)
{
    Fixture app;
    bool    called = false;
    app.ax->xlim(3.0, 4.0);   // auto-zoom, say
    push_tracked(app.mgr, called);
    EXPECT_FALSE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(called);
    expect_xlim(*app.ax, 3.0, 4.0);
}

// A change without a push of its own, then an opted-in colour change: undo
// restores the colour and leaves the drifted limits alone.
TEST(OpsUndo, DriftDoesNotEnterTheStep)
{
    Fixture     app;
    Series*     s   = app.series(0);
    const Color old = s->color();
    app.ax->xlim(3.0, 4.0);   // a drag, say: no push of its own
    undoable_set_series_color(&app.mgr, app.fig(), *s, Color{1.f, 0.f, 0.f});
    ASSERT_TRUE(app.last_by_ops);

    app.ax->xlim(6.0, 7.0);   // and more drift after it
    ASSERT_TRUE(app.mgr.undo());
    expect_color(s->color(), old);
    expect_xlim(*app.ax, 6.0, 7.0);
}

// An edit whose change also changes structure (a programming error, logged):
// the step holds only the property changes of the nodes that were there, so
// its undo leaves the new series alone.
TEST(OpsUndo, StructureChangeInAnEditUndoesOnlyProperties)
{
    Fixture app;
    Axes*   ax = app.ax;
    EXPECT_TRUE(edit(&app.mgr,
                     app.fig(),
                     "add and retitle",
                     [ax]
                     {
                         ax->line(XS, YS);
                         ax->title("New");
                     }));
    EXPECT_TRUE(app.last_by_ops);
    EXPECT_EQ(ax->series().size(), 3u);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax->title(), "T0");
    EXPECT_EQ(ax->series().size(), 3u);
}

// A gesture recorded at its end from the document at its first write (a
// slider dragged across frames): one step, from the start to the end value.
TEST(OpsUndo, RecordEditMakesOneStepOfAGesture)
{
    Fixture              app;
    Axes*                ax     = app.ax;
    const size_t         steps  = app.mgr.undo_count();
    std::vector<uint8_t> before = ipc::encode_figure_doc(app.fig());
    ax->title("A");
    ax->title("B");
    EXPECT_TRUE(record_edit(&app.mgr, app.fig(), std::move(before), "retitle"));
    EXPECT_TRUE(app.last_by_ops);
    EXPECT_EQ(app.mgr.undo_count(), steps + 1);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax->title(), "T0");
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(ax->title(), "B");
    // Nothing to compare with, or nothing changed: no step.
    EXPECT_FALSE(record_edit(&app.mgr, app.fig(), {}, "empty"));
    EXPECT_FALSE(record_edit(&app.mgr, app.fig(), ipc::encode_figure_doc(app.fig()), "same"));
    EXPECT_EQ(app.mgr.undo_count(), steps + 1);
}

// A change that is not the gesture's own (another window's ops applied
// between two of its writes) stays out of its step when the gesture names the
// properties it wrote, as the inspector does.
TEST(OpsUndo, RecordEditKeepsOnlyTheGesturesOwnProperties)
{
    Fixture              app;
    Axes*                ax     = app.ax;
    const std::string    label0 = ax->xlabel();
    std::vector<uint8_t> before = ipc::encode_figure_doc(app.fig());
    PropKeys             touched;
    const auto           write = [&](const char* title)
    {
        const std::vector<uint8_t> pre = ipc::encode_figure_doc(app.fig());
        ax->title(title);
        std::vector<ipc::SeriesOp> wrote;
        ASSERT_TRUE(ipc::property_ops(app.fig(), pre, wrote));
        add_prop_keys(wrote, touched);
    };
    write("A");
    ax->xlabel("remote");   // not the gesture's
    write("B");
    ASSERT_TRUE(record_edit(&app.mgr, app.fig(), std::move(before), "retitle", nullptr, &touched));
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax->title(), "T0");
    EXPECT_EQ(ax->xlabel(), "remote");
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(ax->title(), "B");
    EXPECT_EQ(ax->xlabel(), "remote");
    EXPECT_NE(label0, "remote");
    // Only foreign changes: no step.
    const size_t steps = app.mgr.undo_count();
    PropKeys     none;
    before = ipc::encode_figure_doc(app.fig());
    ax->xlabel("remote 2");
    EXPECT_FALSE(record_edit(&app.mgr, app.fig(), std::move(before), "none", nullptr, &none));
    EXPECT_EQ(app.mgr.undo_count(), steps);
}

// A series added without a push is no change of the next edit's: that edit
// still becomes ops, and its undo keeps the series.
TEST(OpsUndo, StructureDriftDoesNotStopConversion)
{
    Fixture app;
    app.ax->line(XS, YS);
    undoable_set_title(&app.mgr, app.fig(), *app.ax, "New");
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
    EXPECT_EQ(app.ax->series().size(), 3u);
}

// A figure added to the window right before an edit of it converts.
TEST(OpsUndo, FigureAddedBeforeTheEditConverts)
{
    Fixture        app;
    const FigureId id = app.registry.register_figure(make_figure());
    app.ids.push_back(id);
    Axes& ax = *app.registry.get(id)->axes_mut()[0];

    undoable_set_title(&app.mgr, *app.registry.get(id), ax, "Second");
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax.title(), "T0");
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(ax.title(), "Second");
}

// Undoing a figure property keeps the links made with Axes::sharex(): the
// figure's share modes did not change, so they are not applied again (which
// would unshare every axes).
TEST(OpsUndo, FigureUndoKeepsManualShares)
{
    Fixture app;
    auto    fig = std::make_unique<Figure>();
    Axes&   a   = fig->subplot(1, 2, 1);
    Axes&   b   = fig->subplot(1, 2, 2);
    a.line(XS, YS);
    b.line(XS, YS);
    a.sharex(b);
    Figure& f = *fig;
    app.ids.push_back(app.registry.register_figure(std::move(fig)));

    undoable_toggle_legend(&app.mgr, f);
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(a.x_shared());
    EXPECT_TRUE(b.x_shared());
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_TRUE(a.x_shared());
}

// Undoing a figure property keeps a customised style sheet (the settings'
// plot defaults are a copy named "default"): the name did not change, so the
// built-in sheet of that name does not replace it.
TEST(OpsUndo, FigureUndoKeepsCustomStyleSheet)
{
    Fixture    app;
    Figure&    f = *app.registry.get(app.ids[0]);
    StyleSheet sheet;
    sheet.name       = "default";
    sheet.line_width = 7.5f;
    f.set_style_sheet(sheet);

    undoable_toggle_legend(&app.mgr, f);
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    ASSERT_TRUE(f.style_sheet().has_value());
    EXPECT_FLOAT_EQ(f.style_sheet()->line_width, 7.5f);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_FLOAT_EQ(f.style_sheet()->line_width, 7.5f);
}

// The step of a closed figure does nothing.
TEST(OpsUndo, StepOfClosedFigureDoesNothing)
{
    Fixture app;
    undoable_set_title(&app.mgr, app.fig(), *app.ax, "New");
    ASSERT_TRUE(app.last_by_ops);
    app.registry.unregister_figure(app.ids[0]);
    app.ax = nullptr;
    EXPECT_TRUE(app.mgr.undo());
    EXPECT_TRUE(app.mgr.redo());
}

// A group of two helper pushes undoes as one.
TEST(OpsUndo, GroupUndoesAsOne)
{
    Fixture app;
    app.mgr.begin_group("both");
    undoable_set_title(&app.mgr, app.fig(), *app.ax, "New");
    undoable_xlim(&app.mgr, app.fig(), *app.ax, 2.f, 5.f);
    app.mgr.end_group();
    EXPECT_EQ(app.mgr.undo_count(), 1u);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->title(), "T0");
    expect_xlim(*app.ax, 0.0, 10.0);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.ax->title(), "New");
    expect_xlim(*app.ax, 2.0, 5.0);
}

// Limits set on an autoscaled axes: undo gives the axes back as it was
// before the edit (no explicit limits, its autoscale mode), which the
// callbacks this replaced did not (they fixed the autoscaled limits).
TEST(OpsUndo, ExplicitLimitsUndoToTheAutoscaledAxes)
{
    Fixture                         app(true);
    const AxisLimits                x0    = app.ax->x_limits();
    const std::optional<AxisLimits> fixed = app.ax->explicit_xlim();
    const AutoscaleMode             mode  = app.ax->get_autoscale_mode();
    undoable_xlim(&app.mgr, app.fig(), *app.ax, 2.f, 5.f);
    ASSERT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());

    expect_xlim(*app.ax, x0.min, x0.max);
    EXPECT_EQ(app.ax->explicit_xlim().has_value(), fixed.has_value());
    EXPECT_EQ(app.ax->get_autoscale_mode(), mode);
    ASSERT_TRUE(app.mgr.redo());
    expect_xlim(*app.ax, 2.0, 5.0);
}

// Reset view is one edit: the push leaves the figure as auto_fit() did, and
// its ops hold the autoscale state, so undo gives back the fixed limits and
// redo the autoscaled axes (the callbacks this replaced fixed the fitted
// limits on redo).
TEST(OpsUndo, ResetViewIsOpsAndLeavesTheFigure)
{
    Fixture                         app;
    const std::optional<AxisLimits> fixed0 = app.ax->explicit_xlim();
    const AutoscaleMode             mode0  = app.ax->get_autoscale_mode();
    undoable_reset_view(&app.mgr, *app.registry.get(app.ids[0]));
    EXPECT_TRUE(app.last_by_ops);

    auto        ref    = make_figure();
    Axes&       ref_ax = *ref->axes_mut()[0];
    UndoManager plain;
    undoable_reset_view(&plain, *ref);

    ASSERT_EQ(app.ax->explicit_xlim().has_value(), ref_ax.explicit_xlim().has_value());
    expect_xlim(*app.ax, ref_ax.x_limits().min, ref_ax.x_limits().max);
    EXPECT_EQ(app.ax->get_autoscale_mode(), ref_ax.get_autoscale_mode());

    ASSERT_TRUE(app.mgr.undo());
    expect_xlim(*app.ax, 0.0, 10.0);
    EXPECT_EQ(app.ax->explicit_xlim().has_value(), fixed0.has_value());
    EXPECT_EQ(app.ax->get_autoscale_mode(), mode0);
    ASSERT_TRUE(app.mgr.redo());
    expect_xlim(*app.ax, ref_ax.x_limits().min, ref_ax.x_limits().max);
    EXPECT_EQ(app.ax->explicit_xlim().has_value(), ref_ax.explicit_xlim().has_value());
    EXPECT_EQ(app.ax->get_autoscale_mode(), ref_ax.get_autoscale_mode());
}

// An edit that changes nothing pushes nothing; one without a manager still
// makes its change.
TEST(OpsUndo, EditWithoutAChangePushesNothing)
{
    Fixture app;
    Axes*   ax = app.ax;
    EXPECT_FALSE(edit(&app.mgr, app.fig(), "retitle", [ax] { ax->title("T0"); }));
    EXPECT_EQ(app.mgr.undo_count(), 0u);
    EXPECT_FALSE(edit(nullptr, app.fig(), "retitle", [ax] { ax->title("New"); }));
    EXPECT_EQ(ax->title(), "New");
    EXPECT_EQ(app.mgr.undo_count(), 0u);
}

// Without an edit hook (headless use) the step flips the ops on the figure by
// pointer, and is no step by ops.
TEST(OpsUndo, NoHookUndoesOnTheFigure)
{
    auto        fig = make_figure();
    Axes&       ax  = *fig->axes_mut()[0];
    Series&     s   = *ax.series()[0];
    const Color old = s.color();
    UndoManager plain;
    bool        by_ops = true;
    plain.set_push_hook([&by_ops](UndoAction& a) { by_ops = a.by_ops; });

    undoable_set_series_color(&plain, *fig, s, Color{1.f, 0.f, 0.f});
    EXPECT_FALSE(by_ops);
    undoable_xlim(&plain, *fig, ax, 2.f, 5.f);
    ASSERT_EQ(plain.undo_count(), 2u);

    ASSERT_TRUE(plain.undo());
    expect_xlim(ax, 0.0, 10.0);
    ASSERT_TRUE(plain.undo());
    expect_color(s.color(), old);
    ASSERT_TRUE(plain.redo());
    expect_color(s.color(), Color{1.f, 0.f, 0.f});
    ASSERT_TRUE(plain.redo());
    expect_xlim(ax, 2.0, 5.0);
    ASSERT_TRUE(plain.undo());
    expect_xlim(ax, 0.0, 10.0);
}

// An edit runs its change once: one limits event, none from making the step.
TEST(OpsUndo, LimitsEditFiresOneEvent)
{
    Fixture     app;
    EventSystem events;
    int         fired = 0;
    events.axes_limits_changed().subscribe([&fired](const AxesLimitsChangedEvent&) { ++fired; });
    app.ax->set_event_system(&events);

    undoable_xlim(&app.mgr, app.fig(), *app.ax, 2.f, 5.f);
    EXPECT_TRUE(app.last_by_ops);
    EXPECT_EQ(fired, 1);
    app.ax->set_event_system(nullptr);
}

// The inspector's series style step with a colour that follows the palette:
// undo gives the palette slot back, redo the explicit colour.
TEST(OpsUndo, SeriesStyleWithPaletteColour)
{
    Fixture app;
    Series* s = app.series(0);
    s->set_auto_color_index(1);
    const ui::SeriesStyleState before = ui::capture_series_style(*s);
    s->set_color(Color{1.f, 0.f, 0.f});
    const ui::SeriesStyleState after = ui::capture_series_style(*s);
    ASSERT_NE(before.auto_color_index, after.auto_color_index);

    EXPECT_FALSE(ui::push_series_style_undo(&app.mgr, app.fig(), *s, before, after).empty());
    EXPECT_TRUE(app.last_by_ops);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(s->auto_color_index(), before.auto_color_index);
    EXPECT_EQ(s->color_letter(), before.color_letter);
    expect_color(s->color(), before.color);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(s->auto_color_index(), after.auto_color_index);
    expect_color(s->color(), after.color);
}

// The inspector's axes step of an autoscale switch is ops and exact: the
// mode and the explicit limits come back both ways (a switch to Manual
// freezes the limits, one to an automatic mode clears them).  A figure's
// share_x switch is ops too.
TEST(OpsUndo, AutoscaleSwitchAndShareUndoByOps)
{
    Fixture app(true);
    Axes&   ax = *app.ax;
    ASSERT_NE(ax.get_autoscale_mode(), AutoscaleMode::Manual);
    ASSERT_FALSE(ax.explicit_xlim().has_value());
    const ui::AxesPropsState before = ui::capture_axes_props(ax);
    ax.autoscale_mode(AutoscaleMode::Manual);   // freezes the limits
    ASSERT_TRUE(ax.explicit_xlim().has_value());
    const AxisLimits frozen = *ax.explicit_xlim();
    EXPECT_FALSE(
        ui::push_axes_props_undo(&app.mgr, app.fig(), ax, before, ui::capture_axes_props(ax))
            .empty());
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax.get_autoscale_mode(), before.autoscale);
    EXPECT_FALSE(ax.explicit_xlim().has_value());
    EXPECT_FALSE(ax.explicit_ylim().has_value());
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(ax.get_autoscale_mode(), AutoscaleMode::Manual);
    ASSERT_TRUE(ax.explicit_xlim().has_value());
    expect_xlim(ax, frozen.min, frozen.max);

    // Manual with limits of a pan (no step of its own), back to automatic.
    ax.xlim(2.0, 5.0);
    const ui::AxesPropsState manual = ui::capture_axes_props(ax);
    ax.autoscale_mode(before.autoscale);   // clears the limits
    EXPECT_FALSE(
        ui::push_axes_props_undo(&app.mgr, app.fig(), ax, manual, ui::capture_axes_props(ax))
            .empty());
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax.get_autoscale_mode(), AutoscaleMode::Manual);
    ASSERT_TRUE(ax.explicit_xlim().has_value());
    expect_xlim(ax, 2.0, 5.0);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(ax.get_autoscale_mode(), before.autoscale);
    EXPECT_FALSE(ax.explicit_xlim().has_value());

    Figure&                    fig     = *app.registry.get(app.ids[0]);
    const ui::FigurePropsState fbefore = ui::capture_figure_props(fig);
    fig.share_x(ShareAxes::All);
    EXPECT_FALSE(
        ui::push_figure_props_undo(&app.mgr, fig, fbefore, ui::capture_figure_props(fig)).empty());
    EXPECT_TRUE(app.last_by_ops);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(fig.share_x(), ShareAxes::None);
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(fig.share_x(), ShareAxes::All);
}

// The data editor's cell edit path (a Points op): undo rewrites the value in
// place — the series keeps its object and node ID — and no flip reports it
// taken out; redo rewrites the cell again.
TEST(OpsUndo, PointsEditUndoesInPlace)
{
    Installed   app;
    LineSeries* s = static_cast<LineSeries*>(app.series(0));

    EXPECT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "Edit Y[1]",
                               [s](StructureChange& told)
                               {
                                   keep_samples(*s);
                                   EXPECT_TRUE(s->set_point_y(1, 42.f));
                                   told.points.push_back({s, 1, 1});
                               }));
    EXPECT_EQ(app.mgr.undo_count(), 1u);
    const uint64_t id = s->node_id();   // the edit named the nodes
    ASSERT_NE(id, 0u);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->series().size(), 2u);
    EXPECT_EQ(app.ax->series()[0].get(), s);   // the same object at index 0
    EXPECT_EQ(s->node_id(), id);
    ASSERT_EQ(s->point_count(), 3u);
    EXPECT_FLOAT_EQ(s->y_data()[1], YS[1]);
    EXPECT_TRUE(app.drops.empty());   // nothing taken out

    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.ax->series()[0].get(), s);
    EXPECT_FLOAT_EQ(s->y_data()[1], 42.f);
}

// Points dropped at the front since the edit move the edited one: undo and
// redo find it at its new index, and do nothing once it is dropped too.
TEST(OpsUndo, PointsEditUndoesWhereThePointMoved)
{
    Installed   app;
    LineSeries* s = static_cast<LineSeries*>(app.series(0));
    ASSERT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "Edit Y[1]",
                               [s](StructureChange& told)
                               {
                                   keep_points(*s, 1, 1);
                                   EXPECT_TRUE(s->set_point_y(1, 42.f));
                                   told.points.push_back({s, 1, 1});
                               }));
    s->append(XS.back() + 1.f, 9.f);
    ASSERT_EQ(s->trim_to_max_points(3), 1u);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(std::vector<float>(s->y_data().begin(), s->y_data().end()),
              (std::vector<float>{YS[1], YS[2], 9.f}));
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(std::vector<float>(s->y_data().begin(), s->y_data().end()),
              (std::vector<float>{42.f, YS[2], 9.f}));

    s->append(XS.back() + 2.f, 8.f);
    ASSERT_EQ(s->trim_to_max_points(3), 1u);
    app.mgr.undo();
    EXPECT_EQ(std::vector<float>(s->y_data().begin(), s->y_data().end()),
              (std::vector<float>{YS[2], 9.f, 8.f}));
}

// One structure undo or redo per frame (M3): while a flip waits, undo() and
// redo() do nothing; apply_deferred() applies the waiting flips at the frame
// end, in order.
TEST(OpsUndo, OneStructureUndoPerFrame)
{
    Installed app;
    Axes*     ax = app.ax;
    app.undo->set_deferred(true);

    EXPECT_TRUE(
        edit_structure(&app.mgr, app.fig(), "add", [ax](StructureChange&) { ax->line(XS, YS); }));
    EXPECT_TRUE(
        edit_structure(&app.mgr, app.fig(), "add", [ax](StructureChange&) { ax->line(XS, YS); }));
    EXPECT_EQ(app.mgr.undo_count(), 2u);
    EXPECT_EQ(ax->series().size(), 4u);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(app.undo->deferred());
    EXPECT_EQ(ax->series().size(), 4u);   // the flip waits
    EXPECT_FALSE(app.mgr.undo());
    EXPECT_FALSE(app.mgr.redo());

    app.undo->apply_deferred();
    EXPECT_FALSE(app.undo->deferred());
    EXPECT_EQ(ax->series().size(), 3u);

    ASSERT_TRUE(app.mgr.undo());
    app.undo->apply_deferred();
    EXPECT_EQ(ax->series().size(), 2u);

    ASSERT_TRUE(app.mgr.redo());
    EXPECT_FALSE(app.mgr.redo());   // waits for the flip
    app.undo->apply_deferred();
    EXPECT_EQ(ax->series().size(), 3u);
}

// A structure edit that changes the layout while a flip waits for the frame
// end is refused (no step): its Layout op lists the axes set without the axes
// the waiting flip restores.  An edit that does not touch the layout still
// gets its step.
TEST(OpsUndo, LayoutEditWhileAFlipWaitsIsRefused)
{
    Installed app;
    Axes*     ax = app.ax;
    app.undo->set_deferred(true);

    // A subplot added: its undo (a Layout that drops it) waits for the frame end.
    ASSERT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "add",
                               [&app](StructureChange&) { app.fig().subplot(2, 1, 2); }));
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_TRUE(app.undo->deferred());
    const size_t count = app.mgr.undo_count();

    // The layout-changing edit in the same frame is refused: no step; the
    // change itself still ran, as in the other refusals.
    EXPECT_FALSE(edit_structure(&app.mgr,
                                app.fig(),
                                "grid",
                                [&app](StructureChange&) { app.fig().subplot(3, 1, 3); }));
    EXPECT_EQ(app.mgr.undo_count(), count);

    // An edit that does not touch the layout still gets its step.
    ASSERT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "add series",
                               [ax](StructureChange&) { ax->line(XS, YS); }));
    EXPECT_EQ(app.mgr.undo_count(), count + 1);
}

// A flip reports what it took out (B1): the figure's ID, the series by their
// old address and the axes; an in-place Points edit's flip reports nothing.
TEST(OpsUndo, FlipReportsWhatItTookOut)
{
    Installed app;
    Axes*     ax   = app.ax;
    Series*   made = nullptr;

    EXPECT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "add",
                               [ax, &made](StructureChange&) { made = &ax->line(XS, YS); }));
    EXPECT_TRUE(app.drops.empty());
    ASSERT_TRUE(app.mgr.undo());
    ASSERT_EQ(app.drops.size(), 1u);
    EXPECT_EQ(app.drops[0].id, app.ids[0]);
    EXPECT_TRUE(std::find(app.drops[0].series.begin(), app.drops[0].series.end(), made)
                != app.drops[0].series.end());
    EXPECT_TRUE(app.drops[0].axes.empty());

    LineSeries* s = static_cast<LineSeries*>(app.series(0));
    EXPECT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "Edit Y[1]",
                               [s](StructureChange& told)
                               {
                                   keep_samples(*s);
                                   EXPECT_TRUE(s->set_point_y(1, 42.f));
                                   told.points.push_back({s, 1, 1});
                               }));
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.drops.size(), 1u);   // the in-place edit took nothing out
}

// A leaving removal (told at the change, done by the axes at the frame end)
// undoes at its index with its samples; redo removes it again.
TEST(OpsUndo, LeavingRemovalUndoesAtItsIndexWithSamples)
{
    Installed                app;
    Axes*                    ax = app.ax;
    LineSeries*              s0 = static_cast<LineSeries*>(app.series(0));
    const std::vector<float> xs{0.f, 1.f, 2.f, 3.f};
    const std::vector<float> ys{10.f, 20.f, 30.f, 40.f};
    s0->set_x(xs);
    s0->set_y(ys);

    EXPECT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "Delete",
                               [s0](StructureChange& c) { c.leaving.push_back(s0); }));
    EXPECT_EQ(app.mgr.undo_count(), 1u);
    const uint64_t id = s0->node_id();   // the edit named the nodes
    ASSERT_NE(id, 0u);
    EXPECT_TRUE(ax->remove_series(0));   // the app's frame-end removal
    EXPECT_EQ(ax->series().size(), 1u);

    ASSERT_TRUE(app.mgr.undo());
    ASSERT_EQ(ax->series().size(), 2u);
    LineSeries* back = static_cast<LineSeries*>(app.series(0));
    EXPECT_EQ(back->node_id(), id);
    ASSERT_EQ(back->point_count(), 4u);
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_FLOAT_EQ(back->x_data()[i], xs[i]);
        EXPECT_FLOAT_EQ(back->y_data()[i], ys[i]);
    }

    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(ax->series().size(), 1u);
}

// A removal inside the change needs keep_samples() first: kept, its undo
// brings it back at its index with its samples; not kept, the edit does not
// invert and pushes no step (which would bring it back empty).
TEST(OpsUndo, ImmediateRemovalNeedsKeepSamples)
{
    {
        Installed                app;
        Axes*                    ax = app.ax;
        LineSeries*              s0 = static_cast<LineSeries*>(app.series(0));
        const std::vector<float> ys{10.f, 20.f, 30.f};
        s0->set_y(ys);   // distinct from series 1: proves it comes back at index 0
        EXPECT_TRUE(edit_structure(&app.mgr,
                                   app.fig(),
                                   "Delete",
                                   [ax, s0](StructureChange&)
                                   {
                                       keep_samples(*s0);
                                       EXPECT_TRUE(ax->remove_series(0));
                                   }));
        EXPECT_EQ(app.mgr.undo_count(), 1u);
        ASSERT_TRUE(app.mgr.undo());
        ASSERT_EQ(ax->series().size(), 2u);
        LineSeries* back = static_cast<LineSeries*>(app.series(0));
        ASSERT_EQ(back->point_count(), 3u);
        for (size_t i = 0; i < 3; ++i)
            EXPECT_FLOAT_EQ(back->y_data()[i], ys[i]);
    }
    {
        Installed app;
        Axes*     ax = app.ax;
        EXPECT_FALSE(edit_structure(&app.mgr,
                                    app.fig(),
                                    "Delete",
                                    [ax](StructureChange&) { ax->remove_series(0); }));
        EXPECT_EQ(app.mgr.undo_count(), 0u);
        EXPECT_EQ(ax->series().size(), 1u);   // the change still ran
    }
}

// An edit_structure() inside another's change on the same figure folds into
// the outer step: one step for both additions, undone by one undo.
TEST(OpsUndo, NestedEditStructureFoldsIntoOneStep)
{
    Installed    app;
    Axes*        ax  = app.ax;
    const size_t cnt = app.mgr.undo_count();

    EXPECT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "outer",
                               [&app, ax](StructureChange&)
                               {
                                   ax->line(XS, YS);
                                   EXPECT_FALSE(edit_structure(&app.mgr,
                                                               app.fig(),
                                                               "inner",
                                                               [ax](StructureChange&)
                                                               { ax->line(XS, YS); }));
                               }));
    EXPECT_EQ(app.mgr.undo_count(), cnt + 1);
    EXPECT_EQ(ax->series().size(), 4u);

    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(ax->series().size(), 2u);   // not deferred: the flips apply at once
}

// A figure moved to another window: its steps go along, on top of what that
// window has; the other figures' steps stay, and its view steps (they run in
// the old window only) are dropped.
TEST(OpsUndo, StepsFollowTheFigureToAnotherWindow)
{
    FigureRegistry registry;
    const FigureId a = registry.register_figure(make_figure());
    const FigureId b = registry.register_figure(make_figure());
    const FigureId c = registry.register_figure(make_figure());

    struct Window
    {
        std::vector<FigureId>    ids;
        UndoManager              mgr;
        std::shared_ptr<OpsUndo> undo;
        Window(FigureRegistry& registry, std::vector<FigureId> figures) : ids(std::move(figures))
        {
            undo = OpsUndo::install(mgr,
                                    OpsUndo::Figures{[this] { return ids; },
                                                     [this, &registry](FigureId id) -> Figure* {
                                                         return std::ranges::count(ids, id)
                                                                    ? registry.get(id)
                                                                    : nullptr;
                                                     }});
        }
    };
    Window     w1(registry, {a, b}), w2(registry, {c});
    const auto title = [&](FigureId id) -> std::string
    { return registry.get(id)->axes()[0]->title(); };
    const auto rename = [&](Window& w, FigureId id, const char* text)
    {
        Figure& fig = *registry.get(id);
        edit(&w.mgr, fig, "Title", [&] { fig.axes_mut()[0]->title(text); });
    };

    rename(w1, a, "a1");
    rename(w1, b, "b1");
    int view_undone = 0;
    w1.mgr.push(UndoAction{"Pan", [&] { ++view_undone; }, [] {}, registry.get(b)});
    w1.mgr.begin_group("Two titles");
    rename(w1, b, "b2");
    rename(w1, b, "b3");
    w1.mgr.end_group();
    rename(w1, b, "b4");
    ASSERT_TRUE(w1.mgr.undo());
    ASSERT_EQ(title(b), "b3");
    rename(w2, c, "c1");

    auto steps = w1.undo->take_figure(w1.mgr, b, registry.get(b));
    std::erase(w1.ids, b);
    w2.ids.push_back(b);
    w2.undo->adopt_figure(w2.mgr, std::move(steps));

    // The old window undoes its own figure only.
    EXPECT_EQ(w1.mgr.undo_count(), 1u);
    EXPECT_FALSE(w1.mgr.can_redo());
    ASSERT_TRUE(w1.mgr.undo());
    EXPECT_EQ(title(a), "T0");
    EXPECT_EQ(title(b), "b3");
    EXPECT_EQ(view_undone, 0);

    // The new window goes on where the old one stopped.
    ASSERT_TRUE(w2.mgr.redo());
    EXPECT_EQ(title(b), "b4");
    ASSERT_TRUE(w2.mgr.undo());
    EXPECT_EQ(title(b), "b3");
    ASSERT_TRUE(w2.mgr.undo());
    EXPECT_EQ(title(b), "b1");
    ASSERT_TRUE(w2.mgr.undo());
    EXPECT_EQ(title(b), "T0");
    EXPECT_EQ(title(c), "c1");
    ASSERT_TRUE(w2.mgr.undo());
    EXPECT_EQ(title(c), "T0");
    EXPECT_FALSE(w2.mgr.can_undo());
}

// The same while a structure undo waits for the frame end: it is done in the
// new window.
TEST(OpsUndo, AWaitingUndoFollowsTheFigure)
{
    Installed from, to;
    from.undo->set_deferred(true);
    to.undo->set_deferred(true);
    ASSERT_TRUE(edit_structure(&from.mgr,
                               from.fig(),
                               "Add",
                               [&](StructureChange&) { from.ax->line(XS, YS); }));
    ASSERT_TRUE(from.mgr.undo());
    ASSERT_TRUE(from.undo->deferred());

    auto steps = from.undo->take_figure(from.mgr, from.ids[0], nullptr);
    EXPECT_FALSE(from.undo->deferred());
    EXPECT_EQ(from.mgr.redo_count(), 0u);
    to.undo->adopt_figure(to.mgr, std::move(steps));
    EXPECT_TRUE(to.undo->deferred());
    EXPECT_EQ(to.mgr.redo_count(), 1u);
}

// "Unsaved changes" compares fingerprints: after an undo the document is the
// saved one again, after a redo the edited one.
TEST(OpsUndo, UndoGivesTheSavedFingerprintBack)
{
    // By the hook's step and by pointer.
    for (const bool hooked : {true, false})
    {
        SCOPED_TRACE(hooked);
        Fixture app;
        if (!hooked)
            app.mgr.set_edit_hook({});
        const auto check =
            [&](const char* what, const std::function<void(StructureChange&)>& change)
        {
            SCOPED_TRACE(what);
            const uint64_t saved = figure_fingerprint(app.fig());
            ASSERT_TRUE(edit_structure(&app.mgr, app.fig(), what, change));
            const uint64_t edited = figure_fingerprint(app.fig());
            EXPECT_NE(edited, saved);
            for (int i = 0; i < 2; ++i)
            {
                ASSERT_TRUE(app.mgr.undo());
                EXPECT_EQ(figure_fingerprint(app.fig()), saved);
                ASSERT_TRUE(app.mgr.redo());
                EXPECT_EQ(figure_fingerprint(app.fig()), edited);
            }
            ASSERT_TRUE(app.mgr.undo());
        };
        check("add", [&](StructureChange&) { app.ax->line(XS, YS); });
        check("delete",
              [&](StructureChange&)
              {
                  keep_samples(*app.series(0));
                  app.ax->remove_series(0);
              });
        check("transform",
              [&](StructureChange& told)
              {
                  auto* s = static_cast<LineSeries*>(app.series(1));
                  keep_samples(*s);
                  s->set_y(std::vector<float>{4.f, 5.f, 6.f});
                  told.resampled.push_back(s);
              });
        check("point",
              [&](StructureChange& told)
              {
                  auto* s = static_cast<LineSeries*>(app.series(1));
                  keep_points(*s, 1, 1);
                  s->set_point_y(1, 42.f);
                  told.points.push_back({s, 1, 1});
              });

        // A style edit, dragged in steps.
        const uint64_t saved = figure_fingerprint(app.fig());
        const float    was   = app.series(0)->opacity();
        app.series(0)->opacity(0.5f);
        app.series(0)->opacity(was);
        ASSERT_TRUE(edit(&app.mgr, app.fig(), "opacity", [&] { app.series(0)->opacity(0.2f); }));
        EXPECT_NE(figure_fingerprint(app.fig()), saved);
        ASSERT_TRUE(app.mgr.undo());
        EXPECT_EQ(figure_fingerprint(app.fig()), saved);
    }
}

// Samples that no undo step holds stay an unsaved change.
TEST(OpsUndo, UndoDoesNotHideOtherNewSamples)
{
    Fixture        app;
    auto*          s     = static_cast<LineSeries*>(app.series(0));
    const uint64_t saved = figure_fingerprint(app.fig());
    ASSERT_TRUE(edit_structure(&app.mgr,
                               app.fig(),
                               "point",
                               [&](StructureChange& told)
                               {
                                   keep_points(*s, 1, 1);
                                   s->set_point_y(1, 42.f);
                                   told.points.push_back({s, 1, 1});
                               }));
    s->append(3.f, 9.f);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_NE(figure_fingerprint(app.fig()), saved);

    // Nor does the undo of a style edit made after them.
    const uint64_t before = figure_fingerprint(app.fig());
    ASSERT_TRUE(edit(&app.mgr, app.fig(), "opacity", [&] { s->opacity(0.2f); }));
    s->append(4.f, 9.f);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_NE(figure_fingerprint(app.fig()), before);
}
