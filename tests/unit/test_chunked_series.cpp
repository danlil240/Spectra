#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#include <spectra/chunked_series.hpp>
#include <vector>

using namespace spectra;

// ─── Construction ───────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, DefaultConstruction)
{
    ChunkedLineSeries series;
    EXPECT_EQ(series.point_count(), 0u);
    EXPECT_TRUE(series.is_dirty());
    EXPECT_TRUE(series.visible());
    EXPECT_FLOAT_EQ(series.width(), 2.0f);
}

// ─── Set data ───────────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, SetData)
{
    ChunkedLineSeries  series;
    std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y = {0.0f, 1.0f, 4.0f, 9.0f};

    series.set_data(x, y);
    EXPECT_EQ(series.point_count(), 4u);
    EXPECT_TRUE(series.is_dirty());

    auto rx = series.x_range(0, 4);
    auto ry = series.y_range(0, 4);
    ASSERT_EQ(rx.size(), 4u);
    ASSERT_EQ(ry.size(), 4u);
    EXPECT_FLOAT_EQ(rx[0], 0.0f);
    EXPECT_FLOAT_EQ(rx[3], 3.0f);
    EXPECT_FLOAT_EQ(ry[2], 4.0f);
}

// ─── Append ─────────────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, AppendSingle)
{
    ChunkedLineSeries series;
    series.append(1.0f, 10.0f);
    series.append(2.0f, 20.0f);
    series.append(3.0f, 30.0f);

    EXPECT_EQ(series.point_count(), 3u);

    auto x = series.x_range(0, 3);
    auto y = series.y_range(0, 3);
    EXPECT_FLOAT_EQ(x[0], 1.0f);
    EXPECT_FLOAT_EQ(y[2], 30.0f);
}

TEST(ChunkedLineSeries, AppendBatch)
{
    ChunkedLineSeries  series;
    std::vector<float> x = {1.0f, 2.0f, 3.0f};
    std::vector<float> y = {10.0f, 20.0f, 30.0f};

    series.append_batch(x, y);
    EXPECT_EQ(series.point_count(), 3u);

    auto rx = series.x_range(0, 3);
    EXPECT_FLOAT_EQ(rx[2], 3.0f);
}

// ─── Erase before ───────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, EraseBefore)
{
    ChunkedLineSeries  series;
    std::vector<float> x = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};

    series.set_data(x, y);

    auto removed = series.erase_before(3.0f);
    EXPECT_EQ(removed, 2u);
    EXPECT_EQ(series.point_count(), 3u);

    auto rx = series.x_range(0, 3);
    EXPECT_FLOAT_EQ(rx[0], 3.0f);
}

TEST(ChunkedLineSeries, EraseBeforeEmpty)
{
    ChunkedLineSeries series;
    auto              removed = series.erase_before(1.0f);
    EXPECT_EQ(removed, 0u);
}

// ─── Configuration ──────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, LodToggle)
{
    ChunkedLineSeries series;
    EXPECT_TRUE(series.lod_enabled());

    series.enable_lod(false);
    EXPECT_FALSE(series.lod_enabled());

    series.enable_lod(true);
    EXPECT_TRUE(series.lod_enabled());
}

TEST(ChunkedLineSeries, MemoryBudget)
{
    ChunkedLineSeries series;
    EXPECT_EQ(series.memory_budget(), 0u);

    series.set_memory_budget(1024);
    EXPECT_EQ(series.memory_budget(), 1024u);
}

TEST(ChunkedLineSeries, Width)
{
    ChunkedLineSeries series;
    EXPECT_FLOAT_EQ(series.width(), 2.0f);

    series.width(5.0f);
    EXPECT_FLOAT_EQ(series.width(), 5.0f);
}

// ─── Fluent API ─────────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, FluentAPI)
{
    ChunkedLineSeries series;
    auto&             ref = series.label("chunked").color(colors::red).width(3.0f).enable_lod(true);

    EXPECT_EQ(&ref, &series);
    const Series& base = series;
    EXPECT_EQ(base.label(), "chunked");
    EXPECT_FLOAT_EQ(base.color().r, 1.0f);
    EXPECT_FLOAT_EQ(series.width(), 3.0f);
    EXPECT_TRUE(series.lod_enabled());
}

