// Regression tests for chunked REQ_SET_SAMPLES (Python side _send_chunked):
// codec roundtrip of the chunk fields and daemon-side reassembly.

#include <gtest/gtest.h>

#include <cstdint>
#include <utility>
#include <vector>

#include "daemon/python_message_handler.hpp"
#include "ipc/codec.hpp"

namespace ipc = spectra::ipc;
using spectra::daemon::SamplesChunkAssembler;
using Status = SamplesChunkAssembler::Status;

namespace
{

ipc::ReqSetSamplesPayload chunk(uint64_t             figure_id,
                                uint32_t             series_index,
                                std::vector<uint8_t> samples,
                                uint32_t             chunk_index,
                                uint32_t             chunk_count,
                                uint64_t             total_size)
{
    ipc::ReqSetSamplesPayload p;
    p.figure_id    = figure_id;
    p.series_index = series_index;
    p.samples      = std::move(samples);
    p.chunk_index  = chunk_index;
    p.chunk_count  = chunk_count;
    p.total_size   = total_size;
    return p;
}

}   // namespace

// ─── Codec roundtrip ─────────────────────────────────────────────────────────────

TEST(BugfixR2IpcChunk, FbDecodeReadsChunkFields)
{
    auto p    = chunk(7, 3, {1, 2, 3, 4}, 1, 3, 10);
    auto back = ipc::decode_req_set_samples(ipc::encode_req_set_samples(p));
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back->figure_id, 7u);
    EXPECT_EQ(back->series_index, 3u);
    EXPECT_EQ(back->chunk_index, 1u);
    EXPECT_EQ(back->chunk_count, 3u);
    EXPECT_EQ(back->total_size, 10u);
    EXPECT_TRUE(back->is_chunked());
    EXPECT_EQ(back->samples, (std::vector<uint8_t>{1, 2, 3, 4}));
}

TEST(BugfixR2IpcChunk, UnchunkedDecodeDefaults)
{
    ipc::ReqSetSamplesPayload in;
    in.figure_id    = 2;
    in.series_index = 1;
    in.samples      = {5, 6};
    auto p          = ipc::decode_req_set_samples(ipc::encode_req_set_samples(in));
    ASSERT_TRUE(p.has_value());
    EXPECT_FALSE(p->is_chunked());
    EXPECT_EQ(p->chunk_index, 0u);
    EXPECT_EQ(p->samples, in.samples);
}

// ─── Reassembly ─────────────────────────────────────────────────────────────────

TEST(BugfixR2IpcChunk, ReassemblesInOrderChunks)
{
    SamplesChunkAssembler a;
    auto                  r0 = a.add(1, chunk(9, 0, {1, 2}, 0, 3, 6));
    EXPECT_EQ(r0.status, Status::Pending);
    auto r1 = a.add(1, chunk(9, 0, {3, 4}, 1, 3, 6));
    EXPECT_EQ(r1.status, Status::Pending);
    EXPECT_EQ(a.pending_count(), 1u);
    auto r2 = a.add(1, chunk(9, 0, {5, 6}, 2, 3, 6));
    ASSERT_EQ(r2.status, Status::Complete);
    EXPECT_EQ(r2.bytes, (std::vector<uint8_t>{1, 2, 3, 4, 5, 6}));
    EXPECT_EQ(a.pending_count(), 0u);
    EXPECT_EQ(a.pending_bytes(), 0u);
}

TEST(BugfixR2IpcChunk, EncodedChunksReassemble)
{
    SamplesChunkAssembler a;
    auto                  c0 = ipc::decode_req_set_samples(
        ipc::encode_req_set_samples(chunk(4, 2, {1, 2, 3, 4}, 0, 2, 6)));
    auto c1 =
        ipc::decode_req_set_samples(ipc::encode_req_set_samples(chunk(4, 2, {5, 6}, 1, 2, 6)));
    ASSERT_TRUE(c0 && c1);
    EXPECT_EQ(a.add(1, std::move(*c0)).status, Status::Pending);
    auto r = a.add(1, std::move(*c1));
    ASSERT_EQ(r.status, Status::Complete);
    EXPECT_EQ(r.bytes.size(), 6u);
    EXPECT_EQ(r.bytes.back(), 6);
}

TEST(BugfixR2IpcChunk, UnchunkedCompletesImmediately)
{
    SamplesChunkAssembler a;
    auto                  r = a.add(1, chunk(1, 0, {1, 2}, 0, 1, 0));
    ASSERT_EQ(r.status, Status::Complete);
    EXPECT_EQ(r.bytes, (std::vector<uint8_t>{1, 2}));
}

