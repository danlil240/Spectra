// A Qt canvas that is being resized keeps drawing: the wait counts from the last rebuild,
// not from the last resize event.

#include <gtest/gtest.h>

#include "adapters/qt/resize_throttle.hpp"

using namespace std::chrono_literals;
using spectra::adapters::qt::k_resize_interval;
using spectra::adapters::qt::resize_wait;

TEST(QtResizeThrottle, ASteadyDragIsFollowed)
{
    const auto start    = std::chrono::steady_clock::time_point{} + 10s;
    auto       last     = start - 1s;
    int        rebuilds = 0;
    for (auto t = start; t < start + 1s; t += 8ms)   // a resize event every 8 ms
        if (resize_wait(t, last) == 0ms)
        {
            last = t;
            ++rebuilds;
        }
    EXPECT_GE(rebuilds, 20);
    EXPECT_LE(rebuilds, 1000 / k_resize_interval.count() + 1);
}

TEST(QtResizeThrottle, TheWaitEndsOneIntervalAfterTheLastRebuild)
{
    const auto last = std::chrono::steady_clock::time_point{} + 10s;
    EXPECT_EQ(resize_wait(last, last), k_resize_interval);
    EXPECT_EQ(resize_wait(last + 10ms, last), k_resize_interval - 10ms);
    EXPECT_EQ(resize_wait(last + k_resize_interval, last), 0ms);
    EXPECT_EQ(resize_wait(last + 5s, last), 0ms);
}
