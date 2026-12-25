// What an edit of samples costs its undo step: a point edit copies its points,
// not the series, and the steps' samples stay under a memory limit.  Its undo
// leaves the points alone when the process shows others there now.

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <new>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <string>
#include <vector>

#include "agent/window_ops.hpp"
#include "agent/window_undo.hpp"
#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/input/selection_context.hpp"

namespace
{

std::atomic<bool>   g_counting{false};
std::atomic<size_t> g_bytes{0};

}   // namespace

// Not inlined: GCC would see free() on a pointer from operator new and warn.
#if defined(__GNUC__)
    #define NOT_INLINED __attribute__((noinline))
#else
    #define NOT_INLINED
#endif

// Counts what is allocated between start and stop (every thread's).
NOT_INLINED void* operator new(std::size_t n)
{
    if (g_counting.load(std::memory_order_relaxed))
        g_bytes.fetch_add(n, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
NOT_INLINED void* operator new(std::size_t n, const std::nothrow_t&) noexcept
{
    if (g_counting.load(std::memory_order_relaxed))
        g_bytes.fetch_add(n, std::memory_order_relaxed);
    return std::malloc(n ? n : 1);
}
NOT_INLINED void operator delete(void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}
NOT_INLINED void operator delete(void* p) noexcept
{
    std::free(p);
}
NOT_INLINED void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}

using namespace spectra;

namespace
{

template <class F>
size_t allocated(F&& f)
{
    g_bytes    = 0;
    g_counting = true;
    f();
    g_counting = false;
    return g_bytes;
}

std::vector<float> ramp(size_t n)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i);
    return v;
}

// One line of @p n points (y = x) and the undo of the in-process app, or of
// headless use (@p by_id false: steps by pointer).
struct LineApp
{
    FigureRegistry           registry;
    FigureId                 id   = 0;
    LineSeries*              line = nullptr;
    Axes*                    ax   = nullptr;
    std::shared_ptr<OpsUndo> undo;
    UndoManager              mgr;

    explicit LineApp(size_t n, bool by_id = true, bool autoscaled = false)
    {
        auto fig     = std::make_unique<Figure>();
        ax           = &fig->subplot(1, 1, 1);
        const auto v = ramp(n);
        line         = &ax->line(v, v);
        if (!autoscaled)
        {
            ax->xlim(0.0, 10.0);
            ax->ylim(0.0, 10.0);
        }
        id = registry.register_figure(std::move(fig));
        if (by_id)
            undo = OpsUndo::install(mgr,
                                    {.ids    = [this] { return std::vector<FigureId>{id}; },
                                     .figure = [this](FigureId i) { return registry.get(i); }});
    }

    Figure& fig() { return *registry.get(id); }

    // As the data editor writes a cell.
    bool set_y(size_t i, float y)
    {
        return edit_structure(&mgr,
                              fig(),
                              "Edit Y",
                              [&](StructureChange& told)
                              {
                                  keep_points(*line, i, 1);
                                  line->set_point_y(i, y);
                                  told.points.push_back({line, i, 1});
                              });
    }

    // A line of @p n points added, then deleted: a step that holds them.
    void add_and_delete(size_t n)
    {
        const auto  v = ramp(n);
        LineSeries& s = ax->line(v, v);
        edit_structure(&mgr,
                       fig(),
                       "Delete",
                       [&](StructureChange&)
                       {
                           keep_samples(s);
                           ax->remove_series(ax->series().size() - 1);
                       });
    }
};

}   // namespace

TEST(UndoMemory, APointEditOfALongLineCopiesOnlyThePoint)
{
    for (const bool by_id : {true, false})
    {
        SCOPED_TRACE(by_id ? "by figure ID" : "by pointer");
        constexpr size_t N     = 10'000'000;
        constexpr size_t A_FEW = size_t{256} << 10;   // the document, not the samples
        LineApp          app(N, by_id);

        EXPECT_LT(allocated([&] { EXPECT_TRUE(app.set_y(N / 2, 7.0f)); }), A_FEW);
        EXPECT_EQ(app.line->y_at(N / 2), 7.0);
        EXPECT_LT(app.mgr.memory_bytes(), 1024u);

        EXPECT_LT(allocated([&] { EXPECT_TRUE(app.mgr.undo()); }), A_FEW);
        EXPECT_EQ(app.line->y_at(N / 2), static_cast<double>(N / 2));
        EXPECT_LT(allocated([&] { EXPECT_TRUE(app.mgr.redo()); }), A_FEW);
        EXPECT_EQ(app.line->y_at(N / 2), 7.0);
        EXPECT_EQ(app.line->point_count(), N);
    }
}

