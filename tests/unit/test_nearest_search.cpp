// The search for the sample under the pointer: the same result as a look at every
// sample, and long ones on a worker thread.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <random>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <thread>
#include <vector>

#include "ui/overlay/nearest_search.hpp"
#include "ui/overlay/series_probe.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_TEST_HOVER 1
    #include <imgui.h>

    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/measure_math.hpp"
#endif

using namespace spectra;

namespace
{

constexpr float SNAP = 20.0f;

struct Data
{
    std::vector<float> x, y, z;
};

Data cloud(size_t n)
{
    std::mt19937                          random(3);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    Data                                  d;
    for (size_t i = 0; i < n; ++i)
    {
        d.x.push_back(u(random));
        d.y.push_back(u(random));
        d.z.push_back(u(random));
    }
    return d;
}

Data spiral(size_t n)
{
    Data d;
    for (size_t i = 0; i < n; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(n);
        d.x.push_back(static_cast<float>(0.5 + 0.45 * t * std::cos(60.0 * t)));
        d.y.push_back(static_cast<float>(0.5 + 0.45 * t * std::sin(60.0 * t)));
        d.z.push_back(static_cast<float>(t));
    }
    return d;
}

Data noisy_curve(size_t n)
{
    Data d = cloud(n);
    for (size_t i = 0; i < n; ++i)
    {
        d.x[i] = static_cast<float>(static_cast<double>(i) / static_cast<double>(n));
        d.y[i] = 0.5f + 0.3f * std::sin(9.0f * d.x[i]) + 0.1f * d.y[i];
    }
    return d;
}

struct Plot
{
    Figure figure{{.width = 900, .height = 600}};
    Axes&  axes = figure.subplot(1, 1, 1);

    Plot()
    {
        axes.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
        axes.xlim(0.0, 1.0);
        axes.ylim(0.0, 1.0);
    }
};

NearestFound search_all(const NearestQuery& query, SampleBoxCache& boxes)
{
    NearestFound found;
    SearchEffort effort;
    EXPECT_TRUE(search_nearest(query, boxes, effort, found));
    return found;
}

// The distance of the nearest sample and of the nearest place on a segment.
std::pair<double, double> look_at_every_sample(const Axes& axes, const Data& d, float px, float py)
{
    const AxisMapping map(axes);
    double            vertex  = std::numeric_limits<double>::infinity();
    double            segment = vertex;
    for (size_t i = 0; i < d.x.size(); ++i)
    {
        const double x = map.to_screen_x(d.x[i]);
        const double y = map.to_screen_y(d.y[i]);
        vertex         = std::min(vertex, std::hypot(x - px, y - py));
        if (i > 0)
            segment = std::min(segment,
                               std::sqrt(probe::closest_on_segment(map.to_screen_x(d.x[i - 1]),
                                                                   map.to_screen_y(d.y[i - 1]),
                                                                   x,
                                                                   y,
                                                                   px,
                                                                   py)
                                             .dist2));
    }
    return {vertex, segment};
}

// A search with a worker thread, and the frames of the thread that asks.
struct Background
{
    std::atomic<int> woken{0};
    NearestSearch    search;

