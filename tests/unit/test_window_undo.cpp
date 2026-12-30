// A window's undo steps as operations (agent::WindowUndo): an edit pushed to
// the UndoManager becomes a step of ops by node ID whose inverse runs on the
// figure (or after it is built again from the cache), another window's change
// is left alone, a delete undoes with a Create, a flip's structure ops wait
// for the pass end, and an action with no ops queued or a plugin's keeps its
// callbacks.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "agent/window_ops.hpp"
#include "agent/window_replica.hpp"
#include "agent/window_undo.hpp"
#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/commands/axis_scale_actions.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/style_undo.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/marker_actions.hpp"
#include "ui/viewmodel/series_view_model.hpp"

using namespace spectra;

namespace
{

constexpr uint64_t FIG   = 5;
constexpr uint64_t SELF  = 11;
constexpr uint64_t OTHER = 12;

// A figure with one axes and @p count line series, and the window's cache of
// it: capture_figure_document() (doc::capture_document) gives every axes and
// series its node ID, so the series have IDs before the cache is built.
struct Built
{
    Figure                   fig;
    ipc::FigureDocument      cache;
    std::vector<LineSeries*> lines;
};

void build(Built& b, size_t count, bool with3d = false)
{
    Axes& ax = with3d ? b.fig.subplot(1, 2, 1) : b.fig.subplot(1, 1, 1);
    for (size_t i = 0; i < count; ++i)
        b.lines.push_back(&ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{1.f, 2.f}));
    if (with3d)
        b.fig.subplot3d(1, 2, 2).scatter3d(std::vector<float>{0.f, 1.f},
                                           std::vector<float>{0.f, 2.f},
                                           std::vector<float>{0.f, 3.f});
    auto d = ipc::capture_figure_document(b.fig, FIG);
    EXPECT_TRUE(d);
    if (d)
        b.cache = std::move(*d);
}

// The series of @p fig with node ID @p id.
Series* series_with(const Figure& fig, uint64_t id)
{
    for (const Series* s : ipc::figure_series(fig))
        if (s->node_id() == id)
            return const_cast<Series*>(s);
    return nullptr;
}

// The place of the series with @p id in the cache's document, or SIZE_MAX.
size_t cache_series_index(const ipc::FigureDocument& cache, uint64_t id)
{
    const auto d = doc::decode<doc::fb::FigureDocT>(cache.doc);
    if (!d)
        return SIZE_MAX;
    for (size_t i = 0; i < d->series.size(); ++i)
        if (d->series[i] && d->series[i]->id == id)
            return i;
    return SIZE_MAX;
}

void expect_color(const Color& got, const Color& want)
{
    EXPECT_FLOAT_EQ(got.r, want.r);
    EXPECT_FLOAT_EQ(got.g, want.g);
    EXPECT_FLOAT_EQ(got.b, want.b);
}

// The window under test: its figure, ops, undo steps and manager.
struct Window
{
    Built                              b;
    agent::WindowOps                   ops;
    std::shared_ptr<agent::WindowUndo> undo;
    UndoManager                        mgr;
    Figure*                            live = &b.fig;

    explicit Window(bool with3d = false)
    {
        build(b, 2, with3d);
        ops.set_client(SELF);
        undo = std::make_shared<agent::WindowUndo>(
            ops,
            agent::WindowUndo::Figures{[] { return std::vector<uint64_t>{FIG}; },
                                       [this](uint64_t id) -> Figure*
                                       { return id == FIG ? live : nullptr; },
                                       [this](uint64_t id) -> const ipc::FigureDocument*
                                       { return id == FIG ? &b.cache : nullptr; }});
        mgr.set_push_hook(
            [this](UndoAction& a)
            {
                undo->pushed(a);
                last_by_ops = a.by_ops;
            });
        mgr.set_edit_hook([this](const DocEdit& e, UndoAction& a) { return undo->edited(e, a); });
    }

    bool last_by_ops = false;   // of the last action pushed
};

// Pushes an action whose callbacks set @p called: they must not run once the
// action became ops.
void push_tracked(UndoManager& mgr, bool& called)
{
    UndoAction a;
    a.description = "edit";
    a.undo_fn     = [&called]() { called = true; };
    a.redo_fn     = [&called]() { called = true; };
    mgr.push(std::move(a));
}

// Takes what ops queued, sends it as @p id and answers it from SELF: the ops
// reach the cache as the backend applied them.  Returns the request.
ipc::ReqApplyOpsPayload answer(agent::WindowOps& ops, Built& b, ipc::RequestId id)
{
    auto reqs = ops.take();
    EXPECT_EQ(reqs.size(), 1u);
    if (reqs.empty())
        return {};
    const ipc::ReqApplyOpsPayload req = reqs[0];
    ops.sent(id, req);
    ipc::StateOpsPayload p;
    p.figure_id  = req.figure_id;
    p.window_id  = SELF;
    p.request_id = id;
    p.ops        = req.ops;
    EXPECT_EQ(ops.receive(p, SELF, &b.cache), agent::WindowOps::Received::InPlace);
    return req;
}

// Document and samples of @p f, for comparing two figures.
std::pair<std::vector<uint8_t>, std::vector<std::vector<uint8_t>>> state_of(const Figure& f)
{
    auto d = ipc::capture_figure_document(f, FIG);
    EXPECT_TRUE(d);
    if (!d)
        return {};
    std::vector<std::vector<uint8_t>> s;
    for (auto& x : d->samples)
        s.push_back(x.data.take());
    return {std::move(d->doc), std::move(s)};
}

// The built figure @p live shows what the cache builds: the backend's state.
void expect_shows_cache(const Figure& live, const ipc::FigureDocument& cache)
{
    auto built = ipc::build_figure(cache);
    ASSERT_TRUE(built);
    EXPECT_TRUE(state_of(live) == state_of(*built)) << "the figure is not the cache's";
}

}   // namespace

