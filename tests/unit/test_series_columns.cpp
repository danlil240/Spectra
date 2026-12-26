// The samples of line and scatter series: chunks of floats or doubles behind the
// series' offsets, read in full precision or as one float array.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <new>
#include <numeric>
#include <random>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "core/series_columns.hpp"
#include "data/line_decimation.hpp"
#include "data/sample_view.hpp"

using namespace spectra;
using data::Column;
using data::SampleView;
using detail::SeriesColumns;

namespace
{

std::atomic<std::size_t> bytes_allocated{0};   // by this program so far

}   // namespace

// Not inlined: GCC would see free() on a pointer from operator new and warn.
#if defined(__GNUC__)
    #define NOT_INLINED __attribute__((noinline))
#else
    #define NOT_INLINED
#endif

// Freed memory often comes back at the same address, so only counting shows
// whether something was allocated.
NOT_INLINED void* operator new(std::size_t n)
{
    bytes_allocated += n;
    if (void* p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
NOT_INLINED void* operator new(std::size_t n, const std::nothrow_t&) noexcept
{
    bytes_allocated += n;
    return std::malloc(n ? n : 1);
}
NOT_INLINED void operator delete(void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}
NOT_INLINED void operator delete(void* p) noexcept
{
    std::free(p);
}
NOT_INLINED void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}

namespace
{

constexpr float  NaN   = std::numeric_limits<float>::quiet_NaN();
constexpr double EPOCH = 1'700'000'000.0;
constexpr double DAY   = 86'400.0;
constexpr int    TAIL  = 10'000;

std::vector<double> read(const SampleView& v)
{
    std::vector<double> out;
    for (std::size_t i = 0; i < v.size(); ++i)
        out.push_back(v[i]);
    return out;
}

std::vector<float> to_vector(std::span<const float> v)
{
    return {v.begin(), v.end()};
}

// A sample, then 1 kHz over ten seconds a day later.
std::pair<std::vector<double>, std::vector<double>> a_day()
{
    std::vector<double> x = {EPOCH};
    std::vector<double> y = {0.0};
    for (int i = 0; i < TAIL; ++i)
    {
        x.push_back(EPOCH + DAY + i * 1e-3);
        y.push_back(i % 2 ? 1.0 : -1.0);
    }
    return {x, y};
}

template <typename S>
void expect_a_day(const S& s, const char* how)
{
    SCOPED_TRACE(how);
    ASSERT_EQ(s.point_count(), static_cast<std::size_t>(TAIL) + 1);
    EXPECT_TRUE(s.x_is_sorted());
    for (int i = 0; i < TAIL; ++i)
        ASSERT_NEAR(s.x_offset() + s.x_at(static_cast<std::size_t>(i) + 1),
                    EPOCH + DAY + i * 1e-3,
                    1e-6);
}

template <typename S>
class DayLongSeries : public testing::Test
{
};
using PointSeries = testing::Types<LineSeries, ScatterSeries>;
TYPED_TEST_SUITE(DayLongSeries, PointSeries);

template <typename Samples>
class OwnSamples : public testing::Test
{
};
using SampleVectors = testing::Types<std::vector<float>, std::vector<double>>;
TYPED_TEST_SUITE(OwnSamples, SampleVectors);

}   // namespace

// ─── Column: changes other than at the end ──────────────────────────────────

TEST(ColumnEdits, MatchAVectorWhateverIsDone)
{
    std::mt19937 rng(11);
    for (const std::size_t chunk_size : {1u, 3u, 8u, 64u})
    {
        Column              column(chunk_size);
        std::vector<double> want;
        std::uint64_t       erased = 0;
        for (int step = 0; step < 3000; ++step)
        {
            const std::size_t n     = rng() % 20;
            const double      value = rng() % 4 ? static_cast<double>(rng() % 100) : 0.1 * step;
            switch (rng() % 10)
            {
                case 0:
                case 1:
                    column.push_back(value);
                    want.push_back(value);
                    break;
                case 2:
                {
                    const std::vector<double> batch(n, value);
                    column.append(batch);
                    want.insert(want.end(), batch.begin(), batch.end());
                    break;
                }
                case 3:
                {
                    const std::vector<float> batch(n, static_cast<float>(step));
                    column.append(batch);
                    want.insert(want.end(), batch.begin(), batch.end());
                    break;
                }
                case 4:
                    if (!want.empty())
                    {
                        const std::size_t i = rng() % want.size();
                        column.set(i, value);
                        want[i] = value;
                    }
                    break;
                case 5:
                {
                    const std::size_t gone = std::min(n, want.size());
                    ASSERT_EQ(column.erase_back(n), gone);
                    want.resize(want.size() - gone);
                    break;
                }
                case 6:
                {
                    const std::size_t gone = std::min(n, want.size());
                    ASSERT_EQ(column.erase_front(n), gone);
                    want.erase(want.begin(), want.begin() + static_cast<std::ptrdiff_t>(gone));
                    erased += gone;
                    break;
                }
                case 7:
                {
                    std::vector<double> all(4 * n);
                    for (double& v : all)
                        v = rng() % 40 ? static_cast<double>(rng() % 100) : value;
                    const double origin = rng() % 2 ? 0.5 : 0.0;
                    column.assign(all, origin);
                    want.clear();
                    for (const double v : all)
                        want.push_back(v - origin);
                    erased = 0;
                    Column anew(chunk_size);
                    anew.append(want);
                    ASSERT_EQ(column.has_doubles(), anew.has_doubles());
                    ASSERT_EQ(column.has_values(), anew.has_values());
                    ASSERT_LE(column.memory_bytes(), 3 * anew.memory_bytes());
                    break;
                }
                case 8:
                {
                    std::vector<float> all(4 * n);
                    for (float& v : all)
                        v = static_cast<float>(rng() % 100);
                    column.assign(all);
                    want.assign(all.begin(), all.end());
                    erased = 0;
                    Column anew(chunk_size);
                    anew.append(all);
                    ASSERT_FALSE(column.has_doubles());
                    ASSERT_EQ(column.has_values(), anew.has_values());
                    ASSERT_LE(column.memory_bytes(), 3 * anew.memory_bytes());
                    break;
                }
                default:
                    column.align_front();
                    ASSERT_EQ(column.front_chunk_count(), std::min(chunk_size, want.size()));
                    break;
            }
            ASSERT_EQ(read(column), want) << "chunks of " << chunk_size << ", step " << step;
            ASSERT_EQ(column.first_index(), erased);
        }
    }
}

TEST(ColumnEdits, NewDataGoesIntoTheMemoryThatIsThere)
{
    const std::vector<double> small(10'000, 0.5);
    const std::vector<double> precise(10'000, 0.1);
    std::vector<double>       late = small;   // needs doubles from here on
    late[9'000]                    = 0.1;

    Column column(4096);
    column.assign(small);
    const float* floats = column.chunk(1).floats.data();
    column.assign(small, 0.25);
    EXPECT_EQ(column.chunk(1).floats.data(), floats);
    EXPECT_EQ(column[9'999], 0.25);

    column.assign(late);
    EXPECT_EQ(column.chunk(1).floats.data(), floats);
    ASSERT_EQ(column.chunk(2).doubles.size(), 10'000u - 2 * 4096u);
    EXPECT_EQ(read(column), late);

    column.assign(precise);
    const double* doubles = column.chunk(1).doubles.data();
    column.assign(precise, 0.05);
    EXPECT_EQ(column.chunk(1).doubles.data(), doubles);
    // The new data may be part of the old.
    column.assign(column.chunk(1).doubles.subspan(100));
    EXPECT_EQ(read(column), std::vector<double>(3996, 0.1 - 0.05));

    column.assign(std::vector<float>(5000, 2.5f));
    column.assign(column.chunk(1).floats.subspan(4));
    EXPECT_EQ(read(column), std::vector<double>(900, 2.5));
    column.assign(std::vector<double>(3996, 0.1 - 0.05));

    // Not into the memory that a copy reads.
    const Column copy = column;
    column.assign(small);
    EXPECT_EQ(read(copy), std::vector<double>(3996, 0.1 - 0.05));
    EXPECT_EQ(read(column), small);

    column.assign(std::vector<double>(3, 1.0));
    EXPECT_LE(column.memory_bytes(), 64u) << "of a short column after a long one";
}

TEST(ColumnEdits, NewFloatsGoIntoTheMemoryThatIsThere)
{
    const std::vector<float> ones(10'000, 1.0f);
    std::vector<float>       twos(10'000, 2.0f);
    twos[5'000] = std::numeric_limits<float>::quiet_NaN();

    Column column(4096);
    column.assign(ones);
    std::size_t before = bytes_allocated;
    column.assign(twos);
    EXPECT_LT(bytes_allocated - before, 1'000u) << "for 40 000 bytes of samples";
    EXPECT_EQ(column.chunk_count(), 3u);
    EXPECT_EQ(column.size(), 10'000u);
    EXPECT_EQ(column[4'999], 2.0);
    EXPECT_TRUE(std::isnan(column[5'000]));
    EXPECT_EQ(column[9'999], 2.0);

    // Fewer samples than before.
    before = bytes_allocated;
    column.assign(std::span(ones).first(9'500));
    EXPECT_LT(bytes_allocated - before, 1'000u);
    EXPECT_EQ(read(column), std::vector<double>(9'500, 1.0));

    // The new data may be part of the old, at the same place in a chunk or not.
    std::vector<float> steps(10'000);
    std::iota(steps.begin(), steps.end(), 0.0f);
    column.assign(steps);
    column.assign(column.chunk(0).floats.subspan(10));
    ASSERT_EQ(column.size(), 4'086u);
    EXPECT_EQ(column[0], 10.0);
    EXPECT_EQ(column[4'085], 4'095.0);

    // Not into the memory that a copy reads.
    column.assign(ones);
    const Column copy = column;
    column.assign(steps);
    EXPECT_EQ(read(copy), std::vector<double>(10'000, 1.0));
    EXPECT_EQ(column[9'999], 9'999.0);

    // Floats after doubles are floats again.
    column.assign(std::vector<double>(10'000, 0.1));
    ASSERT_TRUE(column.has_doubles());
    column.assign(ones);
    EXPECT_FALSE(column.has_doubles());
    EXPECT_EQ(read(column), std::vector<double>(10'000, 1.0));

    column.assign(std::vector<float>(3, 1.0f));
    EXPECT_LE(column.memory_bytes(), 64u) << "of a short column after a long one";
}

TEST(ColumnEdits, AShortColumnStaysSmall)
{
    Column column;
    for (int i = 0; i < 10; ++i)
        column.push_back(static_cast<float>(i));
    EXPECT_LE(column.memory_bytes(), 16 * sizeof(float));

    // A window that slides over a long stream does not collect what it dropped.
    for (int i = 0; i < 200'000; ++i)
    {
        column.push_back(static_cast<float>(i));
        column.erase_front(column.size() - 10);
    }
    EXPECT_LE(column.memory_bytes(), 16'384 * sizeof(float));
}

// ─── M4Blocks ───────────────────────────────────────────────────────────────

// Filling the blocks costs as much again as the scan.  A live plot replaces its
// data in every frame, so blocks filled for one frame would never be used.
TEST(M4Blocks, AreFilledOnlyWhenTheSameDataIsDrawnAgain)
{
    std::vector<float> values(100'000);
    std::iota(values.begin(), values.end(), 0.0f);
    const SampleView y(values);

    data::M4Blocks blocks;
    const auto     bytes_for_a_pass = [&](std::uint64_t edition)
    {
        const std::size_t before = bytes_allocated;
        blocks.follow(edition, 0);
        for (std::size_t at = 0; at < values.size(); at += 10'000)
        {
            const data::M4Extrema e = blocks.extrema(y, at, at + 10'000);
            EXPECT_TRUE(e.finite);
            EXPECT_EQ(e.lo, at);
            EXPECT_EQ(e.hi, at + 9'999);
        }
        return bytes_allocated - before;
    };
    EXPECT_EQ(bytes_for_a_pass(1), 0u);
    EXPECT_EQ(bytes_for_a_pass(2), 0u) << "new data";
    EXPECT_GT(bytes_for_a_pass(2), 0u) << "the same data, as when panning";
    EXPECT_EQ(bytes_for_a_pass(2), 0u) << "the blocks are there";
    EXPECT_EQ(bytes_for_a_pass(3), 0u) << "new data";
}

// ─── SampleView ─────────────────────────────────────────────────────────────

TEST(SampleViews, ReadArraysAndColumnsAlike)
{
    std::vector<float> floats(50);
    std::iota(floats.begin(), floats.end(), 0.0f);
    Column one, chunks(8), doubles(8);
    one.append(floats);
    chunks.append(floats);
    doubles.append(floats);
    doubles.set(20, 20.1);

    EXPECT_TRUE(SampleView(floats).contiguous());
    EXPECT_TRUE(SampleView(one).contiguous());
    EXPECT_FALSE(SampleView(chunks).contiguous());
    EXPECT_FALSE(SampleView(chunks).has_doubles());
    EXPECT_TRUE(SampleView(doubles).has_doubles());

    for (const SampleView& v :
         {SampleView(floats), SampleView(one), SampleView(chunks), SampleView(doubles)})
    {
        ASSERT_EQ(v.size(), 50u);
        EXPECT_EQ(v.lower_bound(17.0), 17u);
        EXPECT_EQ(v.upper_bound(17.0), 18u);
        EXPECT_EQ(v.lower_bound(16.5), 17u);
        EXPECT_EQ(v.lower_bound(-1.0), 0u);
        EXPECT_EQ(v.upper_bound(100.0), 50u);
        const SampleView part = v.subview(5, 20).subview(2, 10);
        ASSERT_EQ(part.size(), 10u);
        EXPECT_EQ(part[0], 7.0);
        EXPECT_EQ(part[9], 16.0);
        std::vector<double> seen;
        part.for_each_run(1,
                          100,
                          [&](auto run, std::size_t at)
                          {
                              EXPECT_EQ(at, seen.size() + 1);
                              seen.insert(seen.end(), run.begin(), run.end());
                          });
        EXPECT_EQ(seen, read(part.subview(1, 9)));
    }
    EXPECT_FALSE(SampleView{});
    EXPECT_FALSE(SampleView(Column{}));
    EXPECT_EQ(SampleView(Column{}).lower_bound(0.0), 0u);
}

// ─── The float copy ─────────────────────────────────────────────────────────

TEST(SeriesColumnsFloats, AreTheStoredSamplesUnlessTheyNeedACopy)
{
    SeriesColumns c;
    EXPECT_TRUE(c.x_floats().empty());
    for (float v : {1.0f, 2.0f, 3.0f})
        c.append(v, v);
    const std::size_t before = c.memory_bytes();
    EXPECT_EQ(c.x_floats().data(), c.x().chunk(0).floats.data());
    EXPECT_EQ(c.memory_bytes(), before);

    c.append(3.1, 4.1);
    EXPECT_EQ(to_vector(c.x_floats()), (std::vector<float>{1.0f, 2.0f, 3.0f, 3.1f}));
    EXPECT_EQ(to_vector(c.y_floats()), (std::vector<float>{1.0f, 2.0f, 3.0f, 4.1f}));
}

TEST(SeriesColumnsFloats, FollowAStreamThatDropsOldSamples)
{
    std::mt19937        rng(3);
    SeriesColumns       c;
    std::vector<double> want;
    for (int i = 0; i < 5000; ++i)
    {
        const double v = i * 0.1;
        c.append(v, -v);
        want.push_back(v);
        if (rng() % 3 == 0)
        {
            const std::size_t gone = rng() % 5;
            const std::size_t n    = std::min(gone, want.size());
            c.trim(want.size() - n);
            want.erase(want.begin(), want.begin() + static_cast<std::ptrdiff_t>(n));
        }
        if (rng() % 7 == 0)
        {
            const std::vector<float> floats(want.begin(), want.end());
            ASSERT_EQ(to_vector(c.x_floats()), floats) << i;
        }
        if (i == 2500 || i == 3500)   // edits show too
        {
            ASSERT_TRUE(c.set_x_at(want.size() / 2, 7.7));
            want[want.size() / 2] = 7.7;
            ASSERT_EQ(c.x_floats()[want.size() / 2], 7.7f);
        }
    }
}

// ─── Columns of different length, thresholds, copies ────────────────────────

TEST(SeriesColumnsPoints, XAndYCanBeReplacedOneAtATime)
{
    SeriesColumns            c;
    const std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f};
    const std::vector<float> y = {5.0f, 6.0f};
    c.set_x(x);
    EXPECT_EQ(c.point_count(), 0u);
    c.set_y(y);
    EXPECT_EQ(c.point_count(), 2u);
    EXPECT_EQ(c.erase_after(0.5f), 1u);   // the x without a y stay
    EXPECT_EQ(to_vector(c.x_floats()), (std::vector<float>{0.0f, 2.0f, 3.0f}));
    EXPECT_EQ(to_vector(c.y_floats()), (std::vector<float>{5.0f}));
    EXPECT_FALSE(c.set_y_at(1, 1.0));
}

TEST(SeriesColumnsPoints, AFloatThresholdMeansTheRoundedValue)
{
    // 0.1f is above 0.1: a caller that passes the float it read keeps the sample.
    for (const bool before : {true, false})
    {
        SeriesColumns c;
        for (double x : {0.0, 0.1, 0.2, 0.3})
            c.append(x, x);
        const float seen = c.x_floats()[1];
        ASSERT_EQ(seen, 0.1f);
        if (before)
        {
            EXPECT_EQ(c.erase_before(seen), 1u);
            EXPECT_EQ(c.x()[0], 0.1);
        }
        else
        {
            EXPECT_EQ(c.erase_after(seen), 2u);
            EXPECT_EQ(c.x()[1], 0.1);
        }
    }
    SeriesColumns c;
    for (double x : {0.0, 0.1, 0.2, 0.3})
        c.append(x, x);
    EXPECT_EQ(c.erase_before(0.1000000001), 2u);
    EXPECT_EQ(c.erase_after(0.25), 1u);
    EXPECT_EQ(c.point_count(), 1u);
}

TEST(SeriesColumnsPoints, BoundsFollowEveryChange)
{
    SeriesColumns c;
    for (int i = 0; i < 20'000; ++i)
        c.append(static_cast<float>(i), i == 9000 ? 50.0f : (i % 100 == 0 ? NaN : 1.0f));
    EXPECT_EQ(c.x_bounds(0.0).max, 19'999.0);
    EXPECT_EQ(c.y_bounds(0.0).max, 50.0);
    ASSERT_TRUE(c.set_y_at(9000, 2.0));
    EXPECT_EQ(c.y_bounds(0.0).max, 2.0);
    ASSERT_TRUE(c.set_y_at(15, -3.0));
    EXPECT_EQ(c.y_bounds(0.0).min, -3.0);
    c.erase_first(16);
    EXPECT_EQ(c.y_bounds(0.0).min, 1.0);
    EXPECT_EQ(c.x_bounds(0.0).min, 16.0);
    c.erase_after(100.0);
    EXPECT_EQ(c.x_bounds(0.0).max, 100.0);
    EXPECT_FALSE(SeriesColumns{}.x_bounds(0.0).has);
}

TEST(SeriesColumnsPoints, ACopiedSeriesHasItsOwnSamples)
{
    const auto [x, y] = a_day();
    LineSeries line;
    line.set_x(std::span<const double>(x));
    line.set_y(std::span<const double>(y));
    const LineSeries copy = line;
    line.append(EPOCH + 2 * DAY, 9.0);
    line.set_point_y(3, 42.0f);
    expect_a_day(copy, "copy");
    EXPECT_EQ(copy.y_at(3), y[3]);
    EXPECT_EQ(copy.x_data().size(), x.size());
    LineSeries assigned;
    assigned.append(1.0f, 1.0f);
    assigned = copy;
    expect_a_day(assigned, "assigned");
}

// The program may keep a part of a series: the samples it passes are the ones that
// are replaced.
TYPED_TEST(OwnSamples, CanReplaceTheSeries)
{
    using T = typename TypeParam::value_type;
    // Off by a third, so that a T of double is stored as double.
    std::vector<T> x = {T(0), T(6), T(2), T(3), T(4)};
    for (T& v : x)
        v += T(1) / T(3);
    const auto stored = [](const SampleChunk& chunk)
    {
        if constexpr (std::is_same_v<T, double>)
            return chunk.doubles();
        else
            return chunk.floats();
    };
    for (std::size_t from = 0; from < x.size(); ++from)
    {
        SCOPED_TRACE(from);
        const std::vector<double> rest(x.begin() + static_cast<std::ptrdiff_t>(from), x.end());
        LineSeries                line;
        line.set_x(std::span<const T>(x));
        line.set_y(std::span<const T>(x));
        line.set_x(stored(line.x_chunk(0)).subspan(from));
        line.set_y(stored(line.y_chunk(0)).subspan(from));
        ASSERT_EQ(line.point_count(), rest.size());
        for (std::size_t i = 0; i < rest.size(); ++i)
        {
            EXPECT_EQ(line.x_offset() + line.x_at(i), rest[i]) << i;
            EXPECT_EQ(line.y_offset() + line.y_at(i), rest[i]) << i;
        }
        EXPECT_EQ(line.columns().x_sorted(), std::is_sorted(rest.begin(), rest.end()));
    }
}

// ─── Long streams ───────────────────────────────────────────────────────────

// Floats relative to one offset step by 8 ms after a day.
TYPED_TEST(DayLongSeries, TimesStayApartHoweverTheyArrive)
{
    const auto [x, y] = a_day();
    {
        TypeParam s;
        for (std::size_t i = 0; i < x.size(); ++i)
            s.append(x[i], y[i]);
        expect_a_day(s, "append");
    }
    {
        TypeParam s;
        s.set_x(std::span<const double>(x));
        s.set_y(std::span<const double>(y));
        expect_a_day(s, "set");
        if constexpr (std::is_same_v<TypeParam, LineSeries>)   // scatter keeps its points
        {
            EXPECT_EQ(s.erase_before(EPOCH + DAY + 5.0005), 5002u);
            EXPECT_NEAR(s.x_offset() + s.x_at(0), EPOCH + DAY + 5.001, 1e-6);
        }
    }
    {
        TypeParam s;
        s.set_thread_safe(true);
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            s.append(x[i], y[i]);
            if (i % 1000 == 0)
                s.commit_pending();
        }
        s.commit_pending();
        expect_a_day(s, "thread-safe append");
    }
    {
        TypeParam s;
        s.set_thread_safe(true);
        s.set_x(std::span<const double>(x));
        s.set_y(std::span<const double>(y));
        s.commit_pending();
        expect_a_day(s, "thread-safe set");
    }
}

TYPED_TEST(DayLongSeries, FloatReadersGetTheRoundedSamples)
{
    const auto [x, y] = a_day();
    TypeParam s;
    for (std::size_t i = 0; i < x.size(); ++i)
        s.append(x[i], y[i]);
    ASSERT_EQ(s.x_data().size(), x.size());
    for (std::size_t i = 0; i < x.size(); i += 13)
        ASSERT_EQ(s.x_data()[i], static_cast<float>(x[i] - s.x_offset()));

    // Chunk by chunk, x and y of one point are at the same place.
    std::size_t n = 0;
    for (std::size_t c = 0; c < s.storage_chunk_count(); ++c)
    {
        const SampleChunk xs = s.x_chunk(c);
        const SampleChunk ys = s.y_chunk(c);
        ASSERT_EQ(xs.size(), ys.size());
        for (std::size_t k = 0; k < xs.size(); ++k, ++n)
        {
            ASSERT_EQ(xs[k], s.x_at(n));
            ASSERT_EQ(ys[k], s.y_at(n));
        }
    }
    EXPECT_EQ(n, s.point_count());
}

// A stream picks an offset from its first sample; floats that then replace the
// samples are not relative to it.
TYPED_TEST(DayLongSeries, FloatsAfterAStreamAreWhereTheySay)
{
    const std::vector<float> x = {1.0f, 2.0f};
    const std::vector<float> y = {5.0f, 6.0f};
    for (const bool thread_safe : {false, true})
    {
        SCOPED_TRACE(thread_safe);
        TypeParam s;
        s.set_thread_safe(thread_safe);
        s.append(EPOCH, 2000.0);
        s.commit_pending();
        ASSERT_EQ(s.x_offset(), EPOCH);
        ASSERT_EQ(s.y_offset(), 2000.0);
        s.set_x(x);
        s.set_y(y);
        s.commit_pending();
        EXPECT_EQ(s.x_offset() + s.x_at(1), 2.0);
        EXPECT_EQ(s.y_offset() + s.y_at(1), 6.0);

        // An offset that the program set stays.
        s.x_offset(100.0);
        s.set_x(x);
        s.commit_pending();
        EXPECT_EQ(s.x_offset(), 100.0);
    }
}

// Gaps at the start of a stream do not decide about its offset.
TYPED_TEST(DayLongSeries, TheFirstValueOfAStreamPicksTheOffset)
{
    const double gap = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    TypeParam    s;
    s.append(EPOCH, gap);
    s.append(EPOCH + 1.0, inf);
    s.append(EPOCH + 2.0, 1.7e9 + 0.125);
    s.append(EPOCH + 3.0, 1.7e9 + 0.25);
    EXPECT_EQ(s.y_offset(), 1.7e9 + 0.125);
    EXPECT_EQ(s.y_data()[3], 0.125f);
    EXPECT_TRUE(std::isnan(s.y_at(0)));

    TypeParam small;
    small.append(gap, 1.0);
    small.append(5.0, gap);
    small.append(EPOCH, 2000.0);
    EXPECT_EQ(small.x_offset(), 0.0);
    EXPECT_EQ(small.y_offset(), 0.0);
}

TYPED_TEST(DayLongSeries, AutoscaleSeesTheNewestSample)
{
    const auto [x, y] = a_day();
    Figure  fig({.width = 400, .height = 300});
    auto&   ax = fig.subplot(1, 1, 1);
    Series* s  = nullptr;
    if constexpr (std::is_same_v<TypeParam, LineSeries>)
        s = &ax.line();
    else
        s = &ax.scatter();
    for (std::size_t i = 0; i < x.size(); ++i)
        s->append(x[i], y[i]);
    ax.autoscale_mode(AutoscaleMode::Tight);
    EXPECT_NEAR(ax.x_limits().min, EPOCH, 1e-6);
    EXPECT_NEAR(ax.x_limits().max, x.back(), 1e-6);
}