    explicit Background(size_t effort = 1000)
    {
        search.set_background([this] { ++woken; }, effort);
    }
    // Asks again when woken, as a window does.  Gives up after a minute.
    const NearestFound* wait(const std::function<NearestQuery()>& query)
    {
        for (int i = 0; i < 60'000; ++i)
        {
            if (const NearestFound* found = search.find(query()))
                return found;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return nullptr;
    }
};

}   // namespace

TEST(NearestSearch, FindsWhatALookAtEverySampleFinds)
{
    constexpr size_t N = 60'000;
    for (const Data& d : {cloud(N), spiral(N), noisy_curve(N)})
        for (const bool log_y : {false, true})
        {
            Plot  plot;
            Axes& ax = plot.axes;
            if (log_y)
            {
                ax.yscale(ScaleType::Log10);
                ax.ylim(0.01, 1.0);
            }
            ax.line(d.x, d.y);
            SampleBoxCache                        boxes;
            std::mt19937                          random(1);
            std::uniform_real_distribution<float> u(50.0f, 550.0f);
            for (int i = 0; i < 40; ++i)
            {
                const float px               = u(random);
                const float py               = u(random);
                const auto [vertex, segment] = look_at_every_sample(ax, d, px, py);
                const NearestFound found =
                    search_all(make_nearest_query(plot.figure, px, py, SNAP), boxes);
                const double distance = std::sqrt(found.vertex.distance2);
                // One within half a pixel of the pointer is as good as another, and
                // of a sorted line only the part around the pointer counts.
                if (vertex < 0.5)
                    EXPECT_LE(distance, 0.51);
                else if (vertex < SNAP || !std::ranges::is_sorted(d.x))
                    EXPECT_NEAR(distance, vertex, 0.01);
                else
                    EXPECT_GE(distance, vertex - 0.01);
                EXPECT_FLOAT_EQ(static_cast<float>(found.vertex.data_y),
                                d.y[found.vertex.point_index]);
                if (vertex > 0.5 && segment < SNAP - 0.1)
                {
                    ASSERT_TRUE(found.segment.found);
                    EXPECT_NEAR(std::sqrt(found.segment.distance2), segment, 0.01);
                }
            }
        }
}

TEST(NearestSearch, FindsAppendedSamplesAndForgetsTrimmedOnes)
{
    Plot           plot;
    const Data     d    = spiral(40'000);
    LineSeries&    line = plot.axes.line(d.x, d.y);
    SampleBoxCache boxes;
    const auto     nearest = [&](float px, float py)
    { return search_all(make_nearest_query(plot.figure, px, py, SNAP), boxes).vertex; };
    EXPECT_GT(nearest(20.0f, 20.0f).distance2, 100.0f);

    // One at a time: each changes what the last block of samples covers.
    for (int i = 0; i < 1500; ++i)
    {
        const double x = 0.02 + 0.00001 * i;
        line.append(x, 0.97);
        if (i % 97 != 0 && i < 1020)
            continue;
        const AxisMapping map(plot.axes);
        const NearestHit  hit = nearest(static_cast<float>(map.to_screen_x(x)),
                                       static_cast<float>(map.to_screen_y(0.97)));
        EXPECT_LT(hit.distance2, 0.3f);
        EXPECT_GE(hit.point_index, d.x.size());
    }
    // The old end of the spiral goes.
    const NearestHit before = nearest(450.0f, 300.0f);
    EXPECT_LT(before.point_index, 5000u);
    line.trim_to_max_points(30'000);
    const NearestHit after = nearest(450.0f, 300.0f);
    EXPECT_GT(after.distance2, before.distance2);
    EXPECT_NEAR(std::sqrt(after.distance2),
                look_at_every_sample(plot.axes,
                                     {{line.x_data().begin(), line.x_data().end()},
                                      {line.y_data().begin(), line.y_data().end()},
                                      {}},
                                     450.0f,
                                     300.0f)
                    .first,
                0.01);
}

TEST(NearestSearch, AMissingSampleOfALongLineIsFoundAtAnyHeight)
{
    Plot plot;
    Data d = noisy_curve(200'000);
    for (size_t i = 98'000; i < 102'000; ++i)
        d.y[i] = std::numeric_limits<float>::quiet_NaN();
    plot.axes.line(d.x, d.y);
    SampleBoxCache     boxes;
    const NearestFound found =
        search_all(make_nearest_query(plot.figure, 450.0f, 20.0f, 5.0f), boxes);
    ASSERT_TRUE(found.gap.found);
    EXPECT_NEAR(found.gap.screen_x, 450.0f, 0.1f);
}

TEST(NearestSearch, ALongSearchGivesTheSameResultFromTheWorker)
{
    const Data d = cloud(200'000);
    for (const bool line : {false, true})
    {
        Plot plot;
        if (line)
            plot.axes.line(d.x, d.y);
        else
            plot.axes.scatter(d.x, d.y);
        Background background;
        for (const float x : {100.0f, 300.0f, 777.0f})
        {
            const auto query = [&] { return make_nearest_query(plot.figure, x, 200.0f, SNAP); };
            const int  woken = background.woken;
            ASSERT_EQ(background.search.find(query()), nullptr);
            const NearestFound* found = background.wait(query);
            ASSERT_NE(found, nullptr);
            EXPECT_GT(background.woken, woken);
            EXPECT_FALSE(background.search.wants_frame());
            SampleBoxCache     boxes;
            const NearestFound expected = search_all(query(), boxes);
            EXPECT_EQ(found->vertex.point_index, expected.vertex.point_index);
            EXPECT_EQ(found->vertex.distance2, expected.vertex.distance2);
            EXPECT_EQ(found->segment.found, line);
            EXPECT_EQ(found->segment.distance2, expected.segment.distance2);
            // Known now.
            const auto answers = background.search.answers();
            EXPECT_NE(background.search.find(query()), nullptr);
            EXPECT_EQ(background.search.answers(), answers);
        }
    }
}

TEST(NearestSearch, ANewerPlaceStopsTheRunningSearch)
{
    const Data d = cloud(3'000'000);
    Plot       plot;
    plot.axes.line(d.x, d.y);
    Background background;
    const auto at = [&](float x) { return make_nearest_query(plot.figure, x, 200.0f, SNAP); };
    ASSERT_EQ(background.search.find(at(100.0f)), nullptr);
    // Not the result of the first place, and none of it later.
    ASSERT_EQ(background.search.find(at(500.0f)), nullptr);
    const NearestFound* found = background.wait([&] { return at(500.0f); });
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(background.search.answers(), 1u);
    EXPECT_NEAR(found->vertex.screen_x, 500.0f, 5.0f);

    ASSERT_EQ(background.search.find(at(600.0f)), nullptr);
    background.search.cancel();
    EXPECT_EQ(background.search.answers(), 1u);
    EXPECT_FALSE(background.search.wants_frame());

    // A click waits for its result.
    ASSERT_EQ(background.search.find(at(700.0f)), nullptr);
    found = background.search.find(at(700.0f), true);
    ASSERT_NE(found, nullptr);
    EXPECT_NEAR(found->vertex.screen_x, 700.0f, 5.0f);
}

TEST(NearestSearch, SamplesThatChangeDuringTheSearchCount)
{
    const Data d = cloud(500'000);
    Plot       plot;
    auto&      scatter = plot.axes.scatter(d.x, d.y);
    Background background;
    const auto query = [&] { return make_nearest_query(plot.figure, 300.0f, 200.0f, SNAP); };
    ASSERT_EQ(background.search.find(query()), nullptr);
    // All of them move while the worker reads the old ones.
    std::vector<float> y = d.y;
    for (float& v : y)
        v = 0.25f * v;
    scatter.set_y(y);
    // While samples change from frame to frame, no copy is made for the worker.
    for (int i = 0; i < 5; ++i)
    {
        scatter.append(0.5f, 0.1f);
        EXPECT_EQ(background.search.find(query()), nullptr);
    }
    const NearestFound* found = background.wait(query);
    ASSERT_NE(found, nullptr);
    SampleBoxCache boxes;
    EXPECT_EQ(found->vertex.point_index, search_all(query(), boxes).vertex.point_index);
    EXPECT_FLOAT_EQ(static_cast<float>(found->vertex.data_y),
                    scatter.y_data()[found->vertex.point_index]);
}

TEST(NearestSearch, SeriesAndFigureMayGoDuringTheSearch)
{
    const Data d    = cloud(500'000);
    auto       plot = std::make_unique<Plot>();
    plot->axes.scatter(d.x, d.y);
    plot->axes.line(d.x, d.y);
    Background background;
    const auto query = [&] { return make_nearest_query(plot->figure, 300.0f, 200.0f, SNAP); };
    ASSERT_EQ(background.search.find(query()), nullptr);
    plot->axes.remove_series(1);
    const NearestFound* found = background.wait(query);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->vertex.series_index, 0);
    EXPECT_FALSE(found->segment.found);

    plot->axes.line(d.x, d.y);
    (void)background.search.find(query());   // new samples: wait a frame
    ASSERT_EQ(background.search.find(query()), nullptr);
    plot.reset();
    // The destructor stops the worker.
}

TEST(NearestSearch, Series3DMayChangeAndGoDuringTheSearch)
{
    const Data d = cloud(300'000);
    Figure     figure({.width = 900, .height = 600});
    Axes3D&    axes = figure.subplot3d(1, 1, 1);
    axes.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    auto& points = axes.scatter3d(d.x, d.y, d.z);
    auto& line   = axes.line3d(d.x, d.y, d.z);
    axes.shapes3d().sphere(0.5, 0.5, 0.5, 0.1);
    // A surface at the back, a triangle at a time.
    std::vector<float>    vertices;
    std::vector<uint32_t> indices;
    for (uint32_t i = 0; i < 3000; ++i)
    {
        vertices.insert(vertices.end(), {d.x[i], d.y[i], d.z[i], 0.0f, 0.0f, 1.0f});
        indices.push_back(i);
    }
    MeshSeries& mesh = axes.mesh(vertices, indices);
    axes.auto_fit();

    Background background;
    const auto query = [&] { return make_nearest_query(figure, 450.0f, 300.0f, SNAP); };
    ASSERT_EQ(background.search.find(query()), nullptr);
    // The worker reads what was there when it started.
    points.append(0.5, 0.5, 0.5);
    line.set_x(d.y);
    mesh.set_vertices(std::span<const float>(vertices).first(600));
    const NearestFound* found = background.wait(query);
    ASSERT_NE(found, nullptr);
    ASSERT_EQ(found->picks.size(), 1u);
    const Nearest3DPickCandidate expected = find_nearest_3d_in_axes(axes, 450.0f, 300.0f);
    ASSERT_TRUE(expected.found);
    EXPECT_EQ(found->picks[0].series, expected.series);
    EXPECT_EQ(found->picks[0].point_index, expected.point_index);

    ASSERT_EQ(background.search.find(make_nearest_query(figure, 400.0f, 300.0f, SNAP)), nullptr);
    axes.clear_series();
    const NearestFound* none = background.wait(query);
    ASSERT_NE(none, nullptr);
    EXPECT_FALSE(none->picks[0].found);
}

TEST(NearestSearch, PointsAppendedToALong3DLineAreFound)
{
    const Data d = spiral(20'000);
    Figure     figure({.width = 900, .height = 600});
    Axes3D&    axes = figure.subplot3d(1, 1, 1);
    axes.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    axes.xlim(0.0, 1.0);
    axes.ylim(0.0, 1.0);
    axes.zlim(0.0, 1.0);
    LineSeries3D&  line = axes.line3d(d.x, d.y, d.z);
    SampleBoxCache boxes;
    for (int i = 0; i < 1200; ++i)
    {
        const vec3 p{0.02, 0.98 - 0.0001 * i, 0.9};
        line.append(p.x, p.y, p.z);
        if (i == 700)
            line.trim_to_max_points(20'000);
        const Projected3DPoint at = project_axes3d_data_point(axes, p);
        const NearestFound     found =
            search_all(make_nearest_query(figure, at.screen_x, at.screen_y, SNAP), boxes);
        ASSERT_TRUE(found.picks.at(0).found);
        ASSERT_LT(found.picks[0].distance_px, 0.1f);
        // Samples of two frames are closer together than a pixel.
        ASSERT_GE(found.picks[0].point_index + 60, line.point_count());
    }
}

// The cells next to a hole are picked like all others.
TEST(NearestSearch, ASurfaceWithHolesIsPicked)
{
    constexpr size_t   N = 60;
    std::vector<float> grid, z;
    for (size_t i = 0; i < N; ++i)
        grid.push_back(static_cast<float>(i) / (N - 1));
    for (size_t i = 0; i < N * N; ++i)
        z.push_back(i % 97 == 5 ? std::numeric_limits<float>::quiet_NaN() : 0.5f);
    Axes3D axes;
    axes.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    axes.xlim(0.0, 1.0);
    axes.ylim(0.0, 1.0);
    axes.zlim(0.0, 1.0);
    axes.surface(grid, grid, z);
    int picked = 0;
    int cells  = 0;
    for (size_t i = 0; i + 1 < N; i += 3)
        for (size_t j = 0; j + 1 < N; j += 3)
        {
            const size_t at = i * N + j;
            if (std::isnan(z[at]) || std::isnan(z[at + 1]) || std::isnan(z[at + N])
                || std::isnan(z[at + N + 1]))
                continue;
            const double           half = 0.5 / (N - 1);
            const Projected3DPoint p =
                project_axes3d_data_point(axes, {grid[j] + half, grid[i] + half, 0.5});
            ++cells;
            picked += pick_surface_3d_in_axes(axes, p.screen_x, p.screen_y).found ? 1 : 0;
        }
    EXPECT_GT(cells, 300);
    EXPECT_EQ(picked, cells);
}

// ── The value at an x of long series in unsorted order ──────────────────────

namespace
{
// Asks a frame at a time until the whole series is known.
probe::ProbeSample at_x(probe::XIndex&   index,
                        const Series&    series,
                        double           x,
                        probe::ProbeMode mode,
                        double           tolerance = 0.0)
{
    for (int frame = 0; frame < 1000; ++frame)
    {
        index.begin_frame();
        const probe::ProbeSample r = probe::sample_series_at_x(series,
                                                               x,
                                                               mode,
                                                               ScaleType::Linear,
                                                               ScaleType::Linear,
                                                               &index,
                                                               tolerance);
        if (!index.incomplete())
            return r;
    }
    ADD_FAILURE();
    return {};
}
}   // namespace

TEST(XIndex, ReadsWhatALookAtEverySampleReads)
{
    constexpr size_t N    = 150'000;
    Data             down = noisy_curve(N);
    std::ranges::reverse(down.x);
    Data gaps = down;
    for (size_t i = 0; i < N; i += 7)
        gaps.y[i] = std::numeric_limits<float>::quiet_NaN();
    for (size_t i = 5000; i < 9000; ++i)
        gaps.x[i] = std::numeric_limits<float>::quiet_NaN();
    for (const Data& d : {down, gaps, spiral(N), cloud(N)})
        for (const probe::ProbeMode mode :
             {probe::ProbeMode::Interpolate, probe::ProbeMode::Nearest})
        {
            Axes          axes;
            LineSeries&   line = axes.line(d.x, d.y);
            StemSeries&   stem = axes.stem(d.x, d.y);
            probe::XIndex index;
            for (int i = -5; i < 105; ++i)
                for (const Series* s :
                     {static_cast<const Series*>(&line), static_cast<const Series*>(&stem)})
                {
                    const double             x        = 0.01 * i + 0.00012345;
                    const probe::ProbeSample expected = probe::sample_series_at_x(*s, x, mode);
                    const probe::ProbeSample got      = at_x(index, *s, x, mode);
                    ASSERT_EQ(got.valid, expected.valid) << x;
                    ASSERT_EQ(got.x, expected.x);
                    ASSERT_EQ(got.y, expected.y);
                    ASSERT_EQ(got.interpolated, expected.interpolated);
                }
        }
}

// All of it is never known, but there is a row in every frame.
TEST(XIndex, ReadsASeriesThatIsReplacedInEveryFrame)
{
    constexpr size_t N    = 600'000;
    Data             down = noisy_curve(N);
    std::ranges::reverse(down.x);
    const Data points = cloud(N);
    for (const bool one_way : {true, false})
    {
        const Data&   d = one_way ? down : points;
        LineSeries    line(d.x, d.y);
        LineSeries    other(down.x, down.y);
        probe::XIndex index;
        const auto    read = [&](const Series& s, double x)
        {
            return probe::sample_series_at_x(s,
                                             x,
                                             probe::ProbeMode::Interpolate,
                                             ScaleType::Linear,
                                             ScaleType::Linear,
                                             &index);
        };
        for (int frame = 0; frame < 20; ++frame)
        {
            line.set_x(d.x);
            index.begin_frame();
            const double             x = 0.05 + 0.04 * frame;
            const probe::ProbeSample r = read(line, x);
            EXPECT_TRUE(index.incomplete());
            ASSERT_TRUE(r.valid) << x;
            EXPECT_NEAR(r.x, x, 1e-3);
            ASSERT_LT(r.index, N);
            EXPECT_NEAR(d.x[r.index], x, 1e-3);
            if (one_way)   // the segment is found, so its value is the exact one
                EXPECT_EQ(r.y, probe::sample_series_at_x(line, x, probe::ProbeMode::Interpolate).y);
            else
                EXPECT_EQ(r.y, d.y[r.index]);
            EXPECT_FALSE(read(line, 1.5).valid);
            // It leaves the time to look at the series that stays.
            read(other, x);
        }
        index.begin_frame();
        read(other, 0.5);
        EXPECT_FALSE(index.incomplete());

        // At rest it is looked at, too: of the points one that is near enough
        // out of all.
        const probe::ProbeSample want =
            probe::sample_series_at_x(line, 0.4567, probe::ProbeMode::Interpolate);
        const probe::ProbeSample got = at_x(index, line, 0.4567, probe::ProbeMode::Interpolate);
        EXPECT_NEAR(got.x, want.x, 1e-5);
        if (one_way)
        {
            EXPECT_EQ(got.y, want.y);
        }
    }
}

TEST(XIndex, FollowsAppendsAndTrims)
{
    Data d = noisy_curve(100'000);
    std::ranges::reverse(d.x);
    LineSeries    line(d.x, d.y);
    probe::XIndex index;
    EXPECT_FALSE(at_x(index, line, -0.05, probe::ProbeMode::Interpolate).valid);
    for (int i = 0; i < 3000; ++i)
    {
        line.append(-0.0001 * i, 7.0);
        if (i == 1500)
            line.trim_to_max_points(60'000);
        if (i % 50 != 1 && i != 1500)
            continue;
        // One frame is enough for the new end.
        index.begin_frame();
        const probe::ProbeSample r = probe::sample_series_at_x(line,
                                                               -0.0001 * i + 0.00005,
                                                               probe::ProbeMode::Interpolate,
                                                               ScaleType::Linear,
                                                               ScaleType::Linear,
                                                               &index);
        ASSERT_FALSE(index.incomplete());
        ASSERT_TRUE(r.valid) << i;
        ASSERT_FLOAT_EQ(static_cast<float>(r.y), 7.0f);
    }
    EXPECT_FALSE(at_x(index, line, 0.9, probe::ProbeMode::Interpolate).valid);
}

#ifdef SPECTRA_TEST_HOVER

namespace
{
struct Hover
{
    struct Context
    {
        Context()
        {
            ImGui::CreateContext();
            ImGuiIO& io    = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DeltaTime   = 1.0f / 60.0f;
            io.DisplaySize = ImVec2(900.0f, 600.0f);
            // A data tip is measured with the font.
            io.Fonts->AddFontDefault();
            unsigned char* pixels = nullptr;
            int            w      = 0;
            int            h      = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
            ImGui::NewFrame();
        }
        ~Context()
        {
            ImGui::EndFrame();
            ImGui::DestroyContext();
        }
    } context;
    std::atomic<int> woken{0};
    Plot             plot;
    DataInteraction  di;

    void point(double x, double y)
    {
        CursorReadout cursor;
        cursor.valid    = true;
        cursor.screen_x = x;
        cursor.screen_y = y;
        di.update(cursor, plot.figure);
    }
    // Draws frames when woken only.
    void rest(double x, double y)
    {
        for (int i = 0; i < 60'000 && di.search_pending(); ++i)
        {
            if (di.wants_frame())
                point(x, y);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};
}   // namespace

TEST(BackgroundHover, TheTipComesWhenItsSampleIsFound)
{
    const Data d = cloud(400'000);
    Hover      h;
    auto&      scatter = h.plot.axes.scatter(d.x, d.y);
    h.di.set_background_search([&] { ++h.woken; }, 1000);
    h.point(300.0, 200.0);
    EXPECT_TRUE(h.di.search_pending());
    EXPECT_FALSE(h.di.nearest_point().found);
    h.rest(300.0, 200.0);
    ASSERT_FALSE(h.di.search_pending());
    ASSERT_TRUE(h.di.nearest_point().found);
    EXPECT_LT(h.di.nearest_point().distance_px, 3.0f);
    EXPECT_EQ(h.di.nearest_point().series, &scatter);
    const size_t shown = h.di.nearest_point().point_index;

    // The pointer goes on: no tip of the old place.
    h.point(500.0, 200.0);
    EXPECT_TRUE(h.di.search_pending());
    EXPECT_FALSE(h.di.nearest_point().found);
    h.point(300.0, 200.0);
    h.rest(300.0, 200.0);
    ASSERT_EQ(h.di.nearest_point().point_index, shown);

    // A click takes the sample that is shown, a pixel further too.
    ASSERT_TRUE(h.di.on_mouse_click_datatip_only(0, 301.0, 201.0));
    ASSERT_EQ(h.di.markers().size(), 1u);
    EXPECT_EQ(h.di.markers()[0].point_index, shown);

    // With none shown, it waits for the one at its place.
    h.point(600.0, 400.0);
    ASSERT_TRUE(h.di.search_pending());
    ASSERT_TRUE(h.di.on_mouse_click_datatip_only(0, 600.0, 400.0));
    ASSERT_EQ(h.di.markers().size(), 2u);
    const AxisMapping map(h.plot.axes);
    EXPECT_NEAR(map.to_screen_x(h.di.markers()[1].data_x), 600.0, 3.0);
    EXPECT_NEAR(map.to_screen_y(h.di.markers()[1].data_y), 400.0, 3.0);

    // The series goes while it is searched.
    h.point(200.0, 100.0);
    ASSERT_TRUE(h.di.search_pending());
    h.plot.axes.clear_series();
    h.point(200.0, 100.0);
    h.rest(200.0, 100.0);
    EXPECT_FALSE(h.di.nearest_point().found);
}

// Points above and below the view: each is looked at before it is certain that
// none is in it.
TEST(BackgroundHover, TheArrowToTheDataAsksForFramesUntilItIsThere)
{
    Data d = cloud(400'000);
    for (float& y : d.y)
        y = y < 0.5f ? 0.0f : 1.0f;
    Hover h;
    h.plot.axes.scatter(d.x, d.y);
    h.plot.axes.ylim(0.3, 0.6);
    h.di.draw_overlays(900.0f, 600.0f, &h.plot.figure, nullptr);
    EXPECT_EQ(h.di.offview_hints_drawn(), 0);
    int frames = 1;
    for (; h.di.wants_frame() && frames < 100; ++frames)
        h.di.draw_overlays(900.0f, 600.0f, &h.plot.figure, nullptr);
    EXPECT_GT(frames, 1);
    EXPECT_LT(frames, 10);
    EXPECT_EQ(h.di.offview_hints_drawn(), 1);
}

TEST(BackgroundHover, ASmallPlotAnswersAtOnce)
{
    const Data d = cloud(20'000);
    Hover      h;
    h.plot.axes.line(d.x, d.y);
    h.di.set_background_search([&] { ++h.woken; });
    for (double x = 100.0; x < 800.0; x += 20.0)
    {
        h.point(x, 300.0);
        ASSERT_FALSE(h.di.search_pending());
        ASSERT_TRUE(h.di.nearest_point().found);
    }
    EXPECT_EQ(h.woken, 0);
}

TEST(BackgroundHover, AFigureClosesDuringItsSearch)
{
    const Data d = cloud(400'000);
    Hover      h;
    auto       other = std::make_unique<Plot>();
    other->axes.scatter(d.x, d.y);
    h.di.set_background_search([&] { ++h.woken; }, 1000);
    CursorReadout cursor;
    cursor.valid    = true;
    cursor.screen_x = 300.0;
    cursor.screen_y = 300.0;
    h.di.update(cursor, other->figure);
    ASSERT_TRUE(h.di.search_pending());
    h.di.clear_figure_cache(&other->figure);
    other.reset();
    h.point(300.0, 300.0);
    EXPECT_FALSE(h.di.search_pending());
    EXPECT_FALSE(h.di.nearest_point().found);
}

TEST(BackgroundHover, ADraggedTipFollowsWhenItsSampleIsFound)
{
    const Data d = cloud(400'000);
    Hover      h;
    h.plot.axes.scatter(d.x, d.y);
    h.di.set_background_search([&] { ++h.woken; }, 1000);
    h.point(300.0, 200.0);
    ASSERT_TRUE(h.di.on_mouse_click_datatip_only(0, 300.0, 200.0));
    ASSERT_EQ(h.di.markers().size(), 1u);
    const AxisMapping map(h.plot.axes);
    const auto        tip_x = [&] { return map.to_screen_x(h.di.markers()[0].data_x); };
    const double      x0    = tip_x();
    const double      y0    = map.to_screen_y(h.di.markers()[0].data_y);
    ASSERT_TRUE(h.di.begin_marker_drag(x0, y0));
    h.di.update_marker_drag(500.0, 300.0);
    EXPECT_NEAR(tip_x(), x0, 0.01);
    for (int i = 0; i < 60'000 && std::abs(tip_x() - 500.0) > 5.0; ++i)
    {
        h.point(500.0, 300.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_NEAR(tip_x(), 500.0, 5.0);
    // Let go before the next one is found: the tip is where the pointer is.
    h.di.update_marker_drag(700.0, 300.0);
    h.di.end_marker_drag(700.0, 300.0, true, 0);
    EXPECT_NEAR(tip_x(), 700.0, 5.0);
}

TEST(BackgroundHover, TheMeasureToolSnapsWhenTheSampleIsFound)
{
    const Data d = cloud(400'000);
    Hover      h;
    auto&      scatter = h.plot.axes.scatter(d.x, d.y);
    const auto expected =
        measure::snap_to_data(h.plot.axes, AxisMapping(h.plot.axes), 300.0, 200.0, 12.0);
    ASSERT_TRUE(expected.found);
    h.di.set_background_search([&] { ++h.woken; }, 1000);
    measure::SnapPoint snap = h.di.snap_to_data(h.plot.axes, 300.0, 200.0, 12.0, false);
    EXPECT_FALSE(snap.found);
    EXPECT_TRUE(h.di.snap_pending());
    for (int i = 0; i < 60'000 && h.di.snap_pending(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        snap = h.di.snap_to_data(h.plot.axes, 300.0, 200.0, 12.0, false);
        h.point(300.0, 200.0);   // a frame between the questions keeps the search
    }
    ASSERT_TRUE(snap.found);
    EXPECT_EQ(snap.series, &scatter);
    EXPECT_NEAR(snap.distance_px, expected.distance_px, 0.51);
    // A click does not wait for a frame.
    snap = h.di.snap_to_data(h.plot.axes, 640.0, 200.0, 12.0, true);
    ASSERT_TRUE(snap.found);
    EXPECT_NEAR(AxisMapping(h.plot.axes).to_screen_x(snap.x), 640.0, 3.0);
    // Out of reach, or not a line or scatter.
    h.plot.axes.clear_series();
    h.plot.axes.stem(d.x, d.y);
    EXPECT_FALSE(h.di.snap_to_data(h.plot.axes, 640.0, 200.0, 12.0, true).found);
}

#endif