// A colour edit undoes and redoes as ops by node ID, not by its callbacks.
TEST(WindowUndo, PropertyEditUndoesAndRedoesByOps)
{
    Window      w;
    const Color original = w.b.lines[0]->color();
    w.b.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    bool called = false;
    push_tracked(w.mgr, called);
    EXPECT_TRUE(w.ops.unmarked(FIG).empty()) << "the hook marked the ops";

    answer(w.ops, w.b, 7);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_FALSE(called) << "the action is ops now";
    expect_color(w.b.lines[0]->color(), original);
    const auto req = answer(w.ops, w.b, 8);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Set);
    EXPECT_EQ(req.ops[0].node, uint8_t(ipc::PropertyNode::Series));
    EXPECT_EQ(req.ops[0].series, w.b.lines[0]->node_id());

    EXPECT_TRUE(w.mgr.redo());
    EXPECT_FALSE(called);
    expect_color(w.b.lines[0]->color(), Color(0.9f, 0.1f, 0.2f, 1.f));
    const auto again = answer(w.ops, w.b, 9);
    ASSERT_EQ(again.ops.size(), 1u);
    EXPECT_EQ(again.ops[0].kind, ipc::SeriesOp::Kind::Set);
}

// A property edit made with edit() queues exactly its own ops at once (the
// bridge after it finds nothing), and its undo and redo reach the backend as
// ops.
TEST(WindowUndo, EditQueuesItsOpsAtOnce)
{
    Window      w;
    LineSeries* line     = w.b.lines[0];
    const Color original = line->color();
    const Color red(0.9f, 0.1f, 0.2f, 1.f);

    EXPECT_TRUE(edit(&w.mgr, w.b.fig, "colour", [&] { line->color(red); }));
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.queued(), 1u);
    EXPECT_TRUE(w.ops.unmarked(FIG).empty()) << "the step's ops are marked";
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto req = answer(w.ops, w.b, 7);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Set);
    EXPECT_EQ(req.ops[0].node, uint8_t(ipc::PropertyNode::Series));
    EXPECT_EQ(req.ops[0].series, line->node_id());

    EXPECT_TRUE(w.mgr.undo());
    expect_color(line->color(), original);
    const auto back = answer(w.ops, w.b, 8);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].kind, ipc::SeriesOp::Kind::Set);
    EXPECT_EQ(back.ops[0].series, line->node_id());

    EXPECT_TRUE(w.mgr.redo());
    expect_color(line->color(), red);
    const auto again = answer(w.ops, w.b, 9);
    ASSERT_EQ(again.ops.size(), 1u);
    EXPECT_EQ(again.ops[0].kind, ipc::SeriesOp::Kind::Set);
}

// A gesture over several frames (a drag): the bridge sends its values as they
// come, then the commit sets the start value back and edit()s the final one.
// The step undoes to the start value, in the figure and in the request sent
// (after it the backend's state is the figure's: the bridge finds nothing).
TEST(WindowUndo, GestureUndoesToItsStartValue)
{
    Window      w;
    LineSeries* line  = w.b.lines[0];
    const float start = line->width();
    const float end   = start + 3.f;
    line->width(end);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 1u);
    answer(w.ops, w.b, 7);

    line->width(start);   // the commit: back to where the gesture started
    EXPECT_TRUE(edit(&w.mgr, w.b.fig, "width", [&] { line->width(end); }));
    EXPECT_TRUE(w.last_by_ops);
    answer(w.ops, w.b, 8);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_FLOAT_EQ(line->width(), start);
    const auto back = answer(w.ops, w.b, 9);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].kind, ipc::SeriesOp::Kind::Set);
    EXPECT_EQ(back.ops[0].series, line->node_id());
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u) << "the backend has the start value";

    EXPECT_TRUE(w.mgr.redo());
    EXPECT_FLOAT_EQ(line->width(), end);
    ASSERT_EQ(answer(w.ops, w.b, 10).ops.size(), 1u);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u) << "the backend has the end value";
}

// What changed before an edit without a push of its own (a drag, say) is no
// part of the edit's step: the bridge finds it, and the step's undo leaves it.
TEST(WindowUndo, DriftBeforeAnEditStaysTheBridges)
{
    Window      w;
    LineSeries* edited   = w.b.lines[0];
    LineSeries* drifted  = w.b.lines[1];
    const Color original = edited->color();
    const float width    = drifted->width() + 2.f;
    drifted->width(width);

    EXPECT_TRUE(
        edit(&w.mgr, w.b.fig, "colour", [&] { edited->color(Color(0.9f, 0.1f, 0.2f, 1.f)); }));
    EXPECT_EQ(w.ops.queued(), 1u) << "only the edit's own op";
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 1u) << "the drift";
    EXPECT_EQ(answer(w.ops, w.b, 7).ops.size(), 2u);

    EXPECT_TRUE(w.mgr.undo());
    expect_color(edited->color(), original);
    EXPECT_FLOAT_EQ(drifted->width(), width);
    const auto back = answer(w.ops, w.b, 8);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].series, edited->node_id());
}

// A step undoes only what it changed: another window's colour change since
// the step stays, the step's own label change goes back.
TEST(WindowUndo, AnotherWindowsChangeIsLeftAlone)
{
    Window            w;
    const std::string original_label = w.b.lines[0]->label();
    w.b.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    w.b.lines[0]->label("mine");
    bool called = false;
    push_tracked(w.mgr, called);
    answer(w.ops, w.b, 7);

    // Another window recolors the first series.
    auto theirs = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(theirs);
    series_with(*theirs, w.b.lines[0]->node_id())->color(Color(0.f, 1.f, 0.f, 1.f));
    ipc::StateOpsPayload other;
    other.figure_id  = FIG;
    other.window_id  = OTHER;
    other.request_id = 3;
    ASSERT_TRUE(ipc::property_ops(*theirs, w.b.cache.doc, other.ops));
    ASSERT_EQ(other.ops.size(), 1u);

    w.undo->received(other, SELF);
    const auto before = w.ops.shadow(FIG, w.b.cache);
    EXPECT_EQ(w.ops.receive(other, SELF, &w.b.cache), agent::WindowOps::Received::InPlace);
    const auto after = w.ops.shadow(FIG, w.b.cache);
    ASSERT_TRUE(ipc::update_figure(w.b.fig, before, after));

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_FALSE(called);
    // The other window's green stays; the step's own label change goes back.
    expect_color(w.b.lines[0]->color(), Color(0.f, 1.f, 0.f, 1.f));
    EXPECT_EQ(w.b.lines[0]->label(), original_label);
}

