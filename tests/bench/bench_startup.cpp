// App start-up: one iteration creates a headless App, renders a small figure
// and destroys the App again.
//
// Each iteration creates a VkInstance.  With the NVIDIA driver on glibc 2.39
// (Ubuntu 24.04) and Vulkan loader 1.3.275, vkCreateInstance fails from about
// the 27th instance in a process (see the App class documentation), so the
// iteration counts are fixed and small: 2 benchmarks x 3 iterations x 3
// repetitions is 18 Apps.  A start that fails anyway marks the benchmark as
// failed instead of reporting the time of the failed start.

#include <benchmark/benchmark.h>
#include <cmath>
#include <spectra/spectra.hpp>
#include <vector>

#include "bench_app.hpp"

using spectra::bench::app_failed;

// Apps per benchmark run; see the note above before raising it.
constexpr int kStartupIterations = 3;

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
