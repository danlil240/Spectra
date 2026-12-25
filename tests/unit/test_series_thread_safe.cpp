// test_series_thread_safe.cpp — Multi-threaded tests for Series thread-safe mode.

#include <gtest/gtest.h>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>

#include <atomic>
#include <thread>
#include <vector>

using namespace spectra;

// ═══════════════════════════════════════════════════════════════════════════════
// LineSeries thread-safe mode
// ═══════════════════════════════════════════════════════════════════════════════

TEST(SeriesThreadSafe, DefaultIsNotThreadSafe)
{
    LineSeries s;
    EXPECT_FALSE(s.is_thread_safe());
}

TEST(SeriesThreadSafe, EnableThreadSafe)
{
    LineSeries s;
    s.set_thread_safe(true);
    EXPECT_TRUE(s.is_thread_safe());
}

TEST(SeriesThreadSafe, AppendRoutesToPending)
{
    LineSeries s;
    s.set_thread_safe(true);
    s.clear_dirty();

    s.append(1.0f, 10.0f);

    // Data not yet in x_/y_ — still pending
    EXPECT_EQ(s.point_count(), 0u);
    EXPECT_FALSE(s.is_dirty());

    // Commit applies the data
    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.point_count(), 1u);
    EXPECT_FLOAT_EQ(s.x_data()[0], 1.0f);
    EXPECT_FLOAT_EQ(s.y_data()[0], 10.0f);
    EXPECT_TRUE(s.is_dirty());
}

TEST(SeriesThreadSafe, SetXRoutesToPending)
{
    LineSeries s;
    s.set_thread_safe(true);

    std::vector<float> new_x = {1.0f, 2.0f, 3.0f};
    s.set_x(new_x);

    EXPECT_EQ(s.point_count(), 0u);   // Not committed yet

    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.x_data().size(), 3u);
    EXPECT_FLOAT_EQ(s.x_data()[1], 2.0f);
}

TEST(SeriesThreadSafe, SetYRoutesToPending)
{
    LineSeries s;
    s.set_thread_safe(true);

    std::vector<float> new_y = {10.0f, 20.0f};
    s.set_y(new_y);

    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.y_data().size(), 2u);
    EXPECT_FLOAT_EQ(s.y_data()[0], 10.0f);
}

TEST(SeriesThreadSafe, EraseBeforeRoutesToPending)
{
    std::vector<float> init_x = {1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> init_y = {10.0f, 20.0f, 30.0f, 40.0f};
    LineSeries         s(init_x, init_y);
    s.set_thread_safe(true);
    s.clear_dirty();

    size_t result = s.erase_before(3.0f);
    EXPECT_EQ(result, 0u);   // Returns 0 in thread-safe mode

    // Data unchanged until commit
    EXPECT_EQ(s.point_count(), 4u);

    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.point_count(), 2u);
    EXPECT_FLOAT_EQ(s.x_data()[0], 3.0f);
}

TEST(SeriesThreadSafe, CommitPendingReturnsFalseWhenNoPending)
{
    LineSeries s;
    s.set_thread_safe(true);
    EXPECT_FALSE(s.commit_pending());
}

TEST(SeriesThreadSafe, CommitPendingWithoutThreadSafe)
{
    LineSeries s;
    EXPECT_FALSE(s.commit_pending());
}

TEST(SeriesThreadSafe, NonThreadSafeAppendStillDirectlyMutates)
{
    LineSeries s;
    s.clear_dirty();

    s.append(1.0f, 10.0f);
    EXPECT_EQ(s.point_count(), 1u);
    EXPECT_TRUE(s.is_dirty());
}

// ═══════════════════════════════════════════════════════════════════════════════
// ScatterSeries thread-safe mode
// ═══════════════════════════════════════════════════════════════════════════════

TEST(SeriesThreadSafe, ScatterAppendRoutesToPending)
{
    ScatterSeries s;
    s.set_thread_safe(true);
    s.clear_dirty();

    s.append(1.0f, 10.0f);
    EXPECT_EQ(s.point_count(), 0u);

    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.point_count(), 1u);
    EXPECT_TRUE(s.is_dirty());
}

TEST(SeriesThreadSafe, ScatterSetXRoutesToPending)
{
    ScatterSeries s;
    s.set_thread_safe(true);

    std::vector<float> new_x = {5.0f, 6.0f};
    s.set_x(new_x);

    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.x_data().size(), 2u);
}

TEST(SeriesThreadSafe, ScatterPointsGoWithTheirColours)
{
    ScatterSeries            s;
    const std::vector<float> xy     = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    const std::vector<float> values = {0, 10, 20, 30, 40, 50, 60, 70, 80, 90};
    s.set_x(xy);
    s.set_y(xy);
    s.color_values(values).colormap(ColormapType::Viridis);
    ASSERT_TRUE(s.has_colormap());

    s.set_thread_safe(true);
    s.trim_to_max_points(8);
    s.erase_before(3.0f);
    s.erase_after(7.0f);
    EXPECT_EQ(s.point_count(), 10u);
    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.point_count(), 5u);
    EXPECT_TRUE(s.has_colormap());
    ASSERT_EQ(s.color_values_data().size(), 5u);
    EXPECT_EQ(s.color_values_data().front(), 30.0f);
    EXPECT_EQ(s.color_values_data().back(), 70.0f);
    EXPECT_EQ(s.colormap_min(), 30.0f);
    EXPECT_EQ(s.colormap_max(), 70.0f);
}

