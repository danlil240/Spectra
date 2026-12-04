// Cost of one frame, split into stages.
//
// Unlike the other render benchmarks, which time App::run() and so mostly
// start-up, one iteration here is one frame of a figure that stays alive: the
// data or view change, the layout, the recording and the GPU work.  Counters
// (milliseconds per frame):
//   layout  Figure::compute_layout()
//   record  uploads and command recording on the CPU
//   gpu     submit and wait until the GPU is idle (headless end_frame())
//
// Run on an otherwise idle machine; on hybrid CPUs pin to the fast cores.

#include <benchmark/benchmark.h>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <vector>

#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "ui/overlay/axes3d_pick.hpp"
#include "ui/theme/theme.hpp"

using namespace spectra;

namespace
{

constexpr uint32_t WIDTH  = 1920;
constexpr uint32_t HEIGHT = 1080;

struct HeadlessRenderer
{
    ui::ThemeManager               theme;
    std::unique_ptr<VulkanBackend> backend;
    std::unique_ptr<Renderer>      renderer;
    bool                           ok = false;

    HeadlessRenderer()
    {
        ui::ThemeManager::set_current(&theme);
        backend = std::make_unique<VulkanBackend>();
        if (!backend->init(true) || !backend->create_offscreen_framebuffer(WIDTH, HEIGHT))
            return;
        renderer = std::make_unique<Renderer>(*backend, theme);
        if (!renderer->init())
            return;
        backend->ensure_pipelines();
        theme.ensure_initialized();
        theme.set_theme("dark");
        ok = true;
    }
};

// One renderer for all benchmarks.  Never destroyed: tearing Vulkan down
// during static destruction is not safe.
HeadlessRenderer& headless()
{
    static HeadlessRenderer* instance = new HeadlessRenderer();
    return *instance;
}

using Setup  = std::function<void(Figure&)>;
using Change = std::function<void(Figure&, int frame)>;

void run_frames(benchmark::State& state, const Setup& setup, const Change& change)
{
    HeadlessRenderer& h = headless();
    if (!h.ok)
    {
        state.SkipWithError("no Vulkan device");
        return;
    }
    Figure fig({.width = WIDTH, .height = HEIGHT});
    setup(fig);

    using Clock   = std::chrono::steady_clock;
    const auto ms = [](Clock::duration d)
    { return std::chrono::duration<double, std::milli>(d).count(); };
    double layout = 0.0;
    double record = 0.0;
    double gpu    = 0.0;

    auto draw = [&](bool timed)
    {
        const auto t0 = Clock::now();
        fig.compute_layout();
        const auto t1 = Clock::now();
        if (!h.backend->begin_frame())
            return false;
        h.renderer->flush_pending_deletions();
        h.renderer->begin_render_pass();
        h.renderer->render_figure_content(fig);
        h.renderer->render_text(static_cast<float>(WIDTH), static_cast<float>(HEIGHT));
        h.renderer->end_render_pass();
        const auto t2 = Clock::now();
        h.backend->end_frame();
        if (timed)
        {
            layout += ms(t1 - t0);
            record += ms(t2 - t1);
            gpu += ms(Clock::now() - t2);
        }
        return true;
    };

    draw(false);   // first upload
    int frame = 0;
    for (auto _ : state)
    {
        if (change)
            change(fig, frame++);
        if (!draw(true))
        {
            state.SkipWithError("begin_frame failed");
            break;
        }
    }
    const auto avg           = benchmark::Counter::kAvgIterations;
    state.counters["layout"] = benchmark::Counter(layout, avg);
    state.counters["record"] = benchmark::Counter(record, avg);
    state.counters["gpu"]    = benchmark::Counter(gpu, avg);

    // Drop the GPU data of the figure before it goes away.
    h.backend->wait_idle();
    h.renderer->notify_figure_removed(&fig);
    for (auto& a : fig.axes())
    {
        if (!a)
            continue;
        h.renderer->notify_axes_removed(a.get());
        a->clear_series();
    }
    for (auto& a : fig.all_axes())
    {
        if (!a)
            continue;
        h.renderer->notify_axes_removed(a.get());
        a->clear_series();
    }
}

// Sorted x in [0, 100], noisy sine.
struct Signal
{
    std::vector<float> x;
    std::vector<float> y;

    explicit Signal(size_t n) : x(n), y(n)
    {
        std::mt19937                    rng(1);
        std::normal_distribution<float> noise(0.0f, 0.15f);
        for (size_t i = 0; i < n; ++i)
        {
            x[i] = static_cast<float>(100.0 * static_cast<double>(i) / static_cast<double>(n));
            y[i] = std::sin(x[i] * 0.7f) + noise(rng);
        }
    }
};

struct Cloud
{
    std::vector<float> x;
    std::vector<float> y;
    std::vector<float> z;