// The step of a plotted series only removes it again.
TEST(UndoMemory, ANewSeriesIsNotCopied)
{
    for (const bool by_id : {true, false})
    {
        SCOPED_TRACE(by_id ? "by figure ID" : "by pointer");
        LineApp    app(10, by_id);
        const auto v    = ramp(1'000'000);
        const auto plot = [&]
        {
            edit_structure(&app.mgr,
                           app.fig(),
                           "Plot",
                           [&](StructureChange&)
                           {
                               g_counting = false;   // the series itself
                               app.ax->line(v, v);
                               g_counting = true;
                           });
        };
        EXPECT_LT(allocated(plot), size_t{256} << 10);
        EXPECT_LT(app.mgr.memory_bytes(), 1024u);
        ASSERT_TRUE(app.mgr.undo());
        EXPECT_EQ(app.ax->series().size(), 1u);
        // 8 MB of samples: tried on the document twice, then put into the series.
        const size_t redo = allocated([&] { EXPECT_TRUE(app.mgr.redo()); });
        if (by_id)
        {
            EXPECT_LT(redo, size_t{28} << 20);
        }
        ASSERT_EQ(app.ax->series().size(), 2u);
        const auto& line = dynamic_cast<const LineSeries&>(*app.ax->series()[1]);
        ASSERT_EQ(line.point_count(), v.size());
        EXPECT_EQ(line.y_at(v.size() - 1), v.back());
    }
}

// The axes follow the data, and the new value is far outside.
TEST(UndoMemory, APointEditOnAnAutoscaledAxesToo)
{
    constexpr size_t N     = 10'000'000;
    constexpr size_t A_FEW = size_t{256} << 10;
    LineApp          app(N, true, true);
    const double     top = app.ax->y_limits().max;
    EXPECT_LT(allocated([&] { EXPECT_TRUE(app.set_y(5, 1e9f)); }), A_FEW);
    EXPECT_GT(app.ax->y_limits().max, top * 2);
    EXPECT_LT(allocated([&] { EXPECT_TRUE(app.mgr.undo()); }), A_FEW);
    EXPECT_EQ(app.line->y_at(5), 5.0);
    EXPECT_DOUBLE_EQ(app.ax->y_limits().max, top);
    EXPECT_LT(allocated([&] { EXPECT_TRUE(app.mgr.redo()); }), A_FEW);
    EXPECT_EQ(app.line->y_at(5), 1e9);
}

// A window process: its figure, its copy of the backend's document, and the
// ops it sends, answered or still on their way.
TEST(UndoMemory, APointEditInAWindowToo)
{
    constexpr uint64_t FIG   = 5;
    constexpr uint64_t SELF  = 11;
    constexpr size_t   N     = 10'000'000;
    constexpr size_t   A_FEW = size_t{256} << 10;
    for (const bool answered : {true, false})
    {
        SCOPED_TRACE(answered ? "answered" : "on their way");
        LineApp app(N, false);
        auto    cache = ipc::capture_figure_document(app.fig(), FIG);
        ASSERT_TRUE(cache);
        agent::WindowOps ops;
        ops.set_client(SELF);
        const auto undo = std::make_shared<agent::WindowUndo>(
            ops,
            agent::WindowUndo::Figures{[] { return std::vector<uint64_t>{FIG}; },
                                       [&](uint64_t) { return &app.fig(); },
                                       [&](uint64_t) { return &*cache; }});
        app.mgr.set_push_hook([&](UndoAction& a) { undo->pushed(a); });
        app.mgr.set_edit_hook([&](const DocEdit& e, UndoAction& a) { return undo->edited(e, a); });
        ipc::RequestId request = 0;
        // One pass of the window's loop.
        const auto pass = [&]
        {
            undo->apply_deferred();
            ops.bridge(FIG, app.fig(), *cache);
            for (const auto& req : ops.take())
            {
                ops.sent(++request, req);
                ipc::StateOpsPayload p;
                p.figure_id  = FIG;
                p.window_id  = SELF;
                p.request_id = request;
                p.ops        = req.ops;
                if (answered)
                {
                    EXPECT_EQ(ops.receive(p, SELF, &*cache), agent::WindowOps::Received::InPlace);
                }
            }
        };
        const auto cost = [&](auto&& f)
        {
            return allocated(
                [&]
                {
                    EXPECT_TRUE(f());
                    pass();
                });
        };
        EXPECT_LT(cost([&] { return app.set_y(N / 2, 7.0f); }), A_FEW);
        EXPECT_LT(cost([&] { return app.mgr.undo(); }), A_FEW);
        EXPECT_EQ(app.line->y_at(N / 2), static_cast<double>(N / 2));
        EXPECT_LT(cost([&] { return app.mgr.redo(); }), A_FEW);
        EXPECT_EQ(app.line->y_at(N / 2), 7.0);
        EXPECT_EQ(request, 3u);
        EXPECT_TRUE(undo->take_rebuild().empty());
        if (answered)
        {
            const auto built = ipc::build_figure(*cache);
            ASSERT_TRUE(built);
            EXPECT_EQ(dynamic_cast<LineSeries&>(*built->axes()[0]->series()[0]).y_at(N / 2), 7.0);
        }
    }
}

