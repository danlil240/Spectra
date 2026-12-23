#include <algorithm>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <numeric>
#include <vector>

#include "data/column.hpp"

using namespace spectra::data;

// ─── Construction ───────────────────────────────────────────────────────────

TEST(Column, DefaultConstruction)
{
    Column arr;
    EXPECT_EQ(arr.size(), 0u);
    EXPECT_TRUE(arr.empty());
    EXPECT_EQ(arr.chunk_count(), 0u);
    EXPECT_EQ(arr.chunk_size(), Column::DEFAULT_CHUNK_SIZE);
}

TEST(Column, CustomChunkSize)
{
    Column arr(128);
    EXPECT_EQ(arr.chunk_size(), 128u);
}

TEST(Column, SplitsASpanIntoChunks)
{
    std::vector<float> data(500);
    std::iota(data.begin(), data.end(), 0.0f);

    Column arr(128);
    arr.append(data);
    EXPECT_EQ(arr.size(), 500u);
    EXPECT_EQ(arr.chunk_size(), 128u);
    EXPECT_EQ(arr.chunk_count(), 4u);   // 500/128 = 3.9 → 4 chunks
}

// ─── Push back ──────────────────────────────────────────────────────────────

TEST(Column, PushBackSingle)
{
    Column arr(4);
    arr.push_back(1.0f);
    arr.push_back(2.0f);
    arr.push_back(3.0f);

    EXPECT_EQ(arr.size(), 3u);
    EXPECT_FLOAT_EQ(arr[0], 1.0f);
    EXPECT_FLOAT_EQ(arr[1], 2.0f);
    EXPECT_FLOAT_EQ(arr[2], 3.0f);
}

TEST(Column, PushBackCrossesChunkBoundary)
{
    Column arr(4);
    for (int i = 0; i < 10; ++i)
        arr.push_back(static_cast<float>(i));

    EXPECT_EQ(arr.size(), 10u);
    EXPECT_EQ(arr.chunk_count(), 3u);   // 10/4 = 2.5 → 3 chunks

    for (int i = 0; i < 10; ++i)
        EXPECT_FLOAT_EQ(arr[static_cast<std::size_t>(i)], static_cast<float>(i));
}

// ─── Append ─────────────────────────────────────────────────────────────────

TEST(Column, AppendSpan)
{
    Column             arr(4);
    std::vector<float> data = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};
    arr.append(data);

    EXPECT_EQ(arr.size(), 5u);
    EXPECT_FLOAT_EQ(arr[0], 10.0f);
    EXPECT_FLOAT_EQ(arr[4], 50.0f);
}

TEST(Column, AppendMultiple)
{
    Column             arr(4);
    std::vector<float> a = {1.0f, 2.0f, 3.0f};
    std::vector<float> b = {4.0f, 5.0f, 6.0f, 7.0f};
    arr.append(a);
    arr.append(b);

    EXPECT_EQ(arr.size(), 7u);
    for (std::size_t i = 0; i < 7; ++i)
        EXPECT_FLOAT_EQ(arr[i], static_cast<float>(i + 1));
}

// ─── Read ───────────────────────────────────────────────────────────────────

TEST(Column, ReadWithinSingleChunk)
{
    Column arr(8);
    for (int i = 0; i < 5; ++i)
        arr.push_back(static_cast<float>(i * 10));

    const auto buf = arr.read_floats(1, 3);
    ASSERT_EQ(buf.size(), 3u);
    EXPECT_FLOAT_EQ(buf[0], 10.0f);
    EXPECT_FLOAT_EQ(buf[1], 20.0f);
    EXPECT_FLOAT_EQ(buf[2], 30.0f);
}

TEST(Column, ReadAcrossChunkBoundary)
{
    Column arr(4);
    for (int i = 0; i < 10; ++i)
        arr.push_back(static_cast<float>(i));

    const auto buf = arr.read_floats(2, 6);
    ASSERT_EQ(buf.size(), 6u);
    for (std::size_t i = 0; i < 6; ++i)
        EXPECT_FLOAT_EQ(buf[i], static_cast<float>(i + 2));
}