// A delete undoes with a Create of the series, with its node ID and the
// samples the cache held before the delete; the Create applies to the built
// figure where it is (no rebuild), which then shows the backend's state.
TEST(WindowUndo, DeleteUndoesWithACreate)
{
    Window w;
    ASSERT_EQ(w.b.lines.size(), 2u);
    const uint64_t id = w.b.lines[1]->node_id();
    ASSERT_NE(id, 0u);

    const size_t index = cache_series_index(w.b.cache, id);
    ASSERT_NE(index, SIZE_MAX);
    std::vector<std::vector<uint8_t>> want;
    for (const auto& s : w.b.cache.samples)
        if (s.series_index == index)
            want.push_back(s.data.bytes());
    ASSERT_FALSE(want.empty());

    w.ops.removed(FIG, *w.b.lines[1], &w.b.cache);
    EXPECT_TRUE(w.b.fig.axes()[0]->remove_series(1));
    bool called = false;
    push_tracked(w.mgr, called);
    answer(w.ops, w.b, 7);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_FALSE(called);
    EXPECT_FALSE(series_with(w.b.fig, id)) << "mid-frame: the Create waits for the pass end";
    w.undo->apply_deferred();
    EXPECT_TRUE(w.undo->take_rebuild().empty()) << "the Create applies in place";
    EXPECT_TRUE(series_with(w.b.fig, id)) << "the series is back in the built figure";
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u) << "the bridge finds nothing";
    const auto req = answer(w.ops, w.b, 8);
    ASSERT_EQ(req.ops.size(), 1u);
    const ipc::SeriesOp& create = req.ops[0];
    EXPECT_EQ(create.kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(create.series, id);
    ASSERT_EQ(create.samples.size(), want.size());
    for (size_t i = 0; i < want.size(); ++i)
        EXPECT_EQ(create.samples[i], want[i]);
    expect_shows_cache(w.b.fig, w.b.cache);
}

// A step survives the figure being built again from the cache as a rebuild
// does: its op applies to the new figure.
TEST(WindowUndo, AStepOutlivesARebuild)
{
    Window      w;
    const Color original = w.b.lines[0]->color();
    w.b.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    bool called = false;
    push_tracked(w.mgr, called);
    answer(w.ops, w.b, 7);

    // The figure is replaced, as a rebuild from the cache does.
    auto rebuilt = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(rebuilt);
    w.live = rebuilt.get();

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_FALSE(called);
    Series* s = series_with(*rebuilt, w.b.lines[0]->node_id());
    ASSERT_TRUE(s);
    expect_color(s->color(), original);
    const auto req = answer(w.ops, w.b, 8);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Set);
}

// spectra-window builds again only the figure that did not take a change:
// the other figures' steps stay (and the rebuilt figure's own steps made of
// ops), and undo as ops on their figures, which are the same objects.
TEST(WindowUndo, OtherFiguresStepsSurviveAOneFigureRebuild)
{
    constexpr uint64_t FIG_B = FIG + 1;
    Built              a, b;
    build(a, 2);
    build(b, 2);
    b.cache.figure_id = FIG_B;
    Figure* a_live    = &a.fig;

    agent::WindowOps ops;
    ops.set_client(SELF);
    UndoManager mgr;
    const auto  undo = std::make_shared<agent::WindowUndo>(
        ops,
        agent::WindowUndo::Figures{
            [] { return std::vector<uint64_t>{FIG, FIG_B}; },
            [&](uint64_t id) -> Figure*
            { return id == FIG ? a_live : (id == FIG_B ? &b.fig : nullptr); },
            [&](uint64_t id) -> const ipc::FigureDocument*
            { return id == FIG ? &a.cache : (id == FIG_B ? &b.cache : nullptr); }});
    mgr.set_push_hook([&](UndoAction& x) { undo->pushed(x); });
    mgr.set_edit_hook([&](const DocEdit& e, UndoAction& x) { return undo->edited(e, x); });

    // A step on B, then one on A.
    LineSeries* line     = b.lines[0];
    const Color original = line->color();
    ASSERT_TRUE(edit(&mgr, b.fig, "colour", [&] { line->color(Color(0.9f, 0.1f, 0.2f, 1.f)); }));
    EXPECT_EQ(answer(ops, b, 7).figure_id, FIG_B);
    const float width = a.lines[0]->width();
    ASSERT_TRUE(edit(&mgr, a.fig, "width", [&] { a.lines[0]->width(width + 3.f); }));
    EXPECT_EQ(answer(ops, a, 8).figure_id, FIG);
    // A callback step (no figure of its own) goes with any rebuild.
    bool called = false;
    push_tracked(mgr, called);
    ASSERT_EQ(mgr.undo_count(), 3u);

    // A is built again on its own, as spectra-window does.
    mgr.remove_if([](const UndoAction& x) { return !x.by_ops; });
    auto again = agent::build_again(FIG, a.cache, ops);
    ASSERT_TRUE(again);
    a_live = again.get();
    EXPECT_EQ(mgr.undo_count(), 2u) << "the steps made of ops stay";

    // A's step undoes on its new figure, B's on B, the same objects.
    EXPECT_TRUE(mgr.undo());
    auto* s = dynamic_cast<LineSeries*>(series_with(*again, a.lines[0]->node_id()));
    ASSERT_TRUE(s);
    EXPECT_FLOAT_EQ(s->width(), width);
    EXPECT_EQ(answer(ops, a, 9).figure_id, FIG);
    EXPECT_TRUE(mgr.undo());
    expect_color(line->color(), original);
    const auto back = answer(ops, b, 10);
    EXPECT_EQ(back.figure_id, FIG_B);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].series, line->node_id());
    EXPECT_FALSE(called);
    EXPECT_TRUE(undo->take_rebuild().empty());
}