// ─── Visible data ───────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, VisibleDataSmall)
{
    ChunkedLineSeries  series;
    std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> y = {0.0f, 1.0f, 4.0f, 9.0f, 16.0f};
    series.set_data(x, y);

    auto vis = series.visible_data(0.0f, 4.0f, 100);
    EXPECT_EQ(vis.x.size(), 5u);
    EXPECT_EQ(vis.y.size(), 5u);
    EXPECT_EQ(vis.lod_level, 0u);   // Full resolution
}

TEST(ChunkedLineSeries, VisibleDataWithRange)
{
    ChunkedLineSeries  series;
    std::vector<float> x(100), y(100);
    std::iota(x.begin(), x.end(), 0.0f);
    for (std::size_t i = 0; i < 100; ++i)
        y[i] = static_cast<float>(i * i);

    series.set_data(x, y);

    // Query a subset of the range
    auto vis = series.visible_data(20.0f, 40.0f, 100);
    EXPECT_GT(vis.x.size(), 0u);
    EXPECT_LE(vis.x.size(), 100u);
    // All returned x values should be in [20, 40]
    for (float xi : vis.x)
    {
        EXPECT_GE(xi, 20.0f);
        EXPECT_LE(xi, 40.0f);
    }
}

TEST(ChunkedLineSeries, VisibleDataEmpty)
{
    ChunkedLineSeries series;
    auto              vis = series.visible_data(0.0f, 100.0f, 1000);
    EXPECT_TRUE(vis.x.empty());
    EXPECT_TRUE(vis.y.empty());
}

TEST(ChunkedLineSeries, VisibleDataWithLod)
{
    ChunkedLineSeries series;
    series.enable_lod(true);

    const std::size_t  N = 10000;
    std::vector<float> x(N), y(N);
    std::iota(x.begin(), x.end(), 0.0f);
    for (std::size_t i = 0; i < N; ++i)
        y[i] = std::sin(static_cast<float>(i) * 0.01f);

    series.set_data(x, y);

    // Query full range with small budget → should use LoD level (not full res)
    auto vis = series.visible_data(0.0f, static_cast<float>(N), 100);
    EXPECT_GT(vis.x.size(), 0u);
    EXPECT_LT(vis.x.size(), N);   // Should be reduced from full resolution
}

// ─── Memory budget enforcement ──────────────────────────────────────────────

TEST(ChunkedLineSeries, MemoryBudgetEnforced)
{
    ChunkedLineSeries series;
    // Set a small budget (enough for ~64 floats per array)
    series.set_chunk_size(32);
    series.set_memory_budget(512);   // 512 bytes = 128 floats = 64 per array

    // Append more data than budget allows
    for (int i = 0; i < 200; ++i)
        series.append(static_cast<float>(i), static_cast<float>(i));

    // Memory should be within budget (allowing for chunk granularity)
    EXPECT_LE(series.memory_bytes(), 1024u);   // Some slack for chunk alignment
}

// Without a chunk size of its own the series picks one that suits the budget: a
// rolling window near it, not whole chunks of a million points.
TEST(ChunkedLineSeries, ABudgetKeepsARollingWindow)
{
    for (const bool doubles : {false, true})
    {
        constexpr std::size_t BUDGET = 1'000'000;
        const std::size_t     fits   = BUDGET / (doubles ? 16 : 8);
        ChunkedLineSeries     series;
        series.set_memory_budget(BUDGET);
        std::size_t least = fits;
        for (std::size_t i = 0; i < 4 * fits; ++i)
        {
            if (doubles)
                series.append(static_cast<double>(i) + 0.1, 0.1);
            else
                series.append(static_cast<float>(i), 0.5f);
            if (i > fits)
                least = std::min(least, series.point_count());
        }
        EXPECT_EQ(series.has_doubles(), doubles);
        EXPECT_GE(least, fits * 8 / 10) << (doubles ? "doubles" : "floats");
        EXPECT_LE(series.point_count(), fits);
    }
}