TEST(Column, ReadPastEnd)
{
    Column arr(4);
    for (int i = 0; i < 5; ++i)
        arr.push_back(static_cast<float>(i));

    const auto buf = arr.read_floats(3, 10);
    ASSERT_EQ(buf.size(), 2u);   // Only 2 elements from index 3
    EXPECT_FLOAT_EQ(buf[0], 3.0f);
    EXPECT_FLOAT_EQ(buf[1], 4.0f);
}

TEST(Column, ReadOutOfRange)
{
    Column arr(4);
    arr.push_back(1.0f);

    const auto buf = arr.read_floats(5, 1);
    ASSERT_EQ(buf.size(), 0u);
}

TEST(Column, ReadVec)
{
    Column arr(4);
    for (int i = 0; i < 10; ++i)
        arr.push_back(static_cast<float>(i));

    auto vec = arr.read_floats(2, 5);
    ASSERT_EQ(vec.size(), 5u);
    for (std::size_t i = 0; i < 5; ++i)
        EXPECT_FLOAT_EQ(vec[i], static_cast<float>(i + 2));
}

// ─── Erase front ────────────────────────────────────────────────────────────

TEST(Column, EraseFrontPartialChunk)
{
    Column arr(4);
    for (int i = 0; i < 10; ++i)
        arr.push_back(static_cast<float>(i));

    auto removed = arr.erase_front(2);
    EXPECT_EQ(removed, 2u);
    EXPECT_EQ(arr.size(), 8u);
    EXPECT_FLOAT_EQ(arr[0], 2.0f);
}

TEST(Column, EraseFrontFullChunks)
{
    Column arr(4);
    for (int i = 0; i < 12; ++i)
        arr.push_back(static_cast<float>(i));

    auto removed = arr.erase_front(8);
    EXPECT_EQ(removed, 8u);
    EXPECT_EQ(arr.size(), 4u);
    EXPECT_FLOAT_EQ(arr[0], 8.0f);
    EXPECT_FLOAT_EQ(arr[3], 11.0f);
}

TEST(Column, EraseFrontAll)
{
    Column arr(4);
    for (int i = 0; i < 5; ++i)
        arr.push_back(static_cast<float>(i));

    auto removed = arr.erase_front(10);   // More than size
    EXPECT_EQ(removed, 5u);
    EXPECT_EQ(arr.size(), 0u);
    EXPECT_TRUE(arr.empty());
}

TEST(Column, EraseFrontZero)
{
    Column arr(4);
    arr.push_back(1.0f);

    auto removed = arr.erase_front(0);
    EXPECT_EQ(removed, 0u);
    EXPECT_EQ(arr.size(), 1u);
}

// ─── Clear ──────────────────────────────────────────────────────────────────

TEST(Column, Clear)
{
    Column arr(4);
    for (int i = 0; i < 10; ++i)
        arr.push_back(static_cast<float>(i));

    arr.clear();
    EXPECT_EQ(arr.size(), 0u);
    EXPECT_TRUE(arr.empty());
    EXPECT_EQ(arr.chunk_count(), 0u);
}

// ─── Chunk data access ──────────────────────────────────────────────────────

TEST(Column, ChunkDataAccess)
{
    Column arr(4);
    for (int i = 0; i < 6; ++i)
        arr.push_back(static_cast<float>(i));

    // Two chunks: first has 4 elements, second has 2
    EXPECT_EQ(arr.chunk_count(), 2u);

    auto chunk0 = arr.chunk(0).floats;
    EXPECT_EQ(chunk0.size(), 4u);
    EXPECT_FLOAT_EQ(chunk0[0], 0.0f);
    EXPECT_FLOAT_EQ(chunk0[3], 3.0f);

    auto chunk1 = arr.chunk(1).floats;
    EXPECT_EQ(chunk1.size(), 2u);   // Partial chunk
    EXPECT_FLOAT_EQ(chunk1[0], 4.0f);
    EXPECT_FLOAT_EQ(chunk1[1], 5.0f);
}

