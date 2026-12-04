// Limits that are derived from the data (3D auto limits, the live window of
// Axes::presented_buffer()) are asked for many times per frame.  They must be
// computed once per data change, and must still follow every data change.
//
// The cost tests compare two timings of the same build on the same data, with a
// wide margin, so they hold in debug and sanitizer builds and on a busy machine.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>
#include <vector>

#include "ui/overlay/axes3d_pick.hpp"

using namespace spectra;

namespace
{

constexpr int REPEATED_QUERIES = 100;
// The 5 % padding of 3D auto limits is a float constant.
constexpr double PAD_TOL = 1e-5;

// Shortest of several runs: the one least disturbed by other processes.
template <typename Prepare, typename Run>
double best_seconds(Prepare&& prepare, Run&& run)
{
    double best = std::numeric_limits<double>::max();
    for (int i = 0; i < 5; ++i)
    {
        prepare();
        const auto t0 = std::chrono::steady_clock::now();
        run();
        const auto t1 = std::chrono::steady_clock::now();
        best          = std::min(best, std::chrono::duration<double>(t1 - t0).count());
    }
    return best;
}

std::vector<float> ramp(size_t n, float lo, float hi)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = lo + (hi - lo) * static_cast<float>(i) / static_cast<float>(n - 1);
    return v;
}

}   // namespace

// ─── 3D auto limits ─────────────────────────────────────────────────────────