// Undo and redo run mid-frame (a menu, a shortcut) while the UI may hold
// pointers into the figure: a step's structure ops wait for apply_deferred()
// (the top of the window's next pass), then apply in place; the hooks hear
// what they took out, and the bridge after it finds nothing.
TEST(WindowUndo, AStructureFlipWaitsForThePassEnd)
{
    Window                   w;
    std::vector<agent::Gone> heard;
    w.undo->set_hooks({[&](uint64_t id, Figure& f, const agent::Gone& g)
                       {
                           EXPECT_EQ(id, FIG);
                           EXPECT_EQ(&f, w.live);
                           heard.push_back(g);
                       }});
    bool called = false;

    // A subplot added: the step's undo is a Layout that drops it.
    Axes* const first = w.b.fig.axes()[0].get();
    Axes* const added = &w.b.fig.subplot(2, 1, 2);
    push_tracked(w.mgr, called);
    answer(w.ops, w.b, 7);
    const auto with_subplot = state_of(w.b.fig);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_TRUE(state_of(w.b.fig) == with_subplot) << "mid-frame: the structure stays";
    EXPECT_TRUE(heard.empty());
    w.undo->apply_deferred();
    EXPECT_TRUE(w.undo->take_rebuild().empty()) << "the Layout applies in place";
    ASSERT_EQ(heard.size(), 1u);
    EXPECT_EQ(heard[0].axes, std::vector<AxesBase*>{added});
    EXPECT_EQ(w.b.fig.axes()[0].get(), first) << "the axes that stays is the same";
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u) << "the bridge finds nothing";
    const auto undone = answer(w.ops, w.b, 8);
    ASSERT_EQ(undone.ops.size(), 1u);
    EXPECT_EQ(undone.ops[0].kind, ipc::SeriesOp::Kind::Layout);
    expect_shows_cache(w.b.fig, w.b.cache);

    // A series deleted, its delete undone, then redone: a Remove.
    heard.clear();
    LineSeries* const line = w.b.lines[1];
    const uint64_t    id   = line->node_id();
    w.ops.removed(FIG, *line, &w.b.cache);
    ASSERT_TRUE(w.b.fig.axes()[0]->remove_series(1));
    push_tracked(w.mgr, called);
    answer(w.ops, w.b, 9);
    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    answer(w.ops, w.b, 10);
    const Series* back = series_with(w.b.fig, id);
    ASSERT_TRUE(back);

    EXPECT_TRUE(w.mgr.redo());
    EXPECT_EQ(series_with(w.b.fig, id), back) << "mid-frame: the series stays";
    EXPECT_TRUE(heard.empty());
    w.undo->apply_deferred();
    EXPECT_TRUE(w.undo->take_rebuild().empty()) << "the Remove applies in place";
    ASSERT_EQ(heard.size(), 1u);
    EXPECT_EQ(heard[0].series, std::vector<const Series*>{back});
    EXPECT_TRUE(heard[0].axes.empty());
    EXPECT_FALSE(series_with(w.b.fig, id));
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u) << "the bridge finds nothing";
    const auto redone = answer(w.ops, w.b, 11);
    ASSERT_EQ(redone.ops.size(), 1u);
    EXPECT_EQ(redone.ops[0].kind, ipc::SeriesOp::Kind::Remove);
    expect_shows_cache(w.b.fig, w.b.cache);
    EXPECT_FALSE(called);
}

// A delete made with edit_structure() queues its ops at once; its undo brings
// the series back in place and its redo removes it again.
TEST(WindowUndo, StructureEditDeleteIsOps)
{
    Window         w;
    const uint64_t id = w.b.lines[1]->node_id();
    ASSERT_NE(id, 0u);

    ASSERT_TRUE(edit_structure(&w.mgr,
                               w.b.fig,
                               "Delete",
                               [&](StructureChange&)
                               { EXPECT_TRUE(w.b.fig.axes_mut()[0]->remove_series(1)); }));
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.queued(), 1u);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto req = answer(w.ops, w.b, 7);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(req.ops[0].series, id);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_FALSE(series_with(w.b.fig, id)) << "mid-frame: the Create waits for the pass end";
    w.undo->apply_deferred();
    EXPECT_TRUE(w.undo->take_rebuild().empty()) << "the Create applies in place";
    EXPECT_TRUE(series_with(w.b.fig, id));
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto back = answer(w.ops, w.b, 8);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(back.ops[0].series, id);
    expect_shows_cache(w.b.fig, w.b.cache);

    EXPECT_TRUE(w.mgr.redo());
    w.undo->apply_deferred();
    EXPECT_FALSE(series_with(w.b.fig, id));
    const auto again = answer(w.ops, w.b, 9);
    ASSERT_EQ(again.ops.size(), 1u);
    EXPECT_EQ(again.ops[0].kind, ipc::SeriesOp::Kind::Remove);
    expect_shows_cache(w.b.fig, w.b.cache);
}

// An add made with edit_structure() is a Create naming the new node's ID;
// undo removes it and redo creates it again with that ID.
TEST(WindowUndo, StructureEditAddIsOpsAndRedoKeepsTheNodeId)
{
    Window  w;
    Series* made = nullptr;
    ASSERT_TRUE(edit_structure(
        &w.mgr,
        w.b.fig,
        "Add",
        [&](StructureChange&)
        {
            Axes& ax = *w.b.fig.axes_mut()[0];
            made =
                &ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{3.f, 4.f}).label("new");
        }));
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto req = answer(w.ops, w.b, 7);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Create);
    const uint64_t nid = req.ops[0].series;
    EXPECT_NE(nid, 0u);
    ASSERT_TRUE(made);
    EXPECT_EQ(nid, made->node_id());

    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    EXPECT_FALSE(series_with(w.b.fig, nid));
    const auto back = answer(w.ops, w.b, 8);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(back.ops[0].series, nid);

    EXPECT_TRUE(w.mgr.redo());
    w.undo->apply_deferred();
    Series* again = series_with(w.b.fig, nid);
    ASSERT_TRUE(again);
    EXPECT_EQ(again->label(), "new");
    const auto redone = answer(w.ops, w.b, 9);
    ASSERT_EQ(redone.ops.size(), 1u);
    EXPECT_EQ(redone.ops[0].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(redone.ops[0].series, nid);
    expect_shows_cache(w.b.fig, w.b.cache);
}

// A subplot added with edit_structure() brings a Layout and a Create; its undo
// drops the subplot again with a Layout.
TEST(WindowUndo, StructureEditNewSubplotUndoesWithALayout)
{
    Window w;
    ASSERT_TRUE(edit_structure(&w.mgr,
                               w.b.fig,
                               "Subplot",
                               [&](StructureChange&) {
                                   w.b.fig.subplot(2, 1, 2).line(std::vector<float>{0.f, 1.f},
                                                                 std::vector<float>{3.f, 4.f});
                               }));
    EXPECT_TRUE(w.last_by_ops);
    const auto req    = answer(w.ops, w.b, 7);
    bool       layout = false, create = false;
    for (const auto& op : req.ops)
    {
        layout |= op.kind == ipc::SeriesOp::Kind::Layout;
        create |= op.kind == ipc::SeriesOp::Kind::Create;
    }
    EXPECT_TRUE(layout) << "the axes' Layout is in the ops";
    EXPECT_TRUE(create) << "the series' Create is in the ops";

    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    EXPECT_EQ(w.b.fig.axes().size(), 1u);
    const auto back        = answer(w.ops, w.b, 8);
    bool       undo_layout = false;
    for (const auto& op : back.ops)
        undo_layout |= op.kind == ipc::SeriesOp::Kind::Layout;
    EXPECT_TRUE(undo_layout) << "the undo is a Layout that drops the subplot";
    expect_shows_cache(w.b.fig, w.b.cache);

    EXPECT_TRUE(w.mgr.redo());
    w.undo->apply_deferred();
    EXPECT_EQ(w.b.fig.axes().size(), 2u);
    answer(w.ops, w.b, 9);
    expect_shows_cache(w.b.fig, w.b.cache);
}

