// test_pending_series_data.cpp — Unit tests for SpinLock and PendingSeriesData.

#include <gtest/gtest.h>
#include <spectra/series.hpp>

#include "core/pending_series_data.hpp"
#include "core/spinlock.hpp"
#include "pending_commit.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

using namespace spectra;

// ═══════════════════════════════════════════════════════════════════════════════
// SpinLock
// ═══════════════════════════════════════════════════════════════════════════════

TEST(SpinLock, LockUnlock)
{
    SpinLock lock;
    lock.lock();
    lock.unlock();
}

TEST(SpinLock, TryLockSucceeds)
{
    SpinLock lock;
    EXPECT_TRUE(lock.try_lock());
    lock.unlock();
}

TEST(SpinLock, TryLockFailsWhenHeld)
{
    SpinLock lock;
    lock.lock();
    EXPECT_FALSE(lock.try_lock());
    lock.unlock();
}

TEST(SpinLock, GuardLocksAndUnlocks)
{
    SpinLock lock;
    {
        SpinLockGuard guard(lock);
        EXPECT_FALSE(lock.try_lock());
    }
    EXPECT_TRUE(lock.try_lock());
    lock.unlock();
}

TEST(SpinLock, ConcurrentIncrement)
{
    SpinLock      lock;
    int           counter     = 0;
    constexpr int num_threads = 4;
    constexpr int increments  = 10000;

    std::vector<std::thread> threads;
    for (int t = 0; t < num_threads; ++t)
    {
        threads.emplace_back(
            [&]()
            {
                for (int i = 0; i < increments; ++i)
                {
                    SpinLockGuard guard(lock);
                    ++counter;
                }
            });
    }
    for (auto& th : threads)
        th.join();

    EXPECT_EQ(counter, num_threads * increments);
}

// ═══════════════════════════════════════════════════════════════════════════════
// PendingSeriesData
// ═══════════════════════════════════════════════════════════════════════════════

TEST(PendingSeriesData, InitialState)
{
    PendingSeriesData pending;
    EXPECT_FALSE(pending.has_pending());
}

TEST(PendingSeriesData, EmptyCommitReturnsFalse)
{
    PendingSeriesData  pending;
    std::vector<float> x, y;
    EXPECT_FALSE(commit(pending, x, y));
}

TEST(PendingSeriesData, AppendAccumulates)
{
    PendingSeriesData  pending;
    std::vector<float> x, y;

    pending.append(1.0f, 10.0f);
    pending.append(2.0f, 20.0f);
    pending.append(3.0f, 30.0f);
    EXPECT_TRUE(pending.has_pending());

    EXPECT_TRUE(commit(pending, x, y));
    EXPECT_EQ(x.size(), 3u);
    EXPECT_EQ(y.size(), 3u);
    EXPECT_FLOAT_EQ(x[0], 1.0f);
    EXPECT_FLOAT_EQ(x[2], 3.0f);
    EXPECT_FLOAT_EQ(y[1], 20.0f);

    EXPECT_FALSE(pending.has_pending());
}

TEST(PendingSeriesData, AppendToExistingData)
{
    PendingSeriesData  pending;
    std::vector<float> x = {0.0f};
    std::vector<float> y = {0.0f};

    pending.append(1.0f, 10.0f);
    EXPECT_TRUE(commit(pending, x, y));
    EXPECT_EQ(x.size(), 2u);
    EXPECT_FLOAT_EQ(x[0], 0.0f);
    EXPECT_FLOAT_EQ(x[1], 1.0f);
}

TEST(PendingSeriesData, ReplaceX)
{
    PendingSeriesData  pending;
    std::vector<float> x = {1.0f, 2.0f};
    std::vector<float> y = {10.0f, 20.0f};

    std::vector<float> new_x = {5.0f, 6.0f, 7.0f};
    pending.replace_x(new_x);
    EXPECT_TRUE(commit(pending, x, y));

    EXPECT_EQ(x.size(), 3u);
    EXPECT_FLOAT_EQ(x[0], 5.0f);
    // y unchanged
    EXPECT_EQ(y.size(), 2u);
}

TEST(PendingSeriesData, ReplaceY)
{
    PendingSeriesData  pending;
    std::vector<float> x = {1.0f, 2.0f};
    std::vector<float> y = {10.0f, 20.0f};

    std::vector<float> new_y = {100.0f};
    pending.replace_y(new_y);
    EXPECT_TRUE(commit(pending, x, y));

    // x unchanged
    EXPECT_EQ(x.size(), 2u);
    EXPECT_EQ(y.size(), 1u);
    EXPECT_FLOAT_EQ(y[0], 100.0f);
}