TEST(BugfixR2IpcChunk, OutOfOrderChunkRejectedAndDropped)
{
    SamplesChunkAssembler a;
    EXPECT_EQ(a.add(1, chunk(1, 0, {1, 2}, 0, 3, 6)).status, Status::Pending);
    auto r = a.add(1, chunk(1, 0, {5, 6}, 2, 3, 6));
    EXPECT_EQ(r.status, Status::Error);
    EXPECT_FALSE(r.error.empty());
    EXPECT_EQ(a.pending_count(), 0u);
    // A follow-up chunk without a new chunk 0 is rejected too.
    EXPECT_EQ(a.add(1, chunk(1, 0, {3, 4}, 1, 3, 6)).status, Status::Error);
}

TEST(BugfixR2IpcChunk, ChunkWithoutStartRejected)
{
    SamplesChunkAssembler a;
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 1, 2, 2)).status, Status::Error);
}

TEST(BugfixR2IpcChunk, ChunkZeroRestartsTransfer)
{
    SamplesChunkAssembler a;
    EXPECT_EQ(a.add(1, chunk(1, 0, {9, 9}, 0, 2, 4)).status, Status::Pending);
    EXPECT_EQ(a.add(1, chunk(1, 0, {1, 2}, 0, 2, 4)).status, Status::Pending);
    auto r = a.add(1, chunk(1, 0, {3, 4}, 1, 2, 4));
    ASSERT_EQ(r.status, Status::Complete);
    EXPECT_EQ(r.bytes, (std::vector<uint8_t>{1, 2, 3, 4}));
}

TEST(BugfixR2IpcChunk, OversizeAndMismatchRejected)
{
    SamplesChunkAssembler a(8, 16);
    // total_size over the per-assembly limit.
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 0, 2, 9)).status, Status::Error);
    // Chunk data overruns the declared total.
    EXPECT_EQ(a.add(1, chunk(1, 0, {1, 2, 3}, 0, 2, 4)).status, Status::Pending);
    EXPECT_EQ(a.add(1, chunk(1, 0, {4, 5}, 1, 2, 4)).status, Status::Error);
    EXPECT_EQ(a.pending_count(), 0u);
    // Last chunk leaves the buffer short of total_size.
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 0, 2, 4)).status, Status::Pending);
    EXPECT_EQ(a.add(1, chunk(1, 0, {2}, 1, 2, 4)).status, Status::Error);
    // Metadata changing mid-transfer.
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 0, 3, 3)).status, Status::Pending);
    EXPECT_EQ(a.add(1, chunk(1, 0, {2}, 1, 3, 4)).status, Status::Error);
    EXPECT_EQ(a.pending_bytes(), 0u);
}

TEST(BugfixR2IpcChunk, PendingMemoryIsBounded)
{
    SamplesChunkAssembler a(8, 10);
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 0, 2, 8)).status, Status::Pending);
    EXPECT_EQ(a.pending_bytes(), 8u);
    // A second concurrent transfer would exceed the global pending budget.
    EXPECT_EQ(a.add(1, chunk(1, 1, {1}, 0, 2, 8)).status, Status::Error);
    EXPECT_EQ(a.pending_count(), 1u);
}

TEST(BugfixR2IpcChunk, KeysAreIndependentAndClientsCanBeDropped)
{
    SamplesChunkAssembler a;
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 0, 2, 2)).status, Status::Pending);
    EXPECT_EQ(a.add(2, chunk(1, 0, {7}, 0, 2, 2)).status, Status::Pending);
    EXPECT_EQ(a.add(1, chunk(1, 1, {3}, 0, 2, 2)).status, Status::Pending);
    EXPECT_EQ(a.pending_count(), 3u);

    auto r = a.add(2, chunk(1, 0, {8}, 1, 2, 2));
    ASSERT_EQ(r.status, Status::Complete);
    EXPECT_EQ(r.bytes, (std::vector<uint8_t>{7, 8}));

    a.drop_client(1);
    EXPECT_EQ(a.pending_count(), 0u);
    EXPECT_EQ(a.pending_bytes(), 0u);

    EXPECT_EQ(a.add(3, chunk(1, 0, {1}, 0, 2, 2)).status, Status::Pending);
    EXPECT_EQ(a.add(4, chunk(1, 0, {1}, 0, 2, 2)).status, Status::Pending);
    a.retain_clients({4});
    EXPECT_EQ(a.pending_count(), 1u);
}

TEST(BugfixR2IpcChunk, UnchunkedSupersedesPendingTransfer)
{
    SamplesChunkAssembler a;
    EXPECT_EQ(a.add(1, chunk(1, 0, {1}, 0, 2, 2)).status, Status::Pending);
    EXPECT_EQ(a.add(1, chunk(1, 0, {5, 6}, 0, 1, 0)).status, Status::Complete);
    EXPECT_EQ(a.pending_count(), 0u);
    EXPECT_EQ(a.pending_bytes(), 0u);
}