// A structure step survives the figure being built again from the cache: its
// undo applies to the new figure as ops.
TEST(WindowUndo, StructureStepSurvivesAOneFigureRebuild)
{
    Window         w;
    const uint64_t id = w.b.lines[1]->node_id();
    ASSERT_TRUE(edit_structure(&w.mgr,
                               w.b.fig,
                               "Delete",
                               [&](StructureChange&)
                               { EXPECT_TRUE(w.b.fig.axes_mut()[0]->remove_series(1)); }));
    answer(w.ops, w.b, 7);

    // Only the figure that did not take a change is built again, as
    // spectra-window does.
    w.mgr.remove_if([](const UndoAction& x) { return !x.by_ops; });
    auto again = agent::build_again(FIG, w.b.cache, w.ops);
    ASSERT_TRUE(again);
    w.live = again.get();
    EXPECT_EQ(w.mgr.undo_count(), 1u) << "the step made of ops stays";

    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    ASSERT_TRUE(series_with(*again, id)) << "the series is back in the new figure";
    const auto req = answer(w.ops, w.b, 8);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Create);
    EXPECT_EQ(req.ops[0].series, id);
    expect_shows_cache(*again, w.b.cache);
}

// Series or axes taken out of one figure live drop the callback steps that
// may point into it (its own, a plugin's, those of no owner), not another
// figure's (agent::goes_with(), as spectra-window's hooks use it).
TEST(WindowUndo, AnotherFiguresCallbackStepSurvivesALiveRemove)
{
    Built a, b;
    build(a, 2);
    build(b, 1);
    UndoManager mgr;
    int         plugin = 0;
    const auto  push   = [&](const char* what, const void* owner, std::vector<const void*> owners)
    {
        UndoAction x;
        x.description = what;
        x.undo_fn     = [] {};
        x.redo_fn     = [] {};
        x.owner       = owner;
        x.owners      = std::move(owners);
        mgr.push(std::move(x));
    };
    push("B's", &b.fig, {});
    push("A's", &a.fig, {});
    push("no owner", nullptr, {});
    push("a plugin's", &plugin, {});
    push("B's group", &b.fig, {&b.fig});
    push("A's and B's group", &b.fig, {&a.fig});
    ASSERT_EQ(mgr.undo_count(), 6u);

    const auto            other = [&](const void* token) { return token == &b.fig; };
    agent::StructureHooks hooks{[&](uint64_t, Figure& f, const agent::Gone& g)
                                {
                                    EXPECT_EQ(g.series.size(), 1u);
                                    mgr.remove_if([&](const UndoAction& x)
                                                  { return agent::goes_with(x, f, other); });
                                }};
    // Another window removes A's second series.
    ipc::SeriesOp op;
    op.kind                    = ipc::SeriesOp::Kind::Remove;
    op.series                  = a.lines[1]->node_id();
    std::vector<uint8_t> after = a.cache.doc;
    ASSERT_TRUE(ipc::apply_ops(after, nullptr, std::span(&op, 1)));
    EXPECT_TRUE(agent::apply_live(a.fig, FIG, std::span(&op, 1), a.cache.doc, after, &hooks));
    EXPECT_EQ(mgr.undo_count(), 2u) << "B's steps stay";
    EXPECT_TRUE(mgr.undo());
    EXPECT_EQ(mgr.undo_count(), 1u);
}

// An action with no ops queued for it keeps its callbacks.
TEST(WindowUndo, NoOpsKeepTheCallbacks)
{
    Window w;
    bool   called = false;
    push_tracked(w.mgr, called);   // no change to the figure
    EXPECT_TRUE(w.mgr.undo());
    EXPECT_TRUE(called);
}

// A plugin's action (an owner that is no figure of this window's) keeps its
// callbacks, and queues nothing.
TEST(WindowUndo, APluginsActionKeepsItsCallbacks)
{
    Window w;
    w.b.lines[0]->color(Color(0.9f, 0.1f, 0.2f, 1.f));
    int        token  = 0;
    bool       called = false;
    UndoAction a;
    a.description = "plugin";
    a.owner       = &token;
    a.undo_fn     = [&called]() { called = true; };
    a.redo_fn     = [&called]() { called = true; };
    w.mgr.push(std::move(a));
    EXPECT_TRUE(w.ops.unmarked(FIG).empty());
    EXPECT_TRUE(w.mgr.undo());
    EXPECT_TRUE(called);
}
// ─── Converted undo sites (PR 3a) ────────────────────────────────────────────

namespace
{

// The 3D axes of @p fig (the Window(true) figure has one).
Axes3D* axes3d_of(Figure& fig)
{
    for (auto& a : fig.all_axes_mut())
        if (auto* ax = dynamic_cast<Axes3D*>(a.get()))
            return ax;
    return nullptr;
}

}   // namespace

// Linear / log (set_axis_scale): one edit, its ops queued at once (the
// bridge after it finds nothing); undo reaches a rebuilt figure.
TEST(WindowUndo, AxisScaleIsAnEditThatOutlivesARebuild)
{
    Window w;
    Axes&  ax = *w.b.fig.axes_mut()[0];
    EXPECT_TRUE(set_axis_scale(&w.mgr, &w.b.fig, ax, false, ScaleType::Log10).changed);
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    answer(w.ops, w.b, 7);

    auto rebuilt = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(rebuilt);
    w.live      = rebuilt.get();
    Axes& again = *rebuilt->axes_mut()[0];
    EXPECT_EQ(again.yscale(), ScaleType::Log10);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_EQ(again.yscale(), ScaleType::Linear);
    answer(w.ops, w.b, 8);
    EXPECT_TRUE(w.mgr.redo());
    EXPECT_EQ(again.yscale(), ScaleType::Log10);
    answer(w.ops, w.b, 9);
}