TEST(ChunkedLineSeries, ASmallBudgetIsKeptToo)
{
    ChunkedLineSeries series;
    for (int i = 0; i < 20'000; ++i)
        series.append(static_cast<float>(i), 0.0f);
    series.enable_lod(false).set_memory_budget(8000);
    EXPECT_LE(series.memory_bytes(), 8000u);
    EXPECT_GE(series.point_count(), 800u);
    EXPECT_EQ(series.x_at(series.point_count() - 1), 19'999.0) << "the newest stay";

    // What a loaded file sets.
    EXPECT_EQ(series.chunk_size(), std::size_t{1} << 20);
    series.set_chunk_size(series.chunk_size());
    EXPECT_LE(series.memory_bytes(), 8000u);
}

// ─── Load binary ────────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, LoadBinaryInterleaved)
{
    // Write interleaved [x0,y0,x1,y1,...] file
    std::vector<float> data;
    for (int i = 0; i < 100; ++i)
    {
        data.push_back(static_cast<float>(i));
        data.push_back(static_cast<float>(i * i));
    }

    auto path = (std::filesystem::temp_directory_path() / "spectra_test_interleaved.bin").string();
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size() * sizeof(float)));
    ofs.close();

    ChunkedLineSeries series;
    series.load_binary(path);

    EXPECT_EQ(series.point_count(), 100u);

    auto x = series.x_range(0, 3);
    auto y = series.y_range(0, 3);
    EXPECT_FLOAT_EQ(x[0], 0.0f);
    EXPECT_FLOAT_EQ(x[1], 1.0f);
    EXPECT_FLOAT_EQ(y[1], 1.0f);
    EXPECT_FLOAT_EQ(y[2], 4.0f);

    std::remove(path.c_str());
}

TEST(ChunkedLineSeries, LoadBinaryColumns)
{
    // Write column-major file: [x0,x1,...,xN,y0,y1,...,yN]
    const std::size_t  N = 50;
    std::vector<float> data;
    for (std::size_t i = 0; i < N; ++i)
        data.push_back(static_cast<float>(i));
    for (std::size_t i = 0; i < N; ++i)
        data.push_back(static_cast<float>(i * 2));

    auto path = (std::filesystem::temp_directory_path() / "spectra_test_columns.bin").string();
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size() * sizeof(float)));
    ofs.close();

    ChunkedLineSeries series;
    series.load_binary_columns(path, 0, N * sizeof(float), N);

    EXPECT_EQ(series.point_count(), N);

    auto x = series.x_range(0, 3);
    auto y = series.y_range(0, 3);
    EXPECT_FLOAT_EQ(x[0], 0.0f);
    EXPECT_FLOAT_EQ(x[2], 2.0f);
    EXPECT_FLOAT_EQ(y[0], 0.0f);
    EXPECT_FLOAT_EQ(y[2], 4.0f);

    std::remove(path.c_str());
}

TEST(ChunkedLineSeries, LoadBinaryColumnsWithoutACountLoadsAll)
{
    const std::vector<float> data = {0, 1, 2, 10, 11, 12};
    const auto               path =
        (std::filesystem::temp_directory_path() / "spectra_test_all_columns.bin").string();
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size() * sizeof(float)));

    ChunkedLineSeries series;
    series.load_binary_columns(path, 0, 3 * sizeof(float), 0);
    ASSERT_EQ(series.point_count(), 3u);
    EXPECT_EQ(series.x_at(2), 2.0);
    EXPECT_EQ(series.y_at(2), 12.0);

    series.load_binary_columns(path, 3 * sizeof(float), sizeof(float), 0);   // y first
    ASSERT_EQ(series.point_count(), 2u);
    EXPECT_EQ(series.x_at(1), 11.0);
    EXPECT_EQ(series.y_at(1), 2.0);

    series.load_binary_columns(path, 0, 1000, 0);   // past the end
    EXPECT_EQ(series.point_count(), 2u);
    std::remove(path.c_str());

    EXPECT_THROW(series.load_binary(path), std::runtime_error);
    EXPECT_THROW(series.load_binary_columns(path, 0, 0, 0), std::runtime_error);
}

// ─── Columns of different length ────────────────────────────────────────────