    explicit Cloud(size_t n) : x(n), y(n), z(n)
    {
        std::mt19937                    rng(3);
        std::normal_distribution<float> pos(0.0f, 1.0f);
        for (size_t i = 0; i < n; ++i)
        {
            x[i] = pos(rng);
            y[i] = pos(rng);
            z[i] = pos(rng);
        }
    }
};

void pan(Figure& fig, int frame)
{
    const double shift = (frame % 1000) * 0.01;
    for (auto& a : fig.axes())
        a->xlim(10.0 + shift, 90.0 + shift);
}

// Adds 10 samples at 1 kHz to the first series of every axes.
void stream(Figure& fig, int frame)
{
    for (auto& a : fig.axes())
        for (int k = 0; k < 10; ++k)
            a->series()[0]->append(100.0f + static_cast<float>(frame * 10 + k) * 1e-3f, 0.1f);
}

void orbit(Figure& fig, int /*frame*/)
{
    for (auto& a : fig.all_axes())
        if (auto* a3 = dynamic_cast<Axes3D*>(a.get()))
            a3->camera().orbit(0.5f, 0.0f);
}

// ─── 2D ─────────────────────────────────────────────────────────────────────

void BM_LineStatic(benchmark::State& state)
{
    const Signal s(static_cast<size_t>(state.range(0)));
    run_frames(state, [&](Figure& f) { f.subplot(1, 1, 1).line(s.x, s.y); }, {});
}

void BM_LinePan(benchmark::State& state)
{
    const Signal s(static_cast<size_t>(state.range(0)));
    run_frames(state, [&](Figure& f) { f.subplot(1, 1, 1).line(s.x, s.y); }, pan);
}

void BM_LineStreamAutoscale(benchmark::State& state)
{
    const Signal s(static_cast<size_t>(state.range(0)));
    run_frames(state, [&](Figure& f) { f.subplot(1, 1, 1).line(s.x, s.y); }, stream);
}

// range(0): samples per axes, range(1): axes, range(2): 1 = right edge set by
// the caller every frame (as a wall-clock scroll does), 0 = from the data.
void BM_LiveWindow(benchmark::State& state)
{
    const Signal s(static_cast<size_t>(state.range(0)));
    const int    rows       = static_cast<int>(state.range(1));
    const bool   right_edge = state.range(2) != 0;
    run_frames(
        state,
        [&](Figure& f)
        {
            for (int i = 1; i <= rows; ++i)
            {
                Axes& a = f.subplot(rows, 1, i);
                a.line(s.x, s.y);
                a.presented_buffer(60.0f);
                if (right_edge)
                    a.set_presented_buffer_right_edge(100.0);
            }
        },
        [&](Figure& f, int frame)
        {
            stream(f, frame);
            if (right_edge)
                for (auto& a : f.axes())
                    a->set_presented_buffer_right_edge(100.0 + frame * 0.01);
        });
}

void BM_ChunkedLodAppend(benchmark::State& state)
{
    const Signal s(static_cast<size_t>(state.range(0)));
    run_frames(
        state,
        [&](Figure& f) { f.subplot(1, 1, 1).chunked_line().set_data(s.x, s.y).enable_lod(true); },
        stream);
}

// ─── 3D, orbiting ───────────────────────────────────────────────────────────

// range(0): points, range(1): 1 = explicit limits, 0 = auto limits.
void BM_Scatter3DOrbit(benchmark::State& state)
{
    const Cloud c(static_cast<size_t>(state.range(0)));
    run_frames(
        state,
        [&](Figure& f)
        {
            Axes3D& a = f.subplot3d(1, 1, 1);
            a.scatter3d(c.x, c.y, c.z).size(2.0f);
            if (state.range(1) != 0)
            {
                a.xlim(-5.0, 5.0);
                a.ylim(-5.0, 5.0);
                a.zlim(-5.0, 5.0);
            }
        },
        orbit);
}

void BM_SurfaceOrbit(benchmark::State& state)
{
    const size_t       n = static_cast<size_t>(state.range(0));
    std::vector<float> g(n);
    std::vector<float> z(n * n);
    for (size_t i = 0; i < n; ++i)
        g[i] = static_cast<float>(i) / static_cast<float>(n) * 6.0f - 3.0f;
    for (size_t j = 0; j < n; ++j)
        for (size_t i = 0; i < n; ++i)
            z[j * n + i] = std::sin(g[i]) * std::cos(g[j]);
    run_frames(state, [&](Figure& f) { f.subplot3d(1, 1, 1).surface(g, g, z); }, orbit);
}

// The nearest-point query made on every UI frame while the pointer is over a
// 3D axes (auto limits).
void BM_HoverPick3D(benchmark::State& state)
{
    const Cloud c(static_cast<size_t>(state.range(0)));
    Axes3D      a;
    a.scatter3d(c.x, c.y, c.z);
    a.set_viewport(Rect{0.0f, 0.0f, 1600.0f, 900.0f});
    for (auto _ : state)
        benchmark::DoNotOptimize(find_nearest_3d_in_axes(a, 800.0f, 450.0f));
}

}   // namespace

BENCHMARK(BM_LineStatic)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_LinePan)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_LineStreamAutoscale)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_LiveWindow)
    ->Args({1'000'000, 1, 0})
    ->Args({60'000, 6, 0})
    ->Args({60'000, 6, 1})
    ->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ChunkedLodAppend)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_Scatter3DOrbit)
    ->Args({100'000, 0})
    ->Args({1'000'000, 0})
    ->Args({1'000'000, 1})
    ->Unit(benchmark::kMillisecond);
BENCHMARK(BM_SurfaceOrbit)->Arg(500)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_HoverPick3D)->Arg(4'000)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