// An undo step works on copies of its figure's document.
TEST(UndoMemory, ADocumentCopiesTheOneBufferAPointIsIn)
{
    const size_t block = 50'000;
    LineApp      app(block * 4);
    auto         d = ipc::capture_figure_document(app.fig(), 1);
    ASSERT_TRUE(d);
    // As a series longer than a buffer comes.
    d->samples.clear();
    for (auto& b : doc::encode_point_blocks(*app.line, block))
    {
        const bool append = !d->samples.empty();
        d->samples.push_back({0, append, std::move(b)});
    }
    ASSERT_EQ(d->samples.size(), 4u);
    const size_t one = d->samples[0].data.size();

    ipc::SeriesOp op;
    op.kind   = ipc::SeriesOp::Kind::Points;
    op.series = app.line->node_id();
    op.index  = static_cast<uint32_t>(block + 5);
    app.line->set_point_y(op.index, -1.0f);
    op.samples = {doc::encode_points(*app.line, op.index, 1)};

    const ipc::FigureDocument before = *d;
    std::string               why;
    EXPECT_LT(allocated([&] { EXPECT_TRUE(ipc::apply_ops(*d, std::span(&op, 1), &why)) << why; }),
              one * 3 / 2);
    for (const size_t i : {0u, 2u, 3u})
        EXPECT_TRUE(d->samples[i].data.shares(before.samples[i].data)) << i;
    EXPECT_FALSE(d->samples[1].data.shares(before.samples[1].data));

    // Nothing else has the buffer now: written in place.
    EXPECT_LT(allocated([&] { EXPECT_TRUE(ipc::apply_ops(*d, std::span(&op, 1), &why)) << why; }),
              one / 2);
    std::vector<ipc::SeriesOp> inverse;
    EXPECT_LT(allocated([&] { EXPECT_TRUE(ipc::invert_ops(before, std::span(&op, 1), inverse)); }),
              one / 2);

    auto       built = ipc::build_figure(*d);
    const auto y     = [&built](size_t i)
    { return dynamic_cast<LineSeries&>(*built->axes()[0]->series()[0]).y_at(i); };
    ASSERT_TRUE(built);
    EXPECT_EQ(y(op.index), -1.0);
    EXPECT_EQ(y(op.index + 1), static_cast<double>(op.index + 1));
    ASSERT_TRUE(ipc::apply_ops(*d, inverse, &why)) << why;
    built = ipc::build_figure(*d);
    ASSERT_TRUE(built);
    EXPECT_EQ(y(op.index), static_cast<double>(op.index));
}

// Rewriting in place gives the bytes encoding the series again would.
TEST(UndoMemory, ARewrittenBufferIsTheSeriesEncodedAgain)
{
    const std::vector<double> x{0.0, 1.0, 2.0, 3.0};
    const std::vector<double> floats{0.5, 1.5, 2.5, 3.5};
    const std::vector<double> one_double{0.5, 0.1, 2.5, 3.5};
    const std::vector<double> doubles{0.1, 0.2, 0.3, 0.4};
    for (const auto& ys : {floats, one_double, doubles})
        for (const double y : {7.0, 0.7})
        {
            SCOPED_TRACE(std::to_string(ys[1]) + " -> " + std::to_string(y));
            Figure fig;
            Axes&  ax = fig.subplot(1, 1, 1);
            auto&  s  = ax.scatter(x, ys);
            s.color_values(std::vector<float>{1.f, 2.f, 3.f, 4.f});
            auto d = ipc::capture_figure_document(fig, 1);
            ASSERT_TRUE(d);
            const std::vector<double> xs{0.0, 1.0};
            const std::vector<double> to{0.0, y};   // 0: the origin
            Figure                    other;
            ScatterSeries&            o = other.subplot(1, 1, 1).scatter(xs, to);
            ipc::SeriesOp             op;
            op.kind    = ipc::SeriesOp::Kind::Points;
            op.series  = s.node_id();
            op.index   = 1;
            op.samples = {doc::encode_points(o, 1, 1)};
            ASSERT_TRUE(ipc::apply_ops(*d, std::span(&op, 1)));
            ASSERT_TRUE(ipc::apply_ops(fig, std::span(&op, 1), ipc::OpsMode::Strict));
            EXPECT_EQ(s.y_at(1), y);
            EXPECT_TRUE(d->samples[0].data == doc::encode_samples(s)[0]);
        }
}