TEST(ChunkedLineSeries, ValuesWithoutAPartnerAreLeftOut)
{
    const std::vector<float>  many(1000, 1.0f);
    const std::vector<float>  few = {5.0f, 6.0f, 7.0f};
    const std::vector<double> many_d(1000, 1.0);
    const std::vector<double> few_d = {8.0, 9.0};

    ChunkedLineSeries series;
    series.set_data(many, few);
    ASSERT_EQ(series.point_count(), 3u);
    EXPECT_EQ(series.y_at(2), 7.0);
    series.append_batch(few, many);
    ASSERT_EQ(series.point_count(), 6u);
    EXPECT_EQ(series.y_at(5), 1.0);
    series.append_batch(std::span<const double>(many_d), std::span<const double>(few_d));
    ASSERT_EQ(series.point_count(), 8u);
    EXPECT_EQ(series.y_at(7), 9.0);
    EXPECT_EQ(series.data_bounds().y_max, 9.0);
}

// ─── Removing points ────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, PointsAreRemovedAtBothEnds)
{
    ChunkedLineSeries series;
    series.set_chunk_size(16);
    for (int i = 0; i < 100; ++i)
        series.append(static_cast<float>(i), static_cast<float>(i));
    ASSERT_EQ(series.data_bounds().y_max, 99.0);
    ASSERT_FALSE(series.visible_points(0.0, 99.0, 10).empty());   // fills the caches

    EXPECT_EQ(series.erase_after(69.0f), 30u);
    EXPECT_EQ(series.point_count(), 70u);
    EXPECT_EQ(series.data_bounds().y_max, 69.0);

    // Points that come in place of the removed ones, with other values.
    for (int i = 70; i < 100; ++i)
        series.append(static_cast<float>(i), -5.0f);
    EXPECT_EQ(series.data_bounds().y_max, 69.0);
    EXPECT_EQ(series.data_bounds().y_min, -5.0);
    const auto view = series.visible_data(0.0f, 99.0f, 10);
    const auto top  = std::max_element(view.y.begin(), view.y.end());
    ASSERT_NE(top, view.y.end());
    EXPECT_EQ(*top, 69.0f);

    EXPECT_EQ(series.trim_to_max_points(40), 60u);
    EXPECT_EQ(series.x_at(0), 60.0);
    EXPECT_EQ(series.trim_to_max_points(40), 0u);

    series.x_offset(1000.0);
    EXPECT_EQ(series.erase_after(1089.5), 10u) << "a double is an absolute x";
    EXPECT_EQ(series.erase_before(1070.0), 10u);
    EXPECT_EQ(series.point_count(), 20u);
    EXPECT_EQ(series.erase_after(-1.0f), 20u);
    EXPECT_EQ(series.point_count(), 0u);
}

// ─── Unique pointer ownership ───────────────────────────────────────────────

TEST(ChunkedLineSeries, UniquePtrOwnership)
{
    auto               series = std::make_unique<ChunkedLineSeries>();
    std::vector<float> x      = {1.0f, 2.0f, 3.0f};
    std::vector<float> y      = {10.0f, 20.0f, 30.0f};
    series->set_data(x, y);

    EXPECT_EQ(series->point_count(), 3u);

    auto rx = series->x_range(0, 3);
    EXPECT_FLOAT_EQ(rx[0], 1.0f);
}

// ─── Memory bytes ───────────────────────────────────────────────────────────

TEST(ChunkedLineSeries, MemoryBytesReported)
{
    ChunkedLineSeries  series;
    std::vector<float> x(1000), y(1000);
    series.set_data(x, y);

    EXPECT_GT(series.memory_bytes(), 0u);
}

// ─── Double-precision streaming ─────────────────────────────────────────────