TEST(PendingSeriesData, EraseBefore)
{
    PendingSeriesData  pending;
    std::vector<float> x = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};

    pending.erase_before(3.0f);
    EXPECT_TRUE(commit(pending, x, y));

    EXPECT_EQ(x.size(), 3u);
    EXPECT_FLOAT_EQ(x[0], 3.0f);
    EXPECT_FLOAT_EQ(y[0], 30.0f);
}

TEST(PendingSeriesData, EraseBeforeNoEffect)
{
    PendingSeriesData  pending;
    std::vector<float> x = {5.0f, 6.0f};
    std::vector<float> y = {50.0f, 60.0f};

    pending.erase_before(1.0f);   // threshold below all data
    // has_pending is true (erase was queued) but commit should detect no removal
    EXPECT_TRUE(pending.has_pending());
    EXPECT_FALSE(commit(pending, x, y));
    EXPECT_EQ(x.size(), 2u);
}

TEST(PendingSeriesData, CommitOrdering_ReplaceThenEraseThenAppend)
{
    PendingSeriesData  pending;
    std::vector<float> x, y;

    // Replace with sorted data
    std::vector<float> new_x = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> new_y = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};
    pending.replace_x(new_x);
    pending.replace_y(new_y);

    // Erase points before 3.0
    pending.erase_before(3.0f);

    // Append two more points
    pending.append(6.0f, 60.0f);
    pending.append(7.0f, 70.0f);

    EXPECT_TRUE(commit(pending, x, y));

    // Expected result: [3, 4, 5, 6, 7]
    ASSERT_EQ(x.size(), 5u);
    EXPECT_FLOAT_EQ(x[0], 3.0f);
    EXPECT_FLOAT_EQ(x[1], 4.0f);
    EXPECT_FLOAT_EQ(x[2], 5.0f);
    EXPECT_FLOAT_EQ(x[3], 6.0f);
    EXPECT_FLOAT_EQ(x[4], 7.0f);

    ASSERT_EQ(y.size(), 5u);
    EXPECT_FLOAT_EQ(y[0], 30.0f);
    EXPECT_FLOAT_EQ(y[4], 70.0f);
}

TEST(PendingSeriesData, SecondCommitReturnsFalse)
{
    PendingSeriesData  pending;
    std::vector<float> x, y;

    pending.append(1.0f, 2.0f);
    EXPECT_TRUE(commit(pending, x, y));
    EXPECT_FALSE(commit(pending, x, y));
}

TEST(PendingSeriesData, WakeFnCalledOnce)
{
    PendingSeriesData pending;
    int               wake_count = 0;
    pending.set_wake_fn([&]() { ++wake_count; });

    pending.append(1.0f, 2.0f);   // false→true: wake
    pending.append(3.0f, 4.0f);   // already true: no wake
    EXPECT_EQ(wake_count, 1);

    // After commit, has_pending goes false
    std::vector<float> x, y;
    commit(pending, x, y);

    // Next mutation triggers wake again
    pending.append(5.0f, 6.0f);
    EXPECT_EQ(wake_count, 2);
}

// The callback makes a system call: the frame loop must not wait for it.
TEST(PendingSeriesData, WakeFnRunsWithoutTheLock)
{
    PendingSeriesData pending;
    std::atomic<bool> in_callback{false}, release{false};
    pending.set_wake_fn(
        [&]()
        {
            in_callback = true;
            while (!release)
                std::this_thread::yield();
        });
    std::thread producer([&]() { pending.append(1.0f, 2.0f); });
    while (!in_callback)
        std::this_thread::yield();

    std::vector<float> x, y;
    auto committed = std::async(std::launch::async, [&]() { return commit(pending, x, y); });
    EXPECT_EQ(committed.wait_for(std::chrono::seconds(5)), std::future_status::ready)
        << "commit() waits for the producer's wake callback";
    release = true;
    producer.join();
    EXPECT_TRUE(committed.get());
    EXPECT_EQ(x.size(), 1u);
}

