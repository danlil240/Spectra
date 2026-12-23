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
#include <spectra/chunked_series.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "core/legend_layout.hpp"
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

// The pick projects all points with one projection; it must be the one a single
// point gets.  Its cost is measured by BM_HoverPick3D in bench_frame_flow.
TEST(AxesLimitCache, HoverPicksThePointDrawnUnderTheCursor)
{
    const auto v = ramp(5, -1.0f, 1.0f);
    Axes3D     ax;
    ax.scatter3d(v, v, v);
    ax.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});

    for (size_t i = 0; i < v.size(); ++i)
    {
        SCOPED_TRACE(i);
        const auto at = project_axes3d_data_point(ax, {v[i], v[i], v[i]});
        ASSERT_TRUE(at.visible);
        const auto pick = find_nearest_3d_in_axes(ax, at.screen_x, at.screen_y);
        ASSERT_TRUE(pick.found);
        EXPECT_EQ(pick.point_index, i);
        EXPECT_NEAR(pick.distance_px, 0.0f, 0.01f);
    }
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

// Curves on the left and the right axis are drawn over one set of x labels:
// following, pausing and resuming must keep both at the same times.
TEST(AxesLiveWindow, TwinAndHostShowTheSameTimes)
{
    const std::vector<float> y = {0.0f, 1.0f};
    Axes                     host;
    host.line(std::vector<float>{0.0f, 20.0f}, y);
    host.presented_buffer(5.0f);
    Axes&       twin = host.twinx();
    LineSeries& late = twin.line(std::vector<float>{0.0f, 18.0f}, y);   // its topic lags

    const auto expect_window = [&](double lo, double hi)
    {
        for (const Axes* ax : {&host, &twin})
        {
            EXPECT_DOUBLE_EQ(ax->x_limits().min, lo);
            EXPECT_DOUBLE_EQ(ax->x_limits().max, hi);
        }
    };
    EXPECT_TRUE(twin.is_presented_buffer_following());
    expect_window(15.0, 20.0);
    late.append(22.0f, 1.0f);   // the newest sample of either
    expect_window(17.0, 22.0);

    host.xlim(1.0, 3.0);   // pan
    EXPECT_FALSE(twin.is_presented_buffer_following());
    expect_window(1.0, 3.0);
    host.resume_follow();
    EXPECT_TRUE(twin.is_presented_buffer_following());
    expect_window(17.0, 22.0);

    twin.presented_buffer(10.0f);
    expect_window(12.0, 22.0);
    host.set_presented_buffer_right_edge(30.0);
    expect_window(20.0, 30.0);

    host.autoscale_mode(spectra::AutoscaleMode::Manual);   // freezes the view
    EXPECT_FALSE(twin.is_presented_buffer_following());
    expect_window(20.0, 30.0);
    host.presented_buffer(0.0f);
    EXPECT_FALSE(twin.has_presented_buffer());
}

