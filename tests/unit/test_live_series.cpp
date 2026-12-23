// A line that grows for hours while its oldest samples are dropped, as live ROS
// plots do: stored precision, and no sample lost.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <atomic>
#include <thread>
#include <vector>

using namespace spectra;

namespace
{

// Far below the distance of two samples; rounding of a time of days is 1e-10.
constexpr double kTimeError = 1e-9;

double x_at(const LineSeries& s, size_t i)
{
    return s.x_offset() + s.x_at(i);
}

double y_at(const LineSeries& s, size_t i)
{
    return s.y_offset() + s.y_at(i);
}

}   // namespace

TEST(LiveSeries, AKilohertzSeriesKeepsItsTimeStampsAfterHours)
{
    for (const double start_s : {0.0, 5.0 * 3600.0, 240.0 * 3600.0})
    {
        LineSeries s;
        s.append(0.0, -1.0);   // the plot was opened long before
        for (size_t i = 0; i < 100'000; ++i)
        {
            const double t = start_s + static_cast<double>(i) * 1e-3;
            s.append(t, static_cast<double>(i));
            if (i % 16 == 15)
                s.erase_before(t - 30.0);
        }

        const size_t n = s.point_count();
        ASSERT_GT(n, 29'000u) << start_s;
        ASSERT_LT(n, 31'000u) << start_s;
        for (size_t i = 1; i < n; ++i)
        {
            ASSERT_NEAR(x_at(s, i), start_s + y_at(s, i) * 1e-3, kTimeError) << start_s;
            ASSERT_NEAR(x_at(s, i) - x_at(s, i - 1), 1e-3, 2.0 * kTimeError);
        }
    }
}

TEST(LiveSeries, ALatitudeKeepsItsSmallChanges)
{
    LineSeries s;
    for (int i = 0; i < 5000; ++i)
        s.append(i * 0.01, 31.2611234 + i * 1e-9);   // about 0.1 mm a step
    for (size_t i = 0; i < s.point_count(); ++i)
        ASSERT_NEAR(y_at(s, i), 31.2611234 + static_cast<double>(i) * 1e-9, 1e-13);
}

TEST(LiveSeries, SamplesAppendedWhileTheOldestAreDroppedAreKept)
{
    LineSeries        s;
    constexpr int     COUNT = 200'000;
    std::atomic<bool> done{false};
    s.set_thread_safe(true);
    std::thread producer(
        [&]
        {
            for (int i = 0; i < COUNT; ++i)
                s.append(i * 1e-2, static_cast<double>(i));
            done = true;
        });
    while (!done)
    {
        s.commit_pending();
        s.trim_to_max_points(50'000);
    }
    producer.join();
    s.commit_pending();

    const size_t n = s.point_count();
    ASSERT_GE(n, 5000u);
    for (size_t k = 1; k <= 5000; ++k)
    {
        const double i = COUNT - static_cast<double>(k);
        ASSERT_EQ(y_at(s, n - k), i);
        ASSERT_NEAR(x_at(s, n - k), i * 1e-2, kTimeError);
    }
}