TEST(PendingSeriesData, ConcurrentAppendAndCommit)
{
    PendingSeriesData  pending;
    std::vector<float> x, y;

    constexpr int num_threads = 4;
    constexpr int appends     = 5000;

    std::vector<std::thread> threads;
    for (int t = 0; t < num_threads; ++t)
    {
        threads.emplace_back(
            [&, t]()
            {
                for (int i = 0; i < appends; ++i)
                {
                    float val = static_cast<float>(t * appends + i);
                    pending.append(val, val * 10.0f);
                }
            });
    }
    for (auto& th : threads)
        th.join();

    EXPECT_TRUE(commit(pending, x, y));
    EXPECT_EQ(x.size(), static_cast<size_t>(num_threads * appends));
    EXPECT_EQ(y.size(), x.size());
}

TEST(PendingSeriesData, EraseAfter)
{
    PendingSeriesData  pending;
    std::vector<float> x = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};

    pending.erase_after(3.0f);
    EXPECT_TRUE(commit(pending, x, y));

    EXPECT_EQ(x.size(), 3u);
    EXPECT_FLOAT_EQ(x.back(), 3.0f);
}

TEST(PendingSeriesData, TrimToMaxPoints)
{
    PendingSeriesData  pending;
    std::vector<float> x = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};

    pending.trim_to_max_points(3);
    EXPECT_TRUE(commit(pending, x, y));

    EXPECT_EQ(x.size(), 3u);
    EXPECT_FLOAT_EQ(x[0], 3.0f);
}

// ─── A thread-safe series ends up like one that is changed directly ──────────

namespace
{
// Runs @p change on a plain and on a thread-safe series and compares them.
template <typename F>
void expect_same_as_direct(F&& change)
{
    const std::vector<float> start = {1.0f, 2.0f, 3.0f};
    LineSeries               direct(start, start);
    LineSeries               queued(start, start);
    queued.set_thread_safe(true);
    change(direct);
    change(queued);
    queued.commit_pending();

    ASSERT_EQ(queued.point_count(), direct.point_count());
    EXPECT_EQ(queued.x_offset(), direct.x_offset());
    EXPECT_EQ(queued.y_offset(), direct.y_offset());
    for (size_t i = 0; i < direct.point_count(); ++i)
    {
        EXPECT_EQ(queued.x_at(i), direct.x_at(i)) << i;
        EXPECT_EQ(queued.y_at(i), direct.y_at(i)) << i;
    }
}
}   // namespace

TEST(PendingSeriesData, ChangesApplyInTheirOrder)
{
    const std::vector<float>  five  = {5.0f, 6.0f};
    const std::vector<double> times = {1766480523.0, 1766480523.5, 1766480524.0};

    // A point appended before a replace does not outlive it.
    expect_same_as_direct(
        [&](LineSeries& s)
        {
            s.append(4.0f, 4.0f);
            s.set_x(five).set_y(five);
            s.append(7.0f, 7.0f);
        });
    // An erase takes points that were appended before it.
    expect_same_as_direct(
        [&](LineSeries& s)
        {
            s.append(4.0f, 4.0f);
            s.append(5.0f, 5.0f);
            s.erase_after(3.5f);
            s.append(3.6f, 6.0f);
        });
    // Each erase counts, not only the last one.
    expect_same_as_direct(
        [&](LineSeries& s)
        {
            s.erase_before(2.5f);
            s.append(4.0f, 4.0f);
            s.erase_before(1.0f);
        });
    // One axis alone keeps what was appended to the other.
    expect_same_as_direct(
        [&](LineSeries& s)
        {
            s.append(4.0f, 4.0f);
            s.set_x(std::vector<float>{10.0f, 20.0f, 30.0f, 40.0f});
        });
    // Offsets that come with doubles.
    expect_same_as_direct(
        [&](LineSeries& s)
        {
            s.set_x(times).set_y(times);
            s.append(1766480525.0, 1.0);
            s.erase_before(1766480523.25);
            s.set_y(five);
            s.set_x(five);
        });
}

TEST(PendingSeriesData, ReplacingAgainAndAgainQueuesOnce)
{
    LineSeries s;
    s.set_thread_safe(true);
    for (int i = 0; i < 3; ++i)
    {
        const std::vector<float> v(static_cast<size_t>(i) + 1, static_cast<float>(i));
        s.append(9.0f, 9.0f);
        s.set_x(v);
        s.set_y(v);
    }
    s.commit_pending();
    ASSERT_EQ(s.point_count(), 3u);
    EXPECT_EQ(s.x_at(2), 2.0);
}