TEST(ChunkedLineSeries, DoubleAppendsKeepUnixTimesApart)
{
    constexpr double  T0 = 1'700'000'000.0;
    ChunkedLineSeries series;
    for (int i = 0; i < 1000; ++i)
        series.append(T0 + i * 0.001, 1.0e7 + i * 0.01);

    EXPECT_DOUBLE_EQ(series.x_offset(), T0);
    EXPECT_DOUBLE_EQ(series.y_offset(), 1.0e7);
    const auto x = series.x_range(0, series.point_count());
    const auto y = series.y_range(0, series.point_count());
    ASSERT_EQ(x.size(), 1000u);
    for (int i = 0; i < 1000; ++i)
    {
        EXPECT_NEAR(series.x_offset() + x[i], T0 + i * 0.001, 1e-6) << i;
        EXPECT_NEAR(series.y_offset() + y[i], 1.0e7 + i * 0.01, 1e-5) << i;
    }

    EXPECT_EQ(series.erase_before(T0 + 0.4995), 500u);
    EXPECT_EQ(series.point_count(), 500u);
}

TEST(ChunkedLineSeries, DoubleAppendsKeepAnOffsetThatIsSetAndSmallValues)
{
    ChunkedLineSeries set;
    set.x_offset(1'699'999'000.0);
    set.append(1'700'000'000.0, 2.0);
    EXPECT_DOUBLE_EQ(set.x_offset(), 1'699'999'000.0);
    EXPECT_FLOAT_EQ(set.x_range(0, 1)[0], 1000.0f);

    ChunkedLineSeries small;
    small.append(0.5, 2.0);
    small.append(5000.0, 3000.0);
    EXPECT_DOUBLE_EQ(small.x_offset(), 0.0);
    EXPECT_DOUBLE_EQ(small.y_offset(), 0.0);
    EXPECT_FLOAT_EQ(small.x_range(1, 1)[0], 5000.0f);

    // A gap at the start decides nothing.
    ChunkedLineSeries late;
    late.append(1.0, std::nan(""));
    late.append(2.0, 1.0e9 + 0.25);
    EXPECT_DOUBLE_EQ(late.y_offset(), 1.0e9 + 0.25);
}

TEST(ChunkedLineSeries, NewDataDropsAnOriginThatAnAppendPicked)
{
    const std::vector<float> x = {1.0f, 2.0f};
    const std::vector<float> y = {101'325.0f, 101'300.0f};

    ChunkedLineSeries picked;
    picked.append(5000.0, 101'325.0);
    ASSERT_NE(picked.y_offset(), 0.0);
    picked.set_data(x, y);
    EXPECT_DOUBLE_EQ(picked.x_offset(), 0.0);
    EXPECT_DOUBLE_EQ(picked.y_offset(), 0.0);

    // An offset the program set belongs to the data it sets next.
    ChunkedLineSeries set;
    set.x_offset(5000.0).y_offset(100.0);
    set.append(5001.0, 101.0);
    set.set_data(x, y);
    EXPECT_DOUBLE_EQ(set.x_offset(), 5000.0);
    EXPECT_DOUBLE_EQ(set.y_offset(), 100.0);
}

// ─── ChunkedLineSeries::last_query_stats ────────────────────────────────────

TEST(ChunkedLineSeries, QueryStatsDefault)
{
    ChunkedLineSeries series;
    // No data yet — stats should be default-constructed
    auto stats = series.last_query_stats();
    EXPECT_EQ(stats.lod_level_used, 0u);
    EXPECT_EQ(stats.points_returned, 0u);
    EXPECT_FALSE(stats.cache_hit);
}

TEST(ChunkedLineSeries, QueryStatsWithoutLod)
{
    ChunkedLineSeries  series;
    const std::size_t  N = 1000;
    std::vector<float> x(N), y(N);
    std::iota(x.begin(), x.end(), 0.0f);
    for (std::size_t i = 0; i < N; ++i)
        y[i] = static_cast<float>(i);
    series.set_data(x, y);

    auto vd    = series.visible_data(0.0f, 999.0f, 10000);
    auto stats = series.last_query_stats();

    EXPECT_EQ(stats.lod_level_used, 0u);
    EXPECT_FALSE(stats.cache_hit);
    EXPECT_GT(stats.points_returned, 0u);
}

TEST(ChunkedLineSeries, QueryStatsWithLod)
{
    ChunkedLineSeries series;
    series.enable_lod(true);

    const std::size_t  N = 10000;
    std::vector<float> x(N), y(N);
    std::iota(x.begin(), x.end(), 0.0f);
    for (std::size_t i = 0; i < N; ++i)
        y[i] = std::sin(static_cast<float>(i) * 0.01f);
    series.set_data(x, y);

    // Query full range with tiny budget — should use a cached LoD level
    auto vd    = series.visible_data(0.0f, 9999.0f, 100);
    auto stats = series.last_query_stats();

    EXPECT_GT(stats.lod_level_used, 0u);
    EXPECT_TRUE(stats.cache_hit);
    EXPECT_GT(stats.points_returned, 0u);
    EXPECT_EQ(stats.points_returned, vd.x.size());
}

// ─── set_max_visible_points / set_prefetch_margin ───────────────────────────

TEST(ChunkedLineSeries, MaxVisiblePointsDefaultAndSet)
{
    ChunkedLineSeries series;
    EXPECT_EQ(series.max_visible_points(), 65536u);

    series.set_max_visible_points(1024);
    EXPECT_EQ(series.max_visible_points(), 1024u);
}

TEST(ChunkedLineSeries, PrefetchMarginDefaultAndSet)
{
    ChunkedLineSeries series;
    EXPECT_FLOAT_EQ(series.prefetch_margin(), 0.1f);

    series.set_prefetch_margin(0.25f);
    EXPECT_FLOAT_EQ(series.prefetch_margin(), 0.25f);
}

TEST(ChunkedLineSeries, MaxVisiblePointsAffectsDecimation)
{
    ChunkedLineSeries  series;
    const std::size_t  N = 10000;
    std::vector<float> x(N), y(N);
    std::iota(x.begin(), x.end(), 0.0f);
    for (std::size_t i = 0; i < N; ++i)
        y[i] = static_cast<float>(i);
    series.set_data(x, y);

    // With a small max_visible_points, visible_data should return fewer points
    series.set_max_visible_points(128);
    auto vd = series.visible_data(0.0f, 9999.0f);   // uses default (max_visible_points=128)
    EXPECT_LE(vd.x.size(), 128u);
}

// ─── Streams ────────────────────────────────────────────────────────────────

namespace
{

constexpr double EPOCH = 1'700'000'000.0;
constexpr double DAY   = 86'400.0;

// The first sample of a 1 kHz stream of Unix times and those of its last ten
// seconds after 24 hours.
void stream_a_day(ChunkedLineSeries& s)
{
    s.append(EPOCH, 0.0);
    for (int i = 0; i < 10'000; ++i)
        s.append(EPOCH + DAY + i * 1e-3, std::sin(i * 0.01));
}

}   // namespace

TEST(ChunkedLineSeries, TimesOfADayLongStreamStayApart)
{
    ChunkedLineSeries s;
    stream_a_day(s);
    ASSERT_TRUE(s.has_doubles());
    EXPECT_TRUE(s.x_is_sorted());
    for (int i = 0; i < 10'000; ++i)
        ASSERT_NEAR(s.x_offset() + s.x_at(static_cast<size_t>(i) + 1),
                    EPOCH + DAY + i * 1e-3,
                    1e-6);

    // Float reads are rounded, as before.
    EXPECT_FLOAT_EQ(s.x_range(1, 1)[0], 86'400.0f);

    // An absolute threshold cuts at the sample it names.
    EXPECT_EQ(s.erase_before(EPOCH + DAY + 5.0005), 5002u);
    EXPECT_NEAR(s.x_offset() + s.x_at(0), EPOCH + DAY + 5.001, 1e-6);
}

TEST(ChunkedLineSeries, ABatchOfDoublesIsStoredLikeSingleAppends)
{
    std::vector<double> x, y;
    for (int i = 0; i < 100; ++i)
    {
        x.push_back(EPOCH + i * 0.1);
        y.push_back(5000.0 + i / 3.0);
    }
    ChunkedLineSeries one, batch;
    for (size_t i = 0; i < x.size(); ++i)
        one.append(x[i], y[i]);
    batch.append_batch(x, y);
    ASSERT_EQ(batch.point_count(), 100u);
    EXPECT_EQ(batch.x_offset(), one.x_offset());
    EXPECT_EQ(batch.y_offset(), one.y_offset());
    for (size_t i = 0; i < x.size(); ++i)
    {
        EXPECT_EQ(batch.x_at(i), one.x_at(i));
        EXPECT_EQ(batch.y_at(i), one.y_at(i));
    }
}

// The level-of-detail cache makes queries fast and must not change them, however
// the data got there.
TEST(ChunkedLineSeries, LodDoesNotChangeWhatIsShown)
{
    std::mt19937      rng(7);
    ChunkedLineSeries with, without;
    with.enable_lod(true).set_chunk_size(500);
    without.enable_lod(false);
    double t = EPOCH;
    for (int step = 0; step < 120; ++step)
    {
        for (int i = 0; i < 150; ++i)
        {
            t += 1e-3 * static_cast<double>(1 + rng() % 5);
            const double v = rng() % 50 == 0 ? std::numeric_limits<double>::quiet_NaN()
                                             : static_cast<double>(rng() % 1000) * 0.01;
            with.append(t, v);
            without.append(t, v);
        }
        if (step % 7 == 6)
        {
            const double cut = t - 20.0;
            ASSERT_EQ(with.erase_before(cut), without.erase_before(cut));
        }
        const double a = t - static_cast<double>(rng() % 30);
        const double b = a + static_cast<double>(1 + rng() % 30);
        for (const size_t max : {2u, 100u, 3000u})
            ASSERT_EQ(with.visible_points(a, b, max), without.visible_points(a, b, max)) << step;
    }
    ASSERT_GT(with.point_count(), 3000u);
    (void)with.visible_points(t - 20.0, t, 100);
    EXPECT_TRUE(with.last_query_stats().cache_hit);
    (void)without.visible_points(t - 20.0, t, 100);
    EXPECT_FALSE(without.last_query_stats().cache_hit);
}

TEST(ChunkedLineSeries, VisiblePointsReachTheEdgesAndKeepPeaks)
{
    ChunkedLineSeries  s;
    std::vector<float> x(100'000), y(100'000, 0.0f);
    std::iota(x.begin(), x.end(), 0.0f);
    y[40'123] = 9.0f;
    y[40'124] = -9.0f;
    s.enable_lod(true).set_data(x, y);

    EXPECT_EQ(s.visible_points(10.5, 12.5, 100), (std::vector<size_t>{10, 11, 12, 13}));
    EXPECT_EQ(s.visible_points(10.2, 10.4, 100), (std::vector<size_t>{10, 11})) << "between points";
    EXPECT_EQ(s.visible_points(-5.0, 1.0, 100), (std::vector<size_t>{0, 1, 2}));

    const auto p = s.visible_points(30'000.0, 50'000.0, 200);
    EXPECT_LE(p.size(), 200u);
    EXPECT_EQ(p.front(), 29'999u);
    EXPECT_EQ(p.back(), 50'001u);
    EXPECT_TRUE(std::is_sorted(p.begin(), p.end()));
    EXPECT_TRUE(std::binary_search(p.begin(), p.end(), 40'123u));
    EXPECT_TRUE(std::binary_search(p.begin(), p.end(), 40'124u));
}

// A NaN before a time jump keeps the line from crossing the jump, however far
// it is zoomed out and although its bucket holds samples too.
TEST(ChunkedLineSeries, ALineBreakAtATimeJumpSurvivesZoomingOut)
{
    constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
    for (const bool lod : {true, false})
    {
        SCOPED_TRACE(lod);
        ChunkedLineSeries s;
        s.enable_lod(lod);
        double t = 0.0;
        // Three stretches of 1 kHz with 100 s between them.
        for (const int count : {50'003, 70'001, 60'005})
        {
            if (t > 0.0)
            {
                s.append(t, NaN);
                t += 100.0;
            }
            for (int i = 0; i < count; ++i, t += 1e-3)
                s.append(t, std::sin(t));
        }
        const auto breaks = [&](std::size_t budget)
        {
            const auto points = s.visible_points(-1.0, t + 1.0, budget);
            EXPECT_LE(points.size(), budget);
            int    found = 0;
            double last  = NaN;   // time of the sample before, NaN after a break
            for (const std::size_t i : points)
            {
                if (std::isnan(s.y_at(i)))
                {
                    ++found;
                    last = NaN;
                    continue;
                }
                EXPECT_FALSE(s.x_at(i) - last > 50.0) << "the line crosses a jump at " << last;
                last = s.x_at(i);
            }
            return found;
        };
        EXPECT_EQ(breaks(1000), 2);
        EXPECT_EQ(breaks(100), 2);

        // Also with the first jump gone and one more at the end.
        s.erase_before(120.0);
        s.append(t, NaN);
        t += 100.0;
        for (int i = 0; i < 1000; ++i, t += 1e-3)
            s.append(t, 0.0);
        EXPECT_EQ(breaks(1000), 2);
    }
}

// Samples that are missing here and there are narrower than what is shown: they
// do not tear a dense line apart, and never cost more points than asked for.
TEST(ChunkedLineSeries, ShortDropoutsDoNotTearAZoomedOutLine)
{
    constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
    for (const int every : {2, 7, 50})
    {
        SCOPED_TRACE(every);
        ChunkedLineSeries s;
        for (int i = 0; i < 200'000; ++i)
            s.append(static_cast<float>(i),
                     i > 0 && i % every == 0 ? NaN : std::sin(0.1f * static_cast<float>(i)));
        const auto points = s.visible_points(0.0, 200'000.0, 1000);
        EXPECT_LE(points.size(), 1000u);
        EXPECT_GT(points.size(), 500u);
        for (const std::size_t i : points)
            EXPECT_FALSE(std::isnan(s.y_at(i))) << i;
    }
}

TEST(ChunkedLineSeries, UnsortedXIsShownWhole)
{
    ChunkedLineSeries  s;
    std::vector<float> x = {0.0f, 5.0f, 1.0f, 4.0f, 2.0f};
    s.set_data(x, x);
    EXPECT_FALSE(s.x_is_sorted());
    EXPECT_EQ(s.visible_points(4.5, 4.6, 100).size(), 5u);
    s.set_data(std::vector<float>{0.0f, 1.0f, 1.0f}, std::vector<float>{0.0f, 1.0f, 2.0f});
    EXPECT_TRUE(s.x_is_sorted());
    s.append(std::numeric_limits<float>::quiet_NaN(), 1.0f);
    EXPECT_FALSE(s.x_is_sorted());
}

TEST(ChunkedLineSeries, IsSortedAgainOnceTheLateSampleIsGone)
{
    ChunkedLineSeries s;
    s.set_data(std::vector<float>{0.0f, 5.0f, 1.0f, 6.0f, 7.0f}, std::vector<float>(5, 0.0f));
    EXPECT_FALSE(s.x_is_sorted());
    s.erase_before(0.5f);   // unsorted: up to the first x that is not below
    EXPECT_FALSE(s.x_is_sorted());
    s.append(8.0f, 0.0f);
    EXPECT_FALSE(s.x_is_sorted());
    s.erase_before(5.5f);
    EXPECT_EQ(s.point_count(), 3u);
    EXPECT_TRUE(s.x_is_sorted());
}

// The budget is in bytes: doubles take twice as many.
TEST(ChunkedLineSeries, ABudgetHoldsHalfAsManyDoubles)
{
    constexpr size_t  BUDGET = 2 * 8 * 100 * sizeof(float);   // 8 chunks of floats per axis
    ChunkedLineSeries floats, doubles;
    for (auto* s : {&floats, &doubles})
        s->set_chunk_size(100).set_memory_budget(BUDGET);
    for (int i = 0; i < 5000; ++i)
    {
        floats.append(static_cast<float>(i), 0.5f);
        doubles.append(i + 0.1, i + 0.1);
    }
    EXPECT_FALSE(floats.has_doubles());
    ASSERT_TRUE(doubles.has_doubles());
    EXPECT_LE(floats.memory_bytes(), BUDGET);
    EXPECT_LE(doubles.memory_bytes(), BUDGET);
    EXPECT_EQ(floats.point_count(), 800u);
    EXPECT_EQ(doubles.point_count(), 400u);
    EXPECT_NEAR(doubles.x_offset() + doubles.x_at(399), 4999.1, 1e-9) << "the newest stay";
}
