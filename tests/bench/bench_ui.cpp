#include <benchmark/benchmark.h>
#include <cmath>
#include <spectra/animator.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "ui/animation/animation_controller.hpp"
#include "ui/commands/command_queue.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/overlay/nearest_search.hpp"

using namespace spectra;

// ─── Layout update benchmarks ────────────────────────────────────────────────

static void BM_LayoutUpdate_Default(benchmark::State& state)
{
    LayoutManager lm;
    for (auto _ : state)
    {
        lm.update(1920.0f, 1080.0f, 0.016f);
        benchmark::DoNotOptimize(lm.canvas_rect());
    }
}
BENCHMARK(BM_LayoutUpdate_Default)->Unit(benchmark::kMicrosecond);

static void BM_LayoutUpdate_AllPanelsOpen(benchmark::State& state)
{
    LayoutManager lm;
    lm.set_inspector_visible(true);
    lm.set_nav_rail_expanded(true);
    lm.update(1920.0f, 1080.0f, 0.0f);

    for (auto _ : state)
    {
        lm.update(1920.0f, 1080.0f, 0.016f);
        benchmark::DoNotOptimize(lm.canvas_rect());
    }
}
BENCHMARK(BM_LayoutUpdate_AllPanelsOpen)->Unit(benchmark::kMicrosecond);

static void BM_LayoutUpdate_Animating(benchmark::State& state)
{
    LayoutManager lm;
    for (auto _ : state)
    {
        state.PauseTiming();
        lm.set_inspector_visible(true);
        lm.update(1920.0f, 1080.0f, 0.0f);
        lm.set_inspector_visible(false);
        state.ResumeTiming();

        lm.update(1920.0f, 1080.0f, 0.016f);
        benchmark::DoNotOptimize(lm.canvas_rect());
    }
}
BENCHMARK(BM_LayoutUpdate_Animating)->Unit(benchmark::kMicrosecond);

// ─── Animation controller benchmarks ─────────────────────────────────────────

static void BM_AnimationController_Update_1Anim(benchmark::State& state)
{
    AnimationController ctrl;
    Axes                ax;
    ax.xlim(0, 10);
    ax.ylim(0, 10);

    for (auto _ : state)
    {
        state.PauseTiming();
        ctrl.cancel_all();
        ax.xlim(0, 10);
        ax.ylim(0, 10);
        ctrl.animate_axis_limits(ax, {2, 8}, {2, 8}, 1.0f, ease::ease_out);
        state.ResumeTiming();

        ctrl.update(0.016f);
    }
}
BENCHMARK(BM_AnimationController_Update_1Anim)->Unit(benchmark::kMicrosecond);

static void BM_AnimationController_Update_50Anims(benchmark::State& state)
{
    AnimationController ctrl;
    std::vector<Axes>   axes(50);

    for (auto _ : state)
    {
        state.PauseTiming();
        ctrl.cancel_all();
        for (int i = 0; i < 50; ++i)
        {
            axes[i].xlim(0, 10);
            axes[i].ylim(0, 10);
            ctrl.animate_axis_limits(axes[i],
                                     {static_cast<float>(i), static_cast<float>(10 + i)},
                                     {static_cast<float>(i), static_cast<float>(10 + i)},
                                     1.0f,
                                     ease::ease_out);
        }
        state.ResumeTiming();

        ctrl.update(0.016f);
    }
}
BENCHMARK(BM_AnimationController_Update_50Anims)->Unit(benchmark::kMicrosecond);

static void BM_AnimationController_NoAnims(benchmark::State& state)
{
    AnimationController ctrl;
    for (auto _ : state)
    {
        ctrl.update(0.016f);
        benchmark::DoNotOptimize(ctrl.has_active_animations());
    }
}
BENCHMARK(BM_AnimationController_NoAnims)->Unit(benchmark::kNanosecond);

// ─── Hover: the search for the sample under the pointer ──────────────────────

namespace
{

// A line that fills a 1920x1080 plot.
struct HoverPlot
{
    Figure figure{{.width = 1920, .height = 1080}};

    explicit HoverPlot(size_t n)
    {
        std::vector<float> x(n), y(n);
        for (size_t i = 0; i < n; ++i)
        {
            x[i] = static_cast<float>(i) / static_cast<float>(n) * 100.0f;
            y[i] = std::sin(x[i] * 0.1f) * 50.0f + 50.0f;
        }
        Axes& axes = figure.subplot(1, 1, 1);
        axes.line(x, y);
        axes.xlim(0.0, 100.0);
        axes.ylim(0.0, 100.0);
        axes.set_viewport(Rect{0.0f, 0.0f, 1920.0f, 1080.0f});
    }