// The 3D view commands (grid, bounding box, equal aspect, fit and camera):
// one group of edits, all ops; undo and redo reach a rebuilt figure.
TEST(WindowUndo, ThreeDViewEditsAreOpsAndOutliveARebuild)
{
    Window  w(true);
    Axes3D* ax = axes3d_of(w.b.fig);
    ASSERT_TRUE(ax);
    const auto grid0 = ax->grid_planes();
    const auto grid1 =
        grid0 == Axes3D::GridPlane::None ? Axes3D::GridPlane::All : Axes3D::GridPlane::None;
    const bool  box0    = ax->show_bounding_box();
    const bool  aspect0 = ax->equal_aspect();
    const float az0     = ax->camera().azimuth;

    w.mgr.begin_group("3D view");
    EXPECT_TRUE(edit(&w.mgr, w.b.fig, "grid", [ax, grid1] { ax->grid_planes(grid1); }));
    EXPECT_TRUE(edit(&w.mgr, w.b.fig, "box", [ax, box0] { ax->show_bounding_box(!box0); }));
    EXPECT_TRUE(edit(&w.mgr, w.b.fig, "aspect", [ax, aspect0] { ax->equal_aspect(!aspect0); }));
    EXPECT_TRUE(edit(&w.mgr,
                     w.b.fig,
                     "camera",
                     [ax, az0]
                     {
                         ax->camera().azimuth = az0 + 30.0f;
                         ax->camera().update_position_from_orbit();
                     }));
    w.mgr.end_group();
    EXPECT_EQ(w.mgr.undo_count(), 1u);
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    answer(w.ops, w.b, 7);

    auto rebuilt = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(rebuilt);
    w.live        = rebuilt.get();
    Axes3D* again = axes3d_of(*rebuilt);
    ASSERT_TRUE(again);
    EXPECT_EQ(again->grid_planes(), grid1);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_EQ(again->grid_planes(), grid0);
    EXPECT_EQ(again->show_bounding_box(), box0);
    EXPECT_EQ(again->equal_aspect(), aspect0);
    EXPECT_NEAR(again->camera().azimuth, az0, 1e-4f);
    answer(w.ops, w.b, 8);

    EXPECT_TRUE(w.mgr.redo());
    EXPECT_EQ(again->grid_planes(), grid1);
    EXPECT_EQ(again->show_bounding_box(), !box0);
    EXPECT_EQ(again->equal_aspect(), !aspect0);
    EXPECT_NEAR(again->camera().azimuth, az0 + 30.0f, 1e-4f);
    answer(w.ops, w.b, 9);
}

// A series view model's show / hide is an edit of its figure: ops queued at
// once, and the step reaches the series of a rebuilt figure.
TEST(WindowUndo, SeriesViewModelVisibilityIsAnEdit)
{
    Window          w;
    SeriesViewModel vm(w.b.lines[0]);
    vm.set_undo_manager(&w.mgr);
    vm.set_figure(&w.b.fig);
    vm.set_visible(false);
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    answer(w.ops, w.b, 7);

    auto rebuilt = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(rebuilt);
    w.live    = rebuilt.get();
    Series* s = series_with(*rebuilt, w.b.lines[0]->node_id());
    ASSERT_TRUE(s);
    EXPECT_FALSE(s->visible());

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_TRUE(s->visible());
    answer(w.ops, w.b, 8);
    EXPECT_TRUE(w.mgr.redo());
    EXPECT_FALSE(s->visible());
    answer(w.ops, w.b, 9);
}

// ─── Converted undo sites (PR 3b) ────────────────────────────────────────────

// A style sheet (undoable_apply_style) is one edit: its ops are queued at
// once and its step reaches the series and figure of a rebuilt figure.
TEST(WindowUndo, StyleApplyIsAnEditThatOutlivesARebuild)
{
    Window            w;
    const float       width = w.b.lines[0]->width();
    const StyleSheet* talk  = style::find("talk");
    ASSERT_TRUE(talk);
    ASSERT_NE(talk->line_width, width);
    undoable_apply_style(&w.mgr, w.b.fig, *talk);
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    answer(w.ops, w.b, 7);

    auto rebuilt = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(rebuilt);
    w.live     = rebuilt.get();
    auto* line = dynamic_cast<LineSeries*>(series_with(*rebuilt, w.b.lines[0]->node_id()));
    ASSERT_TRUE(line);
    EXPECT_EQ(line->width(), talk->line_width);
    EXPECT_EQ(rebuilt->style_name(), "talk");

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_EQ(line->width(), width);
    EXPECT_TRUE(rebuilt->style_name().empty());
    answer(w.ops, w.b, 8);
    EXPECT_TRUE(w.mgr.redo());
    EXPECT_EQ(line->width(), talk->line_width);
    EXPECT_EQ(rebuilt->style_name(), "talk");
    answer(w.ops, w.b, 9);
}

