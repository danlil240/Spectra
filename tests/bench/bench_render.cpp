// Headless rendering of one figure through App::run().
//
// One iteration builds a figure in a shared App, uploads its data, renders it
// with App::run() and removes the figure again.  App start-up is not part of
// it: that is timed in bench_startup.
//
// Before 2026-12, each iteration created and destroyed its own App, so these
// times included about 370 ms of App start-up, and from the 27th App in a
// process on NVIDIA with glibc 2.39 they timed failed starts (see
// bench_app.hpp).  Results from before that change cannot be compared with
// these, although the benchmark names are the same.

#include <benchmark/benchmark.h>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <spectra/spectra.hpp>
#include <string>
#include <system_error>
#include <vector>

#include "bench_app.hpp"

using spectra::bench::app_failed;
using spectra::bench::remove_figure;
using spectra::bench::shared_app;

// ─── Data generation helpers ────────────────────────────────────────────────

static std::vector<float> generate_x(size_t n)
{
    std::vector<float> x(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = static_cast<float>(i) / static_cast<float>(n) * 100.0f;
    }
    return x;
}

static std::vector<float> generate_y_sin(const std::vector<float>& x)
{
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        y[i] = std::sin(x[i] * 0.1f);
    }
    return y;
}

// One timed iteration per loop pass: build the figure, render it, remove it.
template <typename Setup>
static void render_figure(benchmark::State&            state,
                          const spectra::FigureConfig& config,
                          Setup&&                      setup)
{
    spectra::App& app = shared_app();
    if (app_failed(state, app))
        return;

    for (auto _ : state)
    {
        auto& fig = app.figure(config);
        setup(fig);
        app.run();
        remove_figure(app, fig);
    }
}

// ─── Benchmarks ─────────────────────────────────────────────────────────────

static void line_figure(benchmark::State& state, size_t n, uint32_t width, uint32_t height)
{
    auto x = generate_x(n);
    auto y = generate_y_sin(x);
    render_figure(state,
                  {.width = width, .height = height},
                  [&](spectra::Figure& fig)
                  {
                      auto& ax = fig.subplot(1, 1, 1);
                      ax.line(x, y).label("bench");
                      ax.xlim(0.0f, 100.0f);
                      ax.ylim(-1.5f, 1.5f);
                  });
}

static void scatter_figure(benchmark::State& state,
                           size_t            n,
                           float             marker_size,
                           uint32_t          width,
                           uint32_t          height)
{
    auto x = generate_x(n);
    auto y = generate_y_sin(x);
    render_figure(state,
                  {.width = width, .height = height},
                  [&](spectra::Figure& fig)
                  {
                      auto& ax = fig.subplot(1, 1, 1);
                      ax.scatter(x, y).label("bench").size(marker_size);
                      ax.xlim(0.0f, 100.0f);
                      ax.ylim(-1.5f, 1.5f);
                  });
}

static void BM_HeadlessRender_Line_1K(benchmark::State& state)
{
    line_figure(state, 1000, 1280, 720);
}
BENCHMARK(BM_HeadlessRender_Line_1K)->Unit(benchmark::kMillisecond);

static void BM_HeadlessRender_Line_10K(benchmark::State& state)
{
    line_figure(state, 10000, 1280, 720);
}
BENCHMARK(BM_HeadlessRender_Line_10K)->Unit(benchmark::kMillisecond);

static void BM_HeadlessRender_Line_100K(benchmark::State& state)
{
    line_figure(state, 100000, 1920, 1080);
}
BENCHMARK(BM_HeadlessRender_Line_100K)->Unit(benchmark::kMillisecond);

static void BM_HeadlessRender_Line_1M(benchmark::State& state)
{
    line_figure(state, 1000000, 1920, 1080);
}
BENCHMARK(BM_HeadlessRender_Line_1M)->Unit(benchmark::kMillisecond)->Iterations(5);

static void BM_HeadlessRender_Scatter_1K(benchmark::State& state)
{
    scatter_figure(state, 1000, 4.0f, 1280, 720);
}
BENCHMARK(BM_HeadlessRender_Scatter_1K)->Unit(benchmark::kMillisecond);

static void BM_HeadlessRender_Scatter_100K(benchmark::State& state)
{
    scatter_figure(state, 100000, 3.0f, 1920, 1080);
}
BENCHMARK(BM_HeadlessRender_Scatter_100K)->Unit(benchmark::kMillisecond);

static void BM_HeadlessRender_MultiSubplot(benchmark::State& state)
{
    auto               x  = generate_x(5000);
    auto               y1 = generate_y_sin(x);
    std::vector<float> y2(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        y2[i] = std::cos(x[i] * 0.1f);

    render_figure(state,
                  {.width = 1920, .height = 1080},
                  [&](spectra::Figure& fig)
                  {
                      auto& ax1 = fig.subplot(2, 1, 1);
                      auto& ax2 = fig.subplot(2, 1, 2);
                      ax1.line(x, y1).label("sin");
                      ax1.xlim(0.0f, 100.0f);
                      ax1.ylim(-1.5f, 1.5f);
                      ax2.line(x, y2).label("cos");
                      ax2.xlim(0.0f, 100.0f);
                      ax2.ylim(-1.5f, 1.5f);
                  });
}
BENCHMARK(BM_HeadlessRender_MultiSubplot)->Unit(benchmark::kMillisecond);

static void BM_HeadlessExport_PNG(benchmark::State& state)
{
    auto x = generate_x(1000);
    auto y = generate_y_sin(x);

    const std::filesystem::path out =
        std::filesystem::temp_directory_path() / "spectra_bench_output.png";

    spectra::App& app = shared_app();
    if (app_failed(state, app))
        return;

    for (auto _ : state)
    {
        std::error_code ec;
        std::filesystem::remove(out, ec);

        auto& fig = app.figure({.width = 1920, .height = 1080});
        auto& ax  = fig.subplot(1, 1, 1);
        ax.line(x, y).label("bench");
        ax.xlim(0.0f, 100.0f);
        ax.ylim(-1.5f, 1.5f);
        fig.save_png(out.string());
        app.run();
        remove_figure(app, fig);

        if (!std::filesystem::exists(out, ec))
        {
            state.SkipWithError("App::run() did not write the PNG export");
            break;
        }
    }
}
BENCHMARK(BM_HeadlessExport_PNG)->Unit(benchmark::kMillisecond);

BENCHMARK_MAIN();