    // What a frame does while the pointer is at (x, 540).
    bool search(float x, SampleBoxCache& boxes) const
    {
        SearchEffort effort;
        NearestFound found;
        const bool   done =
            search_nearest(make_nearest_query(figure, x, 540.0f, 20.0f), boxes, effort, found);
        benchmark::DoNotOptimize(found);
        return done && found.vertex.found;
    }
};

}   // anonymous namespace

// The pointer moves over data that does not change.
static void BM_HoverMove(benchmark::State& state)
{
    const HoverPlot plot(static_cast<size_t>(state.range(0)));
    SampleBoxCache  boxes;
    int             step = 0;
    for (auto _ : state)
    {
        if (!plot.search(static_cast<float>(660 + step++ % 600), boxes))
            state.SkipWithError("no sample found");
    }
}
BENCHMARK(BM_HoverMove)
    ->Arg(1'000)
    ->Arg(10'000)
    ->Arg(100'000)
    ->Arg(1'000'000)
    ->Unit(benchmark::kMicrosecond);

// The first search in new data, which also makes the boxes of its blocks.
static void BM_HoverFirst(benchmark::State& state)
{
    const HoverPlot plot(static_cast<size_t>(state.range(0)));
    for (auto _ : state)
    {
        SampleBoxCache boxes;
        if (!plot.search(960.0f, boxes))
            state.SkipWithError("no sample found");
    }
}
BENCHMARK(BM_HoverFirst)
    ->Arg(1'000)
    ->Arg(10'000)
    ->Arg(100'000)
    ->Arg(1'000'000)
    ->Unit(benchmark::kMicrosecond);

// ─── CommandQueue benchmarks ─────────────────────────────────────────────────

static void BM_CommandQueue_PushPop(benchmark::State& state)
{
    CommandQueue q;
    int          counter = 0;

    for (auto _ : state)
    {
        q.push([&counter]() { ++counter; });
        std::function<void()> cmd;
        q.pop(cmd);
        cmd();
    }
    benchmark::DoNotOptimize(counter);
}
BENCHMARK(BM_CommandQueue_PushPop)->Unit(benchmark::kNanosecond);

static void BM_CommandQueue_Drain_100(benchmark::State& state)
{
    CommandQueue q;
    int          counter = 0;

    for (auto _ : state)
    {
        state.PauseTiming();
        for (int i = 0; i < 100; ++i)
        {
            q.push([&counter]() { ++counter; });
        }
        state.ResumeTiming();

        q.drain();
    }
    benchmark::DoNotOptimize(counter);
}
BENCHMARK(BM_CommandQueue_Drain_100)->Unit(benchmark::kMicrosecond);

// ─── Easing function benchmarks ──────────────────────────────────────────────

static void BM_Easing_Linear(benchmark::State& state)
{
    float t = 0.5f;
    for (auto _ : state)
    {
        benchmark::DoNotOptimize(ease::linear(t));
        t += 0.001f;
        if (t > 1.0f)
            t = 0.0f;
    }
}
BENCHMARK(BM_Easing_Linear)->Unit(benchmark::kNanosecond);

static void BM_Easing_EaseOut(benchmark::State& state)
{
    float t = 0.5f;
    for (auto _ : state)
    {
        benchmark::DoNotOptimize(ease::ease_out(t));
        t += 0.001f;
        if (t > 1.0f)
            t = 0.0f;
    }
}
BENCHMARK(BM_Easing_EaseOut)->Unit(benchmark::kNanosecond);

static void BM_Easing_CubicBezier(benchmark::State& state)
{
    float t = 0.5f;
    for (auto _ : state)
    {
        benchmark::DoNotOptimize(ease::ease_out_cubic(t));
        t += 0.001f;
        if (t > 1.0f)
            t = 0.0f;
    }
}
BENCHMARK(BM_Easing_CubicBezier)->Unit(benchmark::kNanosecond);

static void BM_Easing_Spring(benchmark::State& state)
{
    float t = 0.5f;
    for (auto _ : state)
    {
        benchmark::DoNotOptimize(ease::spring(t));
        t += 0.001f;
        if (t > 1.0f)
            t = 0.0f;
    }
}
BENCHMARK(BM_Easing_Spring)->Unit(benchmark::kNanosecond);

BENCHMARK_MAIN();