#ifdef SPECTRA_USE_IMGUI
// "Go to data tip" (center_view_on_marker) is a view edit: the limits go to
// the backend as ops at once, and undo reaches a rebuilt figure.
TEST(WindowUndo, GoToDataTipIsAnEditThatOutlivesARebuild)
{
    Window w;
    Axes&  ax = *w.b.fig.axes_mut()[0];
    // Known limits, sent as their own edit so no drift is left to bridge.
    edit(&w.mgr,
         w.b.fig,
         "limits",
         [&]()
         {
             ax.xlim(0.0, 2.0);
             ax.ylim(0.0, 4.0);
         });
    answer(w.ops, w.b, 6);

    DataMarker tip;
    tip.series      = w.b.lines[0];
    tip.axes        = &ax;
    tip.point_index = 0;
    tip.data_x      = 0.0;   // the line's first point (0, 1)
    tip.data_y      = 1.0;
    FigureLookup lookup;
    lookup.id_of   = [&w](const Figure* f) -> FigureId { return f == &w.b.fig ? FIG : 0; };
    lookup.resolve = [&w](FigureId id) -> Figure* { return id == FIG ? w.live : nullptr; };
    ASSERT_TRUE(center_view_on_marker(tip, w.b.fig, &w.mgr, lookup));
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    answer(w.ops, w.b, 7);

    auto rebuilt = ipc::build_figure(w.b.cache);
    ASSERT_TRUE(rebuilt);
    w.live      = rebuilt.get();
    Axes& again = *rebuilt->axes_mut()[0];
    EXPECT_DOUBLE_EQ(again.x_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(again.x_limits().max, 1.0);
    EXPECT_DOUBLE_EQ(again.y_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(again.y_limits().max, 3.0);

    EXPECT_TRUE(w.mgr.undo());
    EXPECT_DOUBLE_EQ(again.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(again.x_limits().max, 2.0);
    EXPECT_DOUBLE_EQ(again.y_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(again.y_limits().max, 4.0);
    answer(w.ops, w.b, 8);
    EXPECT_TRUE(w.mgr.redo());
    EXPECT_DOUBLE_EQ(again.x_limits().min, -1.0);
    answer(w.ops, w.b, 9);
}
#endif

// An action owned by UI_STATE_OWNER (data tips, the theme, a tab title)
// keeps its callbacks even with unsent figure changes, and leaves those
// changes alone (they stay the bridge's).
TEST(WindowUndo, AUiStateActionKeepsItsCallbacks)
{
    Window      w;
    const Color drift(0.9f, 0.1f, 0.2f, 1.f);
    w.b.lines[0]->color(drift);
    bool       called = false;
    UndoAction a;
    a.description = "Pin data tip";
    a.owner       = &UI_STATE_OWNER;
    a.undo_fn     = [&called]() { called = true; };
    a.redo_fn     = [&called]() { called = true; };
    w.mgr.push(std::move(a));
    EXPECT_FALSE(w.last_by_ops);
    EXPECT_TRUE(w.ops.unmarked(FIG).empty());
    EXPECT_TRUE(w.mgr.undo());
    EXPECT_TRUE(called);
    expect_color(w.b.lines[0]->color(), drift);
}

// B2: a data editor's cell edit (a Points op) reaches the backend as a Points
// op naming the series and the first point, and undoes and redoes in place:
// the series keeps its object and node ID.
TEST(WindowUndo, PointsEditReachesTheBackendAsPoints)
{
    Window         w;
    LineSeries*    line = w.b.lines[0];
    const uint64_t id   = line->node_id();
    ASSERT_NE(id, 0u);

    ASSERT_TRUE(edit_structure(&w.mgr,
                               w.b.fig,
                               "Edit Y[1]",
                               [&](StructureChange& told)
                               {
                                   keep_samples(*line);
                                   EXPECT_TRUE(line->set_point_y(1, 42.f));
                                   told.points.push_back({line, 1, 1});
                               }));
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto req = answer(w.ops, w.b, 7);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Points);
    EXPECT_EQ(req.ops[0].series, id);
    EXPECT_EQ(req.ops[0].index, 1u);
    expect_shows_cache(w.b.fig, w.b.cache);

    // Undo: the value goes back in place, the series stays the same object.
    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    EXPECT_EQ(series_with(w.b.fig, id), line) << "the series is the same object";
    EXPECT_FLOAT_EQ(line->y_data()[1], 2.f);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto back = answer(w.ops, w.b, 8);
    ASSERT_EQ(back.ops.size(), 1u);
    EXPECT_EQ(back.ops[0].kind, ipc::SeriesOp::Kind::Points);
    EXPECT_EQ(back.ops[0].series, id);
    EXPECT_EQ(back.ops[0].index, 1u);
    expect_shows_cache(w.b.fig, w.b.cache);

    // Redo: the value goes to 42 again, in place.
    EXPECT_TRUE(w.mgr.redo());
    w.undo->apply_deferred();
    EXPECT_EQ(series_with(w.b.fig, id), line);
    EXPECT_FLOAT_EQ(line->y_data()[1], 42.f);
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto again = answer(w.ops, w.b, 9);
    ASSERT_EQ(again.ops.size(), 1u);
    EXPECT_EQ(again.ops[0].kind, ipc::SeriesOp::Kind::Points);
    expect_shows_cache(w.b.fig, w.b.cache);
}

// The backend replaced the samples since the edit: its undo sends nothing, so
// another sample at that index is not overwritten.
TEST(WindowUndo, PointsUndoLeavesOtherSamplesAlone)
{
    Window      w;
    LineSeries* line = w.b.lines[0];
    ASSERT_TRUE(edit_structure(&w.mgr,
                               w.b.fig,
                               "Edit Y[1]",
                               [&](StructureChange& told)
                               {
                                   keep_points(*line, 1, 1);
                                   EXPECT_TRUE(line->set_point_y(1, 42.f));
                                   told.points.push_back({line, 1, 1});
                               }));
    const auto req = answer(w.ops, w.b, 7);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_FALSE(req.ops[0].was.empty());   // what the backend checks
    EXPECT_GT(w.mgr.memory_bytes(), 0u);

    const std::vector<float> other(line->point_count(), 5.f);
    line->set_x(other).set_y(other);
    auto d = ipc::capture_figure_document(w.b.fig, FIG);
    ASSERT_TRUE(d);
    w.b.cache = std::move(*d);
    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    EXPECT_FLOAT_EQ(line->y_data()[1], 5.f);
    EXPECT_TRUE(w.ops.take().empty());
    expect_shows_cache(w.b.fig, w.b.cache);
}

// M4: a structure edit made while a flip waits for the pass end is a step of
// ops by node ID (not a pointer step); the waiting flip and the edit's ops
// all reach the backend, and the last add undoes on its own.
TEST(WindowUndo, StructureEditWhileAFlipWaitsIsOps)
{
    Window  w;
    Series* made = nullptr;
    ASSERT_TRUE(edit_structure(
        &w.mgr,
        w.b.fig,
        "Add",
        [&](StructureChange&)
        {
            Axes& ax = *w.b.fig.axes_mut()[0];
            made =
                &ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{3.f, 4.f}).label("first");
        }));
    const auto req = answer(w.ops, w.b, 7);
    ASSERT_EQ(req.ops.size(), 1u);
    EXPECT_EQ(req.ops[0].kind, ipc::SeriesOp::Kind::Create);
    const uint64_t first_id = req.ops[0].series;
    ASSERT_TRUE(made);
    EXPECT_EQ(made->node_id(), first_id);

    // Undo the add: its Remove flip waits for the pass end.
    EXPECT_TRUE(w.mgr.undo());
    EXPECT_TRUE(w.undo->deferred(FIG)) << "the Remove flip waits";
    EXPECT_TRUE(series_with(w.b.fig, first_id)) << "mid-frame: the series stays";

    // An edit in the same pass is a step of ops, not a pointer step.
    ASSERT_TRUE(edit_structure(
        &w.mgr,
        w.b.fig,
        "second",
        [&](StructureChange&)
        {
            Axes& ax = *w.b.fig.axes_mut()[0];
            ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{5.f, 6.f}).label("second");
        }));
    EXPECT_TRUE(w.last_by_ops) << "the edit is ops, not a pointer step";

    w.undo->apply_deferred();
    EXPECT_FALSE(series_with(w.b.fig, first_id)) << "the waiting Remove applied";
    uint64_t second_id = 0;
    for (const Series* s : ipc::figure_series(w.b.fig))
        if (s->label() == "second")
            second_id = s->node_id();
    ASSERT_NE(second_id, 0u);

    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u) << "the bridge finds nothing";

    // Answer every queued request from SELF, as answer() does.
    auto                       reqs = w.ops.take();
    std::vector<ipc::SeriesOp> all;
    for (const auto& r : reqs)
        for (const auto& op : r.ops)
            all.push_back(op);
    bool removed = false, created = false;
    for (const auto& op : all)
    {
        removed |= op.kind == ipc::SeriesOp::Kind::Remove && op.series == first_id;
        created |= op.kind == ipc::SeriesOp::Kind::Create && op.series == second_id;
    }
    EXPECT_TRUE(removed) << "the Remove of the first add is queued";
    EXPECT_TRUE(created) << "the Create of the second is queued";
    ipc::RequestId id = 8;
    for (const auto& r : reqs)
    {
        w.ops.sent(id, r);
        ipc::StateOpsPayload p;
        p.figure_id  = r.figure_id;
        p.window_id  = SELF;
        p.request_id = id;
        p.ops        = r.ops;
        EXPECT_EQ(w.ops.receive(p, SELF, &w.b.cache), agent::WindowOps::Received::InPlace);
        ++id;
    }
    expect_shows_cache(w.b.fig, w.b.cache);

    // Undo the "second" add on its own.
    EXPECT_TRUE(w.mgr.undo());
    w.undo->apply_deferred();
    EXPECT_FALSE(series_with(w.b.fig, second_id));
    EXPECT_EQ(w.ops.bridge(FIG, w.b.fig, w.b.cache), 0u);
    const auto last = answer(w.ops, w.b, 10);
    ASSERT_EQ(last.ops.size(), 1u);
    EXPECT_EQ(last.ops[0].kind, ipc::SeriesOp::Kind::Remove);
    EXPECT_EQ(last.ops[0].series, second_id);
    expect_shows_cache(w.b.fig, w.b.cache);
}

