#include <benchmark/benchmark.h>
#include <cstdint>
#include <vector>

#include "ipc/codec.hpp"

using namespace spectra::ipc;

// ─── Hello payload (small) ──────────────────────────────────────────────────

static void BM_IpcCodec_Hello_Encode(benchmark::State& state)
{
    HelloPayload p;
    p.protocol_major = 1;
    p.protocol_minor = 0;
    p.agent_build    = "bench-build";
    p.capabilities   = 0x01;
    p.client_type    = "python";

    for (auto _ : state)
    {
        auto buf = encode_hello(p);
        benchmark::DoNotOptimize(buf.data());
    }
}
BENCHMARK(BM_IpcCodec_Hello_Encode)->Unit(benchmark::kNanosecond);

static void BM_IpcCodec_Hello_Decode(benchmark::State& state)
{
    HelloPayload p;
    p.protocol_major = 1;
    p.protocol_minor = 0;
    p.agent_build    = "bench-build";
    p.capabilities   = 0x01;
    p.client_type    = "python";
    auto buf         = encode_hello(p);

    for (auto _ : state)
    {
        auto decoded = decode_hello(buf);
        benchmark::DoNotOptimize(decoded);
    }
}
BENCHMARK(BM_IpcCodec_Hello_Decode)->Unit(benchmark::kNanosecond);

// ─── SetSamples payload (large, with a samples byte buffer) ────────────────

static void BM_IpcCodec_SetSamples_Encode(benchmark::State& state)
{
    const auto              n = static_cast<size_t>(state.range(0)) * 4;   // bytes: one float each
    ReqSetSamplesPayload    p;
    p.figure_id    = 1;
    p.series_index = 0;
    p.samples.resize(n);
    for (size_t i = 0; i < n; ++i)
        p.samples[i] = static_cast<uint8_t>(i);

    for (auto _ : state)
    {
        auto buf = encode_req_set_samples(p);
        benchmark::DoNotOptimize(buf.data());
    }
    state.SetItemsProcessed(static_cast<int64_t>(state.iterations()) * static_cast<int64_t>(n));
}
BENCHMARK(BM_IpcCodec_SetSamples_Encode)
    ->Arg(100)
    ->Arg(1000)
    ->Arg(10000)
    ->Arg(100000)
    ->Unit(benchmark::kMicrosecond);

static void BM_IpcCodec_SetSamples_Decode(benchmark::State& state)
{
    const auto              n = static_cast<size_t>(state.range(0)) * 4;   // bytes: one float each
    ReqSetSamplesPayload    p;
    p.figure_id    = 1;
    p.series_index = 0;
    p.samples.resize(n);
    for (size_t i = 0; i < n; ++i)
        p.samples[i] = static_cast<uint8_t>(i);
    auto buf = encode_req_set_samples(p);

    for (auto _ : state)
    {
        auto decoded = decode_req_set_samples(buf);
        benchmark::DoNotOptimize(decoded);
    }
    state.SetItemsProcessed(static_cast<int64_t>(state.iterations()) * static_cast<int64_t>(n));
}
BENCHMARK(BM_IpcCodec_SetSamples_Decode)
    ->Arg(100)
    ->Arg(1000)
    ->Arg(10000)
    ->Arg(100000)
    ->Unit(benchmark::kMicrosecond);

BENCHMARK_MAIN();