// ─── Memory accounting ─────────────────────────────────────────────────────

TEST(Column, MemoryBytes)
{
    Column arr(1024);
    // Empty → 0 bytes
    EXPECT_EQ(arr.memory_bytes(), 0u);

    arr.push_back(1.0f);
    // The first chunk grows with its samples: a short column stays small.
    EXPECT_LE(arr.memory_bytes(), 64 * sizeof(float));
    for (int i = 0; i < 1023; ++i)
        arr.push_back(1.0f);
    EXPECT_EQ(arr.memory_bytes(), 1024 * sizeof(float));
    // The next one is allocated whole, so its samples never move.
    arr.push_back(1.0f);
    EXPECT_EQ(arr.memory_bytes(), 2048 * sizeof(float));
}

// ─── Move semantics ─────────────────────────────────────────────────────────

TEST(Column, MoveConstruction)
{
    Column arr(4);
    for (int i = 0; i < 6; ++i)
        arr.push_back(static_cast<float>(i));

    Column moved(std::move(arr));
    EXPECT_EQ(moved.size(), 6u);
    EXPECT_FLOAT_EQ(moved[0], 0.0f);
    EXPECT_FLOAT_EQ(moved[5], 5.0f);
}

// ─── Large dataset ──────────────────────────────────────────────────────────

TEST(Column, LargeDataset)
{
    const std::size_t N = 100000;
    Column            arr(1024);

    std::vector<float> data(N);
    std::iota(data.begin(), data.end(), 0.0f);
    arr.append(data);

    EXPECT_EQ(arr.size(), N);

    // Verify random access across many chunks
    EXPECT_FLOAT_EQ(arr[0], 0.0f);
    EXPECT_FLOAT_EQ(arr[1023], 1023.0f);
    EXPECT_FLOAT_EQ(arr[1024], 1024.0f);   // Second chunk start
    EXPECT_FLOAT_EQ(arr[N - 1], static_cast<float>(N - 1));

    // Verify read across chunk boundaries
    auto vec = arr.read_floats(1020, 10);
    ASSERT_EQ(vec.size(), 10u);
    for (std::size_t i = 0; i < 10; ++i)
        EXPECT_FLOAT_EQ(vec[i], static_cast<float>(1020 + i));
}

// ─── Doubles ────────────────────────────────────────────────────────────────

TEST(Column, DoublesThatFitStayFloats)
{
    Column c(4);
    for (double v : {0.5,
                     -3.0,
                     1e6,
                     std::numeric_limits<double>::quiet_NaN(),
                     std::numeric_limits<double>::infinity()})
        c.push_back(v);
    EXPECT_FALSE(c.has_doubles());
    EXPECT_EQ(c.memory_bytes(), 8 * sizeof(float));
    EXPECT_EQ(c[2], 1e6);
    EXPECT_TRUE(std::isnan(c[3]));
    EXPECT_TRUE(std::isinf(c[4]));
}

