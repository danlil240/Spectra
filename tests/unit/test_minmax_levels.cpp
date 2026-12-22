#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <vector>

#include "data/block_bounds.hpp"
#include "data/column.hpp"
#include "data/minmax_levels.hpp"

using namespace spectra::data;

namespace
{

constexpr double NaN = std::numeric_limits<double>::quiet_NaN();

// The answer without levels: MinMaxLevels::find() then reads the samples.
MinMax by_reading(const Column& c, std::uint64_t begin, std::uint64_t end)
{
    return MinMaxLevels{}.find(c, begin, end);
}

// A value with repeats, gaps and infinities.
double random_value(std::mt19937& rng)
{
    const auto r = rng() % 100;
    if (r < 10)
        return NaN;
    if (r == 10)
        return std::numeric_limits<double>::infinity();
    if (r == 11)
        return -std::numeric_limits<double>::infinity();
    return static_cast<double>(static_cast<int>(rng() % 41) - 20) * 0.1;
}

}   // namespace

TEST(MinMaxLevels, FindReadsSamplesWithoutLevels)
{
    Column c(4);
    for (double v : {NaN, 3.0, 1.0, 5.0, 1.0, 5.0, NaN, NaN})
        c.push_back(v);
    const MinMax all = by_reading(c, 0, 8);
    EXPECT_EQ(all.lo, 2u) << "the first of equal values";
    EXPECT_EQ(all.hi, 3u);
    const MinMax gap = by_reading(c, 6, 8);
    EXPECT_EQ(gap.lo, 6u) << "a gap is its first sample";
    EXPECT_EQ(gap.hi, 6u);
}

// Appends and front erases in random order: every range gives what reading its
// samples gives, and the levels are those of a build from scratch.
TEST(MinMaxLevels, StreamedLevelsAnswerLikeTheSamples)
{
    for (const unsigned seed : {1u, 2u, 3u, 4u})
    {
        std::mt19937 rng(seed);
        Column       c(seed % 2 ? 64 : 100);
        MinMaxLevels levels;
        for (int step = 0; step < 300; ++step)
        {
            const std::size_t add = rng() % (step % 20 == 0 ? 700 : 30);
            for (std::size_t i = 0; i < add; ++i)
                c.push_back(random_value(rng));
            if (rng() % 3 == 0)
                c.erase_front(rng() % (step % 50 == 0 ? 5000 : 40));
            if (rng() % 4 == 0)
                continue;   // several changes between two updates
            levels.update(c);
            if (c.empty())
                continue;

            MinMaxLevels fresh;
            fresh.update(c);
            for (int q = 0; q < 10; ++q)
            {
                const std::uint64_t a     = c.first_index() + rng() % c.size();
                const std::uint64_t b     = a + 1 + rng() % (c.first_index() + c.size() - a);
                const MinMax        want  = by_reading(c, a, b);
                const MinMax        got   = levels.find(c, a, b);
                const MinMax        built = fresh.find(c, a, b);
                ASSERT_EQ(got.lo, want.lo) << seed << " " << step << " [" << a << ", " << b << ")";
                ASSERT_EQ(got.hi, want.hi) << seed << " " << step << " [" << a << ", " << b << ")";
                ASSERT_EQ(built.lo, want.lo);
                ASSERT_EQ(built.hi, want.hi);
            }
        }
    }
}

TEST(MinMaxLevels, TakeLittleMemoryAndForgetErasedSamples)
{
    Column       c;
    MinMaxLevels levels;
    c.append(std::vector<float>(1 << 16, 1.0f));
    levels.update(c);
    EXPECT_EQ(levels.level_count(), 14u);                                        // 8 ... 65536
    EXPECT_LE(levels.memory_bytes(), c.size() * 2 * sizeof(float) * 26 / 100);   // of x and y
    c.erase_front((1 << 16) - 100);
    levels.update(c);
    EXPECT_LT(levels.memory_bytes(), 1000u);
}

TEST(BlockBounds, FollowAStreamThatDropsOldSamples)
{
    for (const unsigned seed : {1u, 2u})
    {
        std::mt19937 rng(seed);
        Column       c(1000);
        BlockBounds  bounds;
        for (int step = 0; step < 200; ++step)
        {
            const std::size_t add = rng() % 700;
            for (std::size_t i = 0; i < add; ++i)
                c.push_back(random_value(rng) + 0.001 * step);
            if (rng() % 2 == 0)
                c.erase_front(rng() % (step % 40 == 39 ? 30'000 : 900));
            const double offset = step < 100 ? 0.0 : -1.5;   // moves zero into the data
            Bounds       want;
            for (std::size_t i = 0; i < c.size(); ++i)
                want.add(c[i], offset);
            const Bounds& got = bounds.update(c, offset);
            ASSERT_EQ(got.has, want.has) << step;
            ASSERT_EQ(got.min, want.min) << step;
            ASSERT_EQ(got.max, want.max) << step;
            ASSERT_EQ(got.has_positive, want.has_positive) << step;
            ASSERT_EQ(got.min_positive, want.min_positive) << step;
        }
    }
}
