// App start-up: one iteration creates a headless App, renders a small figure
// and destroys the App again.
//
// Each iteration creates a VkInstance.  On Linux with the NVIDIA driver a
// process can only do that a limited number of times (see the App class
// documentation and bench_app.hpp): about 10 when Mesa's Vulkan drivers are
// installed too.  So each benchmark runs one iteration per repetition: with
// --benchmark_repetitions=3 that is 6 Apps.  Use repetitions for more samples.
// A start that fails, or lands on another device, marks the benchmark as
// failed instead of reporting its time.

#include <benchmark/benchmark.h>
#include <cmath>
#include <spectra/spectra.hpp>
#include <vector>

#include "bench_app.hpp"

using spectra::bench::app_failed;

// Apps per benchmark run; see the note above before raising it.
constexpr int kStartupIterations = 1;

// ─── Startup timing benchmarks ──────────────────────────────────────────────

static void BM_Startup_Headless(benchmark::State& state)
{
    std::vector<float> x(100), y(100);
    for (size_t i = 0; i < 100; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = std::sin(x[i] * 0.1f);
    }

    for (auto _ : state)
    {
        spectra::App app({.headless = true, .socket_path = ""});
        if (app_failed(state, app))
            break;
        auto& fig = app.figure({.width = 800, .height = 600});
        auto& ax  = fig.subplot(1, 1, 1);
        ax.line(x, y);
        app.run();
    }
}
BENCHMARK(BM_Startup_Headless)->Unit(benchmark::kMillisecond)->Iterations(kStartupIterations);

static void BM_Startup_HeadlessMultiFigure(benchmark::State& state)
{
    std::vector<float> x(100), y(100);
    for (size_t i = 0; i < 100; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = std::sin(x[i] * 0.1f);
    }

    for (auto _ : state)
    {
        spectra::App app({.headless = true, .socket_path = ""});
        if (app_failed(state, app))
            break;
        for (int f = 0; f < 4; ++f)
        {
            auto& fig = app.figure({.width = 800, .height = 600});
            auto& ax  = fig.subplot(1, 1, 1);
            ax.line(x, y);
        }
        app.run();
    }
}
BENCHMARK(BM_Startup_HeadlessMultiFigure)
    ->Unit(benchmark::kMillisecond)
    ->Iterations(kStartupIterations);

BENCHMARK_MAIN();