TEST(Column, AChunkTurnsToDoublesWhenAValueNeedsThem)
{
    Column c(4);
    for (float v : {1.5f, 2.5f, 3.5f, 4.5f, 5.5f})
        c.push_back(v);
    c.push_back(0.1);
    c.push_back(6.5f);
    c.push_back(86'400.001);
    c.push_back(7.5f);   // a new chunk goes on with doubles
    c.append(std::vector<float>{8.5f, 9.5f});

    EXPECT_TRUE(c.has_doubles());
    ASSERT_EQ(c.chunk_count(), 3u);
    EXPECT_EQ(c.chunk(0).floats.size(), 4u);
    EXPECT_EQ(c.chunk(0).doubles.size(), 0u);
    EXPECT_EQ(c.chunk(1).floats.size(), 0u);
    EXPECT_EQ(c.chunk(1).doubles.size(), 4u);
    EXPECT_EQ(c.chunk(2).doubles.size(), 3u);
    EXPECT_EQ(c.memory_bytes(), 4 * sizeof(float) + 8 * sizeof(double));

    const std::vector<double> want = {1.5, 2.5, 3.5, 4.5, 5.5, 0.1, 6.5, 86'400.001, 7.5, 8.5, 9.5};
    ASSERT_EQ(c.size(), want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
        EXPECT_EQ(c[i], want[i]) << i;
    EXPECT_EQ(c.read_floats(3, 4), (std::vector<float>{4.5f, 5.5f, 0.1f, 6.5f}));

    c.set_chunk_size(3);   // not a power of two
    ASSERT_EQ(c.size(), want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
        EXPECT_EQ(c[i], want[i]) << i;
    c.clear();
    c.push_back(1.0f);
    EXPECT_FALSE(c.has_doubles());
}

// A copy costs no samples until one of the two changes, and never sees it.
TEST(Column, ACopySharesTheChunksUntilOneChanges)
{
    const auto filled = []
    {
        Column c(4);
        for (int i = 0; i < 10; ++i)
            c.push_back(static_cast<float>(i));
        return c;
    };
    const auto values = [](const Column& c)
    {
        std::vector<double> out;
        for (std::size_t i = 0; i < c.size(); ++i)
            out.push_back(c[i]);
        return out;
    };
    const auto want = values(filled());

    const std::vector<std::pair<const char*, void (*)(Column&)>> changes = {
        {"push", [](Column& c) { c.push_back(10.0f); }},
        {"push double", [](Column& c) { c.push_back(0.1); }},
        {"set", [](Column& c) { c.set(1, 99.0); }},
        {"set double", [](Column& c) { c.set(5, 0.1); }},
        {"erase front", [](Column& c) { c.erase_front(3); }},
        {"erase back", [](Column& c) { c.erase_back(3); }},
        {"clear", [](Column& c) { c.clear(); }},
        {"append", [](Column& c) { c.append(std::vector<float>(9, 1.0f)); }},
        {"chunk size", [](Column& c) { c.set_chunk_size(3); }},
        {"align",
         [](Column& c)
         {
             c.erase_front(3);
             c.align_front();
         }},
    };
    for (const auto& [name, change] : changes)
    {
        SCOPED_TRACE(name);
        Column       column = filled();
        const Column copy   = column;
        for (std::size_t i = 0; i < column.chunk_count(); ++i)
            EXPECT_EQ(column.chunk(i).floats.data(), copy.chunk(i).floats.data());
        change(column);
        EXPECT_EQ(values(copy), want);

        Column alone = filled();
        change(alone);
        EXPECT_EQ(values(column), values(alone));
    }

    // Only the changed chunk is copied.
    Column       column = filled();
    const Column copy   = column;
    column.set(9, 1.0);
    EXPECT_EQ(column.chunk(0).floats.data(), copy.chunk(0).floats.data());
    EXPECT_NE(column.chunk(2).floats.data(), copy.chunk(2).floats.data());
}

TEST(Column, StreamIndexCountsErasedSamples)
{
    Column c(4);
    for (int i = 0; i < 10; ++i)
        c.push_back(static_cast<float>(i));
    c.erase_front(3);
    EXPECT_EQ(c.first_index(), 3u);
    c.erase_front(100);
    EXPECT_EQ(c.first_index(), 10u);
    c.push_back(10.0f);
    EXPECT_EQ(c[0], 10.0);
    EXPECT_EQ(c.first_index(), 10u);
    c.clear();
    EXPECT_EQ(c.first_index(), 0u);
}