TEST(UndoMemory, ThreeDPointsRewriteInTheDocument)
{
    Figure                   fig;
    auto&                    ax = fig.subplot3d(1, 1, 1);
    const std::vector<float> v{0.f, 1.f, 2.f};
    auto&                    s = ax.line3d(v, v, v);
    auto                     d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    s.set_point_z(1, 9.0f);
    ipc::SeriesOp op;
    op.kind    = ipc::SeriesOp::Kind::Points;
    op.series  = s.node_id();
    op.index   = 1;
    op.samples = {doc::encode_points(s, 1, 1)};
    std::vector<ipc::SeriesOp> inverse;
    ASSERT_TRUE(ipc::invert_ops(*d, std::span(&op, 1), inverse));
    const auto was = d->samples[0].data;
    ASSERT_TRUE(ipc::apply_ops(*d, std::span(&op, 1)));
    EXPECT_TRUE(d->samples[0].data == doc::encode_samples(s)[0]);
    ASSERT_TRUE(ipc::apply_ops(*d, inverse));
    EXPECT_TRUE(d->samples[0].data == was);
}

// ─── The points must still be there ─────────────────────────────────────────

TEST(UndoMemory, UndoFollowsASampleThatMoved)
{
    LineApp app(100);
    ASSERT_TRUE(app.set_y(50, -1.0f));
    ASSERT_GT(app.line->trim_to_max_points(60), 0u);   // a stream drops the oldest
    const auto y = app.line->y_at(50);
    ASSERT_NE(y, -1.0);
    EXPECT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.line->y_at(50), y);   // the sample that took its index
    EXPECT_EQ(app.line->y_at(10), 50.0);
    EXPECT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.line->y_at(50), y);
    EXPECT_EQ(app.line->y_at(10), -1.0);
}

TEST(UndoMemory, UndoLeavesReplacedAndShorterDataAlone)
{
    LineApp app(100);
    ASSERT_TRUE(app.set_y(50, -1.0f));
    const std::vector<float> other(100, 3.0f);
    app.line->set_x(other).set_y(other);
    EXPECT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.line->y_at(50), 3.0);

    LineApp shorter(100);
    ASSERT_TRUE(shorter.set_y(50, -1.0f));
    const std::vector<float> few(10, 3.0f);
    shorter.line->set_x(few).set_y(few);
    EXPECT_TRUE(shorter.mgr.undo());
    EXPECT_EQ(shorter.line->point_count(), 10u);
}

TEST(UndoMemory, AppendsDoNotStopAnUndo)
{
    LineApp app(100);
    ASSERT_TRUE(app.set_y(50, -1.0f));
    app.line->append(100.0f, 100.0f);
    EXPECT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.line->y_at(50), 50.0);
    EXPECT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.line->y_at(50), -1.0);
}

// Two edits of one cell and one of another, back and forth.
TEST(UndoMemory, EditsOfOneCellUndoInOrder)
{
    LineApp app(100);
    ASSERT_TRUE(app.set_y(5, 1.5f));
    ASSERT_TRUE(app.set_y(5, 2.5f));
    ASSERT_TRUE(app.set_y(6, 3.5f));
    for (int round = 0; round < 2; ++round)
    {
        for (int i = 0; i < 3; ++i)
            ASSERT_TRUE(app.mgr.undo());
        EXPECT_EQ(app.line->y_at(5), 5.0);
        EXPECT_EQ(app.line->y_at(6), 6.0);
        ASSERT_TRUE(app.mgr.redo());
        EXPECT_EQ(app.line->y_at(5), 1.5);
        ASSERT_TRUE(app.mgr.redo());
        ASSERT_TRUE(app.mgr.redo());
        EXPECT_EQ(app.line->y_at(5), 2.5);
        EXPECT_EQ(app.line->y_at(6), 3.5);
    }
}

// ─── The memory limit ───────────────────────────────────────────────────────