// A structure edit that changes the layout while a flip waits for the pass
// end is refused (no step, nothing queued): its Layout op lists the axes set
// without the axes the waiting flip restores.  An edit that does not touch
// the layout still gets its step.
TEST(WindowUndo, LayoutEditWhileAFlipWaitsIsRefused)
{
    Window w;

    // A subplot added: its undo (a Layout that drops it) waits for the pass end.
    ASSERT_TRUE(edit_structure(&w.mgr,
                               w.b.fig,
                               "Add",
                               [&](StructureChange&) { w.b.fig.subplot(2, 1, 2); }));
    const auto added = answer(w.ops, w.b, 7);
    ASSERT_EQ(added.ops.size(), 1u);
    EXPECT_EQ(added.ops[0].kind, ipc::SeriesOp::Kind::Layout);

    ASSERT_TRUE(w.mgr.undo());
    EXPECT_TRUE(w.undo->deferred(FIG)) << "the Layout flip waits";
    const size_t count  = w.mgr.undo_count();
    const size_t queued = w.ops.queued();

    // An edit that changes the layout in the same pass is refused: no step,
    // nothing queued for it.
    EXPECT_FALSE(edit_structure(&w.mgr,
                                w.b.fig,
                                "grid",
                                [&](StructureChange&) { w.b.fig.subplot(3, 1, 3); }));
    EXPECT_EQ(w.mgr.undo_count(), count) << "no step for the refused edit";
    EXPECT_EQ(w.ops.queued(), queued) << "nothing queued for it";

    // An edit that does not touch the layout still gets its step.
    Axes& ax = *w.b.fig.axes_mut()[0];
    ASSERT_TRUE(
        edit_structure(&w.mgr,
                       w.b.fig,
                       "second",
                       [&ax](StructureChange&)
                       { ax.line(std::vector<float>{0.f, 1.f}, std::vector<float>{5.f, 6.f}); }));
    EXPECT_TRUE(w.last_by_ops);
    EXPECT_EQ(w.mgr.undo_count(), count + 1);
}

// M5: an edit_structure() spanning a window figure and another one fails as a
// whole (the other's step cannot be made without keep_samples), but the
// window figure's ops stay queued for the backend, marked so a later action's
// callbacks are kept.
TEST(WindowUndo, AFailedStepAcrossFiguresMarksItsOps)
{
    Window w;
    Built  other;
    build(other, 1);

    const bool pushed = edit_structure(
        &w.mgr,
        std::vector<Figure*>{&w.b.fig, &other.fig},
        "Both",
        [&](StructureChange&)
        {
            w.b.fig.axes_mut()[0]->line(std::vector<float>{0.f, 1.f}, std::vector<float>{3.f, 4.f});
            EXPECT_TRUE(other.fig.axes_mut()[0]->remove_series(0));
            // no keep_samples(): the other figure's step cannot be made
        });
    EXPECT_FALSE(pushed);
    EXPECT_EQ(w.mgr.undo_count(), 0u) << "no step was pushed";

    // The window figure's Create is queued, marked: a later action keeps its
    // callbacks (pushed() did not absorb the earlier ops into a step).
    EXPECT_GE(w.ops.queued(), 1u);
    bool called = false;
    push_tracked(w.mgr, called);
    EXPECT_FALSE(w.last_by_ops);

    const auto req     = answer(w.ops, w.b, 7);
    bool       created = false;
    for (const auto& op : req.ops)
        created |= op.kind == ipc::SeriesOp::Kind::Create;
    EXPECT_TRUE(created) << "the Create reached the backend";
    expect_shows_cache(w.b.fig, w.b.cache);
}