TEST(AxesLiveWindow, AxesThatStartToShareXTakeOneWindow)
{
    const std::vector<float> y = {0.0f, 1.0f};
    Axes                     a;
    Axes                     b;
    a.line(std::vector<float>{0.0f, 8.0f}, y);
    b.line(std::vector<float>{0.0f, 9.0f}, y);
    a.xlim(0.0, 1.0);
    b.presented_buffer(2.0f);
    b.sharex(a);
    for (const Axes* ax : {&a, &b})
    {
        EXPECT_TRUE(ax->is_presented_buffer_following());
        EXPECT_DOUBLE_EQ(ax->x_limits().min, 7.0);
        EXPECT_DOUBLE_EQ(ax->x_limits().max, 9.0);
    }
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

// The y range of a live window comes from summaries of whole blocks.  It must
// be the one of the samples in the window, wherever that starts and ends.
TEST(AxesLimitCache, TheLiveWindowFindsEveryExtreme)
{
    constexpr int      N = 20'000;
    std::vector<float> x(N);
    std::vector<float> y(N);
    for (int i = 0; i < N; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>((i * 7919) % 10'007) - 5000.0f;
    }
    for (const bool chunked : {false, true})
    {
        Axes ax;
        if (chunked)
            ax.chunked_line().set_data(x, y);
        else
            ax.line(x, y);
        for (const int width : {1, 100, 4096, 9000, 19'999})
        {
            ax.presented_buffer(static_cast<float>(width));
            float lo = std::numeric_limits<float>::max();
            float hi = std::numeric_limits<float>::lowest();
            for (int i = N - 1 - width; i < N; ++i)
            {
                lo = std::min(lo, y[i]);
                hi = std::max(hi, y[i]);
            }
            const double     pad = 0.05 * (static_cast<double>(hi) - lo);
            const AxisLimits l   = ax.y_limits();
            EXPECT_NEAR(l.min, lo - pad, 1e-6) << chunked << " " << width;
            EXPECT_NEAR(l.max, hi + pad, 1e-6) << chunked << " " << width;
        }
    }
}

TEST(AxesLimitCache, AnAppendToALongLiveWindowIsCheap)
{
    const auto  v = ramp(2'000'000, 0.0f, 1.0f);
    Axes        ax;
    LineSeries& line = ax.line(v, v);
    ax.presented_buffer(2.0f);
    double       sink   = 0.0;
    float        x      = 1.0f;
    const auto   append = [&] { line.append(x += 1e-4f, 0.5f); };
    const double all    = best_seconds([&] { line.set_y(v); }, [&] { sink += ax.y_limits().max; });
    const double one    = best_seconds(append, [&] { sink += ax.y_limits().max; });
    EXPECT_GT(sink, 0.0);
    EXPECT_LT(one * 10.0, all) << "first query " << all << " s";
}

TEST(AxesLimitCache, TicksFollowWhatTheyAreMadeFrom)
{
    Axes ax;
    ax.set_viewport(Rect{0.0f, 0.0f, 600.0f, 400.0f});
    const std::vector<float> x{1.0f, 2.0f, 3.0f};
    const std::vector<float> y{1.0f, 10.0f, 100.0f};
    BarSeries&               bars   = ax.bar(x, y);
    const auto               labels = [&] { return ax.compute_x_ticks().labels; };
    const auto               ticks  = [&] { return ax.compute_y_ticks().positions; };

    const auto numbers = labels();
    EXPECT_EQ(labels(), numbers);
    bars.categories({"a", "b", "c"});
    EXPECT_EQ(labels(), (std::vector<std::string>{"a", "b", "c"}));
    bars.categories({});
    EXPECT_EQ(labels(), numbers);

    const auto linear = ticks();
    ax.yscale(ScaleType::Log10);
    const auto decades = ticks();
    EXPECT_NE(decades, linear);
    ax.ylim(1.0, 1e6);
    EXPECT_NE(ticks(), decades);
    ax.yscale(ScaleType::Linear);
    ax.ylim(0.0, 100.0);
    const auto tall = ticks();
    ax.set_viewport(Rect{0.0f, 0.0f, 600.0f, 60.0f});
    EXPECT_LT(ticks().size(), tall.size());

    const auto plain = labels();
    ax.xaxis_datetime(true);
    EXPECT_NE(labels(), plain);
    ax.xticks({1.5}, {"here"});
    EXPECT_EQ(labels(), (std::vector<std::string>{"here"}));
}

TEST(AxesLimitCache, SharedLimitsFollowEveryMember)
{
    Axes                     a, b;
    const std::vector<float> zero_one{0.0f, 1.0f};
    const std::vector<float> zero_ten{0.0f, 10.0f};
    const std::vector<float> zero_hundred{0.0f, 100.0f};
    a.line(zero_one, zero_one);
    LineSeries& wide = b.line(zero_ten, zero_hundred);
    b.sharex(a);
    EXPECT_GE(a.x_limits().max, 10.0);
    EXPECT_LT(a.x_limits().max, 20.0);
    EXPECT_LT(a.y_limits().max, 2.0);   // only x is shared
    wide.set_x(zero_hundred);
    EXPECT_GE(a.x_limits().max, 100.0);
    EXPECT_EQ(a.x_limits().max, b.x_limits().max);
    LineSeries& more = b.line(zero_one, zero_one);
    wide.visible(false);
    EXPECT_LT(a.x_limits().max, 2.0);
    more.set_x(zero_ten);
    EXPECT_GE(a.x_limits().max, 10.0);
    b.unshare_x();
    EXPECT_LT(a.x_limits().max, 2.0);
}

TEST(AxesLimitCache, ABestLegendSeesNewDataAndANewView)
{
    Axes               ax;
    const Rect         plot{0.0f, 0.0f, 600.0f, 400.0f};
    std::vector<float> x, up, down;
    for (int i = 0; i <= 200; ++i)
    {
        x.push_back(static_cast<float>(i));
        up.push_back(static_cast<float>(i));
        down.push_back(static_cast<float>(200 - i));
    }
    LineSeries& line   = ax.line(x, up);
    const auto  corner = [&]
    { return legend_layout::choose_best_corner(ax, plot, 150.0f, 80.0f, 8.0f); };
    EXPECT_EQ(corner(), LegendPosition::TopLeft);
    EXPECT_EQ(corner(), LegendPosition::TopLeft);
    line.set_y(down);
    EXPECT_EQ(corner(), LegendPosition::TopRight);
    // Only the start of the curve, along the top: the first free corner is below.
    ax.xlim(0.0, 10.0);
    EXPECT_EQ(corner(), LegendPosition::BottomLeft);
}