TEST(AxesLimitCache, Repeated3DLimitQueriesDoNotRescanTheData)
{
    const auto       v = ramp(200'000, -1.0f, 1.0f);
    Axes3D           ax;
    ScatterSeries3D& s = ax.scatter3d(v, v, v);

    double       sink  = 0.0;
    const double first = best_seconds([&] { s.mark_dirty(); }, [&] { sink += ax.x_limits().max; });
    const double repeated = best_seconds([] {},
                                         [&]
                                         {
                                             for (int i = 0; i < REPEATED_QUERIES; ++i)
                                                 sink += ax.x_limits().max + ax.z_limits().max;
                                         });
    EXPECT_GT(sink, 0.0);
    EXPECT_LT(repeated, first * 20.0) << "first query " << first << " s";
}

TEST(AxesLimitCache, Auto3DLimitsFollowDataChanges)
{
    const std::vector<float> v = {0.0f, 10.0f};
    Axes3D                   ax;
    ScatterSeries3D&         s = ax.scatter3d(v, v, v);
    EXPECT_NEAR(ax.x_limits().max, 10.5, PAD_TOL);   // 5 % padding
    EXPECT_NEAR(ax.x_limits().max, 10.5, PAD_TOL);

    // Data change, even after the renderer cleared the dirty flag.
    s.clear_dirty();
    const std::vector<float> wide = {0.0f, 20.0f};
    s.set_x(wide);
    s.clear_dirty();
    EXPECT_NEAR(ax.x_limits().max, 21.0, PAD_TOL);
    EXPECT_NEAR(ax.y_limits().max, 10.5, PAD_TOL);

    s.append(0.0f, 40.0f, 0.0f);
    s.clear_dirty();
    EXPECT_NEAR(ax.y_limits().max, 42.0, PAD_TOL);

    // Series added, then removed.
    const std::vector<float> deep = {0.0f, 100.0f};
    ax.line3d(v, v, deep);
    EXPECT_NEAR(ax.z_limits().max, 105.0, PAD_TOL);
    ASSERT_TRUE(ax.remove_series(1));
    EXPECT_NEAR(ax.z_limits().max, 10.5, PAD_TOL);

    // No data left: back to the empty-axes default.
    ax.clear_series();
    EXPECT_NEAR(ax.x_limits().max, 1.0, PAD_TOL);

    // Shapes build their geometry lazily.
    ax.shapes3d().box(0.0f, 0.0f, 0.0f, 2.0f, 2.0f, 2.0f);
    const double one_box = ax.x_limits().max;
    ax.shapes3d().box(50.0f, 0.0f, 0.0f, 2.0f, 2.0f, 2.0f);
    EXPECT_GT(ax.x_limits().max, one_box + 10.0);
}

TEST(AxesLimitCache, Auto3DLimitsFollowCopyAssignedSeries)
{
    const std::vector<float> small = {0.0f, 10.0f};
    const std::vector<float> large = {0.0f, 100.0f};
    Axes3D                   ax;
    ScatterSeries3D&         s = ax.scatter3d(small, small, small);
    EXPECT_NEAR(ax.x_limits().max, 10.5, PAD_TOL);

    // The source is clean (already uploaded elsewhere), the target still changes.
    ScatterSeries3D other(large, large, large);
    other.clear_dirty();
    s.clear_dirty();
    s = other;
    EXPECT_TRUE(s.is_dirty());
    EXPECT_NEAR(ax.x_limits().max, 105.0, PAD_TOL);
}

// ─── 3D hover pick ──────────────────────────────────────────────────────────

TEST(AxesLimitCache, HoverPickDoesNotRebuildTheProjectionPerPoint)
{
    const auto v = ramp(50'000, -1.0f, 1.0f);
    Axes3D     ax;
    ax.scatter3d(v, v, v);
    ax.xlim(-2.0, 2.0);
    ax.ylim(-2.0, 2.0);
    ax.zlim(-2.0, 2.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});

    bool         found = false;
    const double pick =
        best_seconds([] {}, [&] { found = find_nearest_3d_in_axes(ax, 400.0f, 300.0f).found; });
    float        sink = 0.0f;
    const double per_point =
        best_seconds([] {},
                     [&]
                     {
                         for (float p : v)
                             sink += project_axes3d_data_point(ax, {p, p, p}).screen_x;
                     });
    EXPECT_TRUE(found);
    EXPECT_GT(sink, 0.0f);
    EXPECT_LT(pick, per_point * 0.5);
}

// ─── Live window (presented_buffer) ─────────────────────────────────────────

TEST(AxesLimitCache, RepeatedLiveWindowQueriesDoNotRescanTheData)
{
    const auto  x = ramp(200'000, 0.0f, 100.0f);
    const auto  y = ramp(200'000, -1.0f, 1.0f);
    Axes        ax;
    LineSeries& ln = ax.line(x, y);
    ax.presented_buffer(50.0f);

    for (const bool right_edge_set : {false, true})
    {
        SCOPED_TRACE(right_edge_set ? "right edge set" : "right edge from the data");
        if (right_edge_set)
            ax.set_presented_buffer_right_edge(100.0);

        double       sink     = 0.0;
        const double first    = best_seconds([&] { ln.mark_dirty(); },
                                          [&] { sink += ax.x_limits().max + ax.y_limits().max; });
        const double repeated = best_seconds([] {},
                                             [&]
                                             {
                                                 for (int i = 0; i < REPEATED_QUERIES; ++i)
                                                     sink += ax.x_limits().max + ax.y_limits().max;
                                             });
        EXPECT_GT(sink, 0.0);
        EXPECT_LT(repeated, first * 20.0) << "first query " << first << " s";
    }
}

TEST(AxesLimitCache, LiveWindowFollowsDataAndWindowChanges)
{
    const std::vector<float> x = {0.0f, 5.0f, 10.0f};
    const std::vector<float> y = {100.0f, 1.0f, 2.0f};
    Axes                     ax;
    LineSeries&              ln = ax.line(x, y);
    ax.autoscale_mode(AutoscaleMode::Tight);
    ax.presented_buffer(6.0f);

    // The window [4, 10] leaves the first sample out.
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.0);

    // Appended sample.
    ln.clear_dirty();
    ln.append(12.0f, 7.0f);
    ln.clear_dirty();
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 12.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 7.0);

    // Same data, wider window.
    ax.presented_buffer(20.0f);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, -8.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 100.0);

    // Same data, scrolled right edge.
    ax.presented_buffer(6.0f);
    ax.set_presented_buffer_right_edge(5.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 100.0);
    ax.set_presented_buffer_right_edge(11.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.0);

    // Offset change.
    ln.y_offset(10.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 12.0);
    ln.y_offset(0.0);

    // Second series, then excluded from autoscale (no dirty flag involved).
    const std::vector<float> y2  = {50.0f, 50.0f, 50.0f};
    auto&                    ref = ax.line(x, y2);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 50.0);
    ref.set_excluded_from_autoscale(true);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 2.0);
}

TEST(AxesLimitCache, LiveHeadFollowsDataChanges)
{
    const std::vector<float> x = {0.0f, 5.0f};
    const std::vector<float> y = {0.0f, 1.0f};
    Axes                     ax;
    ax.presented_buffer(6.0f);
    EXPECT_FALSE(ax.presented_buffer_head().has_value());   // no data

    LineSeries& ln = ax.line(x, y);
    EXPECT_DOUBLE_EQ(ax.presented_buffer_head().value_or(-1.0), 5.0);
    ln.append(9.0f, 1.0f);
    EXPECT_DOUBLE_EQ(ax.presented_buffer_head().value_or(-1.0), 9.0);
    ln.x_offset(100.0);
    EXPECT_DOUBLE_EQ(ax.presented_buffer_head().value_or(-1.0), 109.0);
    ax.clear_series();
    EXPECT_FALSE(ax.presented_buffer_head().has_value());
}