TEST(UndoMemory, TheOldestStepsGoFirst)
{
    constexpr size_t N    = 10'000;
    constexpr size_t STEP = N * 2 * sizeof(float);
    for (const bool by_id : {true, false})
    {
        LineApp app(3, by_id);
        app.mgr.set_memory_limit(STEP * 7 / 2);
        ASSERT_TRUE(app.set_y(1, 8.0f));
        for (int i = 0; i < 3; ++i)
            app.add_and_delete(N);
        EXPECT_EQ(app.mgr.undo_count(), 4u);
        EXPECT_GE(app.mgr.memory_bytes(), STEP * 3);
        app.add_and_delete(N);
        EXPECT_EQ(app.mgr.undo_count(), 3u);   // the point edit and the first delete went
        EXPECT_LE(app.mgr.memory_bytes(), STEP * 7 / 2);

        ASSERT_TRUE(app.mgr.undo());
        ASSERT_EQ(app.ax->series().size(), 2u);
        EXPECT_EQ(dynamic_cast<LineSeries&>(*app.ax->series()[1]).point_count(), N);
    }
}

TEST(UndoMemory, TheLastEditUndoesWhateverItsSize)
{
    LineApp app(3);
    app.mgr.set_memory_limit(1000);
    ASSERT_TRUE(app.set_y(1, 8.0f));
    app.add_and_delete(10'000);
    EXPECT_EQ(app.mgr.undo_count(), 1u);
    ASSERT_TRUE(app.mgr.undo());
    EXPECT_EQ(app.ax->series().size(), 2u);
    EXPECT_LT(app.mgr.memory_bytes(), 1000u);   // the series has its samples again
    ASSERT_TRUE(app.mgr.redo());
    EXPECT_EQ(app.ax->series().size(), 1u);
    EXPECT_GT(app.mgr.memory_bytes(), 1000u);
    EXPECT_TRUE(app.mgr.can_undo());
}

// The app flips structure steps at the frame end: their sizes change there.
TEST(UndoMemory, DeferredStepsCountWhenTheyFlip)
{
    LineApp app(3);
    app.undo->set_deferred(true);
    app.mgr.set_memory_limit(200'000);   // two deletes
    for (int i = 0; i < 2; ++i)
        app.add_and_delete(10'000);
    for (int i = 0; i < 2; ++i)
    {
        ASSERT_TRUE(app.mgr.undo());
        EXPECT_TRUE(app.undo->apply_deferred());
        app.mgr.trim();
    }
    EXPECT_FALSE(app.undo->apply_deferred());
    EXPECT_LT(app.mgr.memory_bytes(), 10'000u);
    app.mgr.set_memory_limit(100'000);   // one delete
    for (int i = 0; i < 2; ++i)
    {
        ASSERT_TRUE(app.mgr.redo());
        EXPECT_TRUE(app.undo->apply_deferred());
        app.mgr.trim();
    }
    EXPECT_EQ(app.mgr.undo_count(), 1u);
}

TEST(UndoMemory, AGroupCountsItsSteps)
{
    LineApp app(3);
    app.mgr.begin_group("Two deletes");
    app.add_and_delete(10'000);
    app.add_and_delete(10'000);
    app.mgr.end_group();
    EXPECT_EQ(app.mgr.undo_count(), 1u);
    EXPECT_GE(app.mgr.memory_bytes(), 160'000u);
}

// The Plot menu asks what a series can be drawn as while it is on screen: the
// answer must not copy the samples.
TEST(PlotAsMenu, AsksWithoutCopyingTheSamples)
{
    Figure                   fig;
    auto&                    ax = fig.subplot(1, 1, 1);
    const std::vector<float> ramp(100'000, 1.0f);
    const Series&            line     = ax.line(ramp, ramp);
    const size_t             one_copy = ramp.size() * sizeof(float);

    size_t targets = 0;
    EXPECT_LT(allocated([&]() { targets = resolve_plot_as_targets({}, &fig, &ax).targets.size(); }),
              one_copy / 10);
    EXPECT_EQ(targets, 1u);
    bool histogram_ok = false;
    bool bar_ok       = true;
    EXPECT_LT(allocated(
                  [&]()
                  {
                      histogram_ok = plot_as_blocked_reason(line, PlotKind::Histogram).empty();
                      bar_ok       = plot_as_blocked_reason(line, PlotKind::Bar).empty();
                  }),
              one_copy / 10);
    EXPECT_TRUE(histogram_ok);
    EXPECT_FALSE(bar_ok);
}
