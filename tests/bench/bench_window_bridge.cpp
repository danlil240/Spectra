// The cost of a window's property bridge (agent::WindowOps::bridge), which
// runs every pass of the window's loop for every built figure, and of taking
// another window's Set in place (ipc::update_figure).  Figures of 4 axes and
// state.range(0) line series of 100 points.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "agent/window_ops.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"

using namespace spectra;

namespace
{

constexpr uint64_t FIG = 1;

struct Built
{
    std::unique_ptr<Figure> fig = std::make_unique<Figure>();
    ipc::FigureDocument     cache;
};

Built build(int64_t series)
{
    Built              b;
    std::vector<float> x(100), y(100);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i % 7);
    }
    for (int a = 0; a < 4; ++a)
    {
        Axes& ax = b.fig->subplot(2, 2, a + 1);
        for (int64_t s = a; s < series; s += 4)
            ax.line(x, y).label("s" + std::to_string(s));
    }
    b.cache = *ipc::capture_figure_document(*b.fig, FIG);
    return b;
}

}   // namespace

// Nothing changed and nothing in flight: the pass an idle window makes.
static void BM_Bridge_Idle(benchmark::State& state)
{
    Built            b = build(state.range(0));
    agent::WindowOps ops;
    for (auto _ : state)
        benchmark::DoNotOptimize(ops.bridge(FIG, *b.fig, b.cache));
}
BENCHMARK(BM_Bridge_Idle)->Arg(8)->Arg(64)->Arg(512)->Unit(benchmark::kMicrosecond);

// A pan: one request in flight, so the bridge compares with the shadow.
static void BM_Bridge_InFlight(benchmark::State& state)
{
    Built            b = build(state.range(0));
    agent::WindowOps ops;
    b.fig->axes()[0]->xlim(-5.0, 5.0);
    ops.bridge(FIG, *b.fig, b.cache);
    auto reqs = ops.take();
    ops.sent(1, reqs.at(0));
    for (auto _ : state)
        benchmark::DoNotOptimize(ops.bridge(FIG, *b.fig, b.cache));
}
BENCHMARK(BM_Bridge_InFlight)->Arg(8)->Arg(64)->Arg(512)->Unit(benchmark::kMicrosecond);

// Another window's pan arriving: its limits applied in place.
static void BM_UpdateFigure_OneLimit(benchmark::State& state)
{
    Built                      b      = build(state.range(0));
    const std::vector<uint8_t> before = b.cache.doc;
    auto                       other  = ipc::build_figure(b.cache);
    other->axes()[0]->xlim(-5.0, 5.0);
    std::vector<ipc::SeriesOp> set;
    ipc::property_ops(*other, before, set);
    std::vector<uint8_t> after = before;
    ipc::apply_ops(after, nullptr, set);
    bool forward = true;
    for (auto _ : state)
    {
        benchmark::DoNotOptimize(forward ? ipc::update_figure(*b.fig, before, after)
                                         : ipc::update_figure(*b.fig, after, before));
        forward = !forward;
    }
}
BENCHMARK(BM_UpdateFigure_OneLimit)->Arg(8)->Arg(64)->Arg(512)->Unit(benchmark::kMicrosecond);