TEST(SeriesThreadSafe, ChunkedRoutesToPending)
{
    ChunkedLineSeries        s;
    const std::vector<float> xs = {1, 2, 3, 4};
    s.set_thread_safe(true);
    s.append(0.5f, 5.0f);
    s.set_data(xs, xs);
    s.append(5.0f, 5.0f);
    s.append_batch(std::vector<float>{6, 7}, std::vector<float>{6, 7});
    s.append(8.0, 8.0);
    EXPECT_EQ(s.point_count(), 0u);

    EXPECT_TRUE(s.commit_pending());
    ASSERT_EQ(s.point_count(), 8u) << "set_data() replaced the first append";
    EXPECT_EQ(s.x_at(0), 1.0);
    EXPECT_EQ(s.y_at(7), 8.0);
    EXPECT_FALSE(s.commit_pending());

    s.erase_before(2.0f);
    s.erase_after(7.0);
    s.trim_to_max_points(4);
    EXPECT_EQ(s.point_count(), 8u);
    EXPECT_TRUE(s.commit_pending());
    ASSERT_EQ(s.point_count(), 4u);
    EXPECT_EQ(s.x_at(0), 4.0);
    EXPECT_EQ(s.x_at(3), 7.0);
}

// Large x values: the first point picks the offsets, whichever way it comes.
TEST(SeriesThreadSafe, ChunkedPicksTheSameOffsets)
{
    ChunkedLineSeries direct;
    ChunkedLineSeries queued;
    queued.set_thread_safe(true);
    for (auto* s : {&direct, &queued})
        for (int i = 0; i < 3; ++i)
            s->append(1.7e9 + i * 0.001, 1.0);
    EXPECT_TRUE(queued.commit_pending());
    EXPECT_NE(direct.x_offset(), 0.0);
    EXPECT_EQ(queued.x_offset(), direct.x_offset());
    EXPECT_EQ(queued.x_at(2), direct.x_at(2));

    const std::vector<float> xs = {1, 2};
    queued.set_data(xs, xs);
    EXPECT_NE(queued.x_offset(), 0.0) << "goes with the data, not before";
    EXPECT_TRUE(queued.commit_pending());
    EXPECT_EQ(queued.x_offset(), 0.0);
}

TEST(SeriesThreadSafe, ChunkedConcurrentAppend)
{
    constexpr int     THREADS = 4;
    constexpr int     POINTS  = 5000;
    ChunkedLineSeries s;
    s.set_chunk_size(1000);
    s.set_thread_safe(true);
    std::vector<std::thread> threads;
    std::atomic<int>         running{THREADS};
    for (int t = 0; t < THREADS; ++t)
        threads.emplace_back(
            [&]()
            {
                for (int i = 0; i < POINTS; ++i)
                    s.append(static_cast<float>(i), 1.0f);
                --running;
            });
    while (running > 0)
    {
        s.commit_pending();
        EXPECT_LE(s.data_bounds().y_max, 1.0);
        std::this_thread::yield();
    }
    for (auto& t : threads)
        t.join();
    s.commit_pending();
    EXPECT_EQ(s.point_count(), static_cast<std::size_t>(THREADS * POINTS));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Multi-threaded stress tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST(SeriesThreadSafe, ConcurrentAppend)
{
    LineSeries s;
    s.set_thread_safe(true);

    constexpr int num_threads = 4;
    constexpr int appends     = 5000;

    std::vector<std::thread> threads;
    for (int t = 0; t < num_threads; ++t)
    {
        threads.emplace_back(
            [&s, t]()
            {
                for (int i = 0; i < appends; ++i)
                {
                    float val = static_cast<float>(t * appends + i);
                    s.append(val, val * 10.0f);
                }
            });
    }
    for (auto& th : threads)
        th.join();

    EXPECT_TRUE(s.commit_pending());
    EXPECT_EQ(s.point_count(), static_cast<size_t>(num_threads * appends));

    // Verify y values are consistent with x values
    for (size_t i = 0; i < s.point_count(); ++i)
    {
        EXPECT_FLOAT_EQ(s.y_data()[i], s.x_data()[i] * 10.0f);
    }
}

TEST(SeriesThreadSafe, ConcurrentAppendWithIntermediateCommits)
{
    LineSeries s;
    s.set_thread_safe(true);

    constexpr int num_threads = 2;
    constexpr int appends     = 10000;

    std::atomic<int> threads_done{0};

    // Producer threads
    std::vector<std::thread> threads;
    for (int t = 0; t < num_threads; ++t)
    {
        threads.emplace_back(
            [&s, t, &threads_done]()
            {
                for (int i = 0; i < appends; ++i)
                {
                    float val = static_cast<float>(t * appends + i);
                    s.append(val, val);
                }
                threads_done.fetch_add(1, std::memory_order_release);
            });
    }

    // "Main thread" periodically commits while producers are running
    while (threads_done.load(std::memory_order_acquire) < num_threads)
    {
        s.commit_pending();
        std::this_thread::yield();
    }

    for (auto& th : threads)
        th.join();

    // Final commit to get any remaining data
    s.commit_pending();

    EXPECT_EQ(s.point_count(), static_cast<size_t>(num_threads * appends));
}

TEST(SeriesThreadSafe, WakeFnIntegration)
{
    LineSeries s;
    s.set_thread_safe(true);

    int wake_count = 0;
    s.set_wake_fn([&]() { ++wake_count; });

    s.append(1.0f, 2.0f);
    EXPECT_EQ(wake_count, 1);

    s.append(3.0f, 4.0f);
    EXPECT_EQ(wake_count, 1);   // Still pending, no re-wake

    s.commit_pending();

    s.append(5.0f, 6.0f);
    EXPECT_EQ(wake_count, 2);   // New batch triggers wake
}
