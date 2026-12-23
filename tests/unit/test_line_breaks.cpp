#include <algorithm>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <vector>

#include "data/column.hpp"
#include "data/line_breaks.hpp"

using namespace spectra::data;

namespace
{

constexpr double NaN = std::numeric_limits<double>::quiet_NaN();

// The answer from the samples themselves.
std::vector<std::uint64_t> by_reading(const Column& x, const Column& y, double width)
{
    std::vector<std::uint64_t> out;
    std::size_t                last = y.size();   // the sample before, none yet
    for (std::size_t i = 0; i < y.size(); ++i)
    {
        if (std::isnan(y[i]))
            continue;
        if (last < i && i - last > 1 && x[i] - x[last] > width)
            out.push_back(y.first_index() + last + 1);
        last = i;
    }
    return out;
}

}   // namespace

TEST(LineBreaks, NanAtTheEndsBreaksNothing)
{
    Column x;
    Column y;
    for (double v : {NaN, 1.0, NaN, NaN, 2.0, NaN})
    {
        x.push_back(static_cast<double>(x.size()));
        y.push_back(v);
    }
    LineBreaks breaks;
    breaks.update(x, y);
    EXPECT_EQ(breaks.wider_than(0.0, 0, 6, 100), (std::vector<std::uint64_t>{2}));
    EXPECT_TRUE(breaks.wider_than(3.0, 0, 6, 100).empty()) << "it is 3 wide";

    // The next sample ends the run the last call saw the start of.
    x.push_back(10.0);
    y.push_back(3.0);
    breaks.update(x, y);
    EXPECT_EQ(breaks.wider_than(0.0, 0, 7, 100), (std::vector<std::uint64_t>{2, 5}));
    EXPECT_EQ(breaks.wider_than(3.0, 0, 7, 100), (std::vector<std::uint64_t>{5}));
    EXPECT_EQ(breaks.wider_than(0.0, 3, 7, 100), (std::vector<std::uint64_t>{5}));
    EXPECT_EQ(breaks.wider_than(0.0, 0, 7, 1).size(), 1u);
}

TEST(LineBreaks, DataWithoutNanCostsNothing)
{
    Column x;
    Column y;
    for (int i = 0; i < 10'000; ++i)
    {
        x.push_back(static_cast<double>(i));
        y.push_back(1.0);
    }
    LineBreaks breaks;
    breaks.update(x, y);
    EXPECT_TRUE(breaks.wider_than(0.0, 0, 10'000, 100).empty());
    EXPECT_EQ(breaks.memory_bytes(), 0u);
}

// Appends and front erases in random order give what the samples give.
TEST(LineBreaks, StreamedBreaksAreThoseOfTheSamples)
{
    for (const unsigned seed : {1u, 2u, 3u, 4u})
    {
        std::mt19937 rng(seed);
        Column       x(64);
        Column       y(64);
        LineBreaks   breaks;
        double       t = 0.0;
        for (int step = 0; step < 300; ++step)
        {
            for (unsigned n = rng() % 40; n > 0; --n)
            {
                t += static_cast<double>(1 + rng() % 9);
                x.push_back(t);
                y.push_back(rng() % 4 == 0 ? NaN : 1.0);
            }
            if (rng() % 3 == 0)
            {
                const std::size_t count = rng() % (y.size() + 1);
                x.erase_front(count);
                y.erase_front(count);
            }
            breaks.update(x, y);
            const double width = static_cast<double>(rng() % 30);
            ASSERT_EQ(
                breaks.wider_than(width, y.first_index(), y.first_index() + y.size(), y.size() + 1),
                by_reading(x, y, width))
                << "seed " << seed << ", step " << step;
        }
    }
}
