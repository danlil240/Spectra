#include <benchmark/benchmark.h>
#include <vector>

#include <spectra/figure.hpp>

#include "doc/doc_state.hpp"
#include "doc/ops/document_ops.hpp"
#include "doc_ops_fixture.hpp"

using namespace spectra::doc::ops;

// Numbers for deciding whether operations on node IDs can replace today's
// structure-change path, where a window gets the whole document plus a
// series_from index map (4 bytes per series) and rebuilds its Figure.
//
// Every benchmark takes state.range(0) = N series and builds the document
// once: 4 axes, N/4 series per axes, 1000 points per series.

static Transaction txn(std::vector<Op> ops)
{
    return Transaction{1, 1, 0, Origin::User, "b", std::move(ops)};
}

// ─── Remove and undo ────────────────────────────────────────────────────────

static void BM_DocOps_RemoveAndUndo(benchmark::State& state)
{
    const auto   n   = static_cast<size_t>(state.range(0));
    auto         d   = spectra::test::make_ops_document(4, static_cast<int>(n / 4), 1000);
    const NodeId mid = d.series[n / 2].id;

    state.counters["op_bytes"] = estimated_message_size(txn({remove_series(mid)}));
    state.counters["restructure_bytes"] =
        static_cast<double>(export_figure_doc(d).size()) + 4.0 * static_cast<double>(n);

    for (auto _ : state)
    {
        auto r = apply(d, txn({remove_series(mid)}));
        benchmark::DoNotOptimize(r);
        auto undo = apply(d, r.inverse);
        benchmark::DoNotOptimize(undo);
    }
}
BENCHMARK(BM_DocOps_RemoveAndUndo)->Arg(40)->Arg(400)->Unit(benchmark::kMicrosecond);

// ─── Move and undo ──────────────────────────────────────────────────────────

static void BM_DocOps_MoveAndUndo(benchmark::State& state)
{
    const auto   n   = static_cast<size_t>(state.range(0));
    auto         d   = spectra::test::make_ops_document(4, static_cast<int>(n / 4), 1000);
    const NodeId mid = d.series[n / 2].id;

    state.counters["op_bytes"] = estimated_message_size(txn({move_series(mid, d.axes[0], 0)}));
    state.counters["restructure_bytes"] =
        static_cast<double>(export_figure_doc(d).size()) + 4.0 * static_cast<double>(n);

    for (auto _ : state)
    {
        auto r = apply(d, txn({move_series(mid, d.axes[0], 0)}));
        benchmark::DoNotOptimize(r);
        auto undo = apply(d, r.inverse);
        benchmark::DoNotOptimize(undo);
    }
}
BENCHMARK(BM_DocOps_MoveAndUndo)->Arg(40)->Arg(400)->Unit(benchmark::kMicrosecond);

// ─── Create and undo ────────────────────────────────────────────────────────

static void BM_DocOps_CreateAndUndo(benchmark::State& state)
{
    const auto   n   = static_cast<size_t>(state.range(0));
    auto         d   = spectra::test::make_ops_document(4, static_cast<int>(n / 4), 1000);
    const size_t mid = n / 2;
    // A new series like series mid, on axes 1 at position 0.
    const Op create = spectra::test::create_like(d, mid, make_node_id(1, 1), d.axes[1], 0);

    state.counters["op_bytes"] = estimated_message_size(txn({create}));
    double restructure =
        static_cast<double>(export_figure_doc(d).size()) + 4.0 * static_cast<double>(n);
    // Today the new series' samples travel too.
    for (const auto& buf : d.series[mid].samples)
        restructure += static_cast<double>(buf.size());
    state.counters["restructure_bytes"] = restructure;

    for (auto _ : state)
    {
        auto r = apply(d, txn({create}));
        benchmark::DoNotOptimize(r);
        auto undo = apply(d, r.inverse);
        benchmark::DoNotOptimize(undo);
    }
}
BENCHMARK(BM_DocOps_CreateAndUndo)->Arg(40)->Arg(400)->Unit(benchmark::kMicrosecond);

// ─── Export the document ────────────────────────────────────────────────────

static void BM_DocOps_ExportDocument(benchmark::State& state)
{
    const auto n = static_cast<size_t>(state.range(0));
    auto       d = spectra::test::make_ops_document(4, static_cast<int>(n / 4), 1000);

    state.counters["doc_bytes"] = static_cast<double>(export_figure_doc(d).size());

    for (auto _ : state)
    {
        auto bytes = export_figure_doc(d);
        benchmark::DoNotOptimize(bytes.data());
    }
}
BENCHMARK(BM_DocOps_ExportDocument)->Arg(40)->Arg(400)->Unit(benchmark::kMicrosecond);

// ─── What a window does today after a structure change ─────────────────────

static void BM_DocOps_WindowRebuild(benchmark::State& state)
{
    const auto n = static_cast<size_t>(state.range(0));
    auto       d = spectra::test::make_ops_document(4, static_cast<int>(n / 4), 1000);

    for (auto _ : state)
    {
        spectra::Figure fig;
        auto doc = spectra::doc::decode<spectra::doc::fb::FigureDocT>(export_figure_doc(d));
        if (!doc)
        {
            state.SkipWithError("decode failed");
            break;
        }
        auto series = spectra::doc::build_document(*doc, fig);
        if (!series)
        {
            state.SkipWithError("build failed");
            break;
        }
        for (size_t i = 0; i < d.series.size(); ++i)
        {
            if ((*series)[i] == nullptr)
                continue;
            for (const auto& buf : d.series[i].samples)
                spectra::doc::apply_samples(buf, *(*series)[i]);
        }
        spectra::doc::finish_document(*doc, *series);
        benchmark::DoNotOptimize(series);
    }
}
BENCHMARK(BM_DocOps_WindowRebuild)->Arg(40)->Arg(400)->Unit(benchmark::kMicrosecond);

// ─── One remote commit under a pending local edit ───────────────────────────

static void BM_DocOps_ReplicaRebase(benchmark::State& state)
{
    const auto   n       = static_cast<size_t>(state.range(0));
    auto         d       = spectra::test::make_ops_document(4, static_cast<int>(n / 4), 1000);
    const NodeId pend_id = d.series[0].id;
    const NodeId rem_id  = d.series[n - 1].id;

    auto pend_txn = txn({move_series(pend_id, d.axes[2], 0)});
    auto pend_inv = apply(d, pend_txn).inverse;   // applied once; keep its inverse
    auto rem_txn  = txn({move_series(rem_id, d.axes[1], 0)});

    for (auto _ : state)
    {
        auto rw = apply(d, pend_inv);   // rewind the pending edit
        benchmark::DoNotOptimize(rw);
        auto r = apply(d, rem_txn);   // the remote move, then its inverse ...
        benchmark::DoNotOptimize(r);
        rem_txn = std::move(r.inverse);   // ... the latest inverse is the next remote
        auto p  = apply(d, pend_txn);     // reapply the pending edit
        benchmark::DoNotOptimize(p);
        pend_inv = std::move(p.inverse);
    }
}
BENCHMARK(BM_DocOps_ReplicaRebase)->Arg(40)->Arg(400)->Unit(benchmark::kMicrosecond);