#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <limits>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include "core/state_strips.hpp"
#include "ui/overlay/axes3d_pick.hpp"
#include "ui/overlay/readout_format.hpp"
#include "data/sorted_x_query.hpp"
#include "ui/overlay/offview_hint.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_TEST_HOVER 1
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "doc/doc_state.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data/axis_link.hpp"
    #include "ui/input/gesture_recognizer.hpp"
    #include "ui/input/input.hpp"
    #include "ui/theme/theme.hpp"
#endif

// DataInteraction and its components are ImGui-guarded.
// These tests exercise the pure-logic parts (nearest-point, markers)
// without requiring a running ImGui context, by testing the underlying
// data structures directly.

using namespace spectra;

TEST(SortedXQuery, NarrowsMillionPointInteractionToVisibleCandidates)
{
    std::vector<float> x(1'000'000);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(i);

    auto range = sorted_x_query_range(x, 500'000.0, 12.0);
    EXPECT_LE(range.end - range.begin, 28u);
    EXPECT_LE(range.begin, 500'000u);
    EXPECT_GT(range.end, 500'000u);
}

TEST(SortedXQuery, KeepsSmallSeriesOnLinearPath)
{
    std::vector<float> x     = {0.0f, 1.0f, 2.0f};
    auto               range = sorted_x_query_range(x, 1.0, 0.1);
    EXPECT_EQ(range.begin, 0u);
    EXPECT_EQ(range.end, x.size());
}

TEST(SortedXQuery, PreservesDoublePrecisionAroundLargeOffsets)
{
    std::vector<float> x(1'000);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = 1.0e9f + static_cast<float>(i * 128);

    const double center = static_cast<double>(x[500]) + 40.0;
    auto         range  = sorted_x_query_range(x, center, 10.0);
    EXPECT_EQ(range.begin, 500u);
    EXPECT_EQ(range.end, 502u);
}

// ─── Nearest-point logic (standalone, mirrors DataInteraction::find_nearest) ──

namespace
{

struct NearestPointResult
{
    bool          found       = false;
    const Series* series      = nullptr;
    size_t        point_index = 0;
    float         data_x = 0.0f, data_y = 0.0f;
    float         screen_x = 0.0f, screen_y = 0.0f;
    float         distance_px = 0.0f;
};

// Standalone nearest-point query for testing without ImGui
NearestPointResult find_nearest_standalone(float       cursor_screen_x,
                                           float       cursor_screen_y,
                                           const Axes& axes,
                                           const Rect& viewport)
{
    NearestPointResult best;
    best.found       = false;
    best.distance_px = 1e30f;

    auto  xlim    = axes.x_limits();
    auto  ylim    = axes.y_limits();
    float x_range = xlim.max - xlim.min;
    float y_range = ylim.max - ylim.min;
    if (x_range == 0.0f)
        x_range = 1.0f;
    if (y_range == 0.0f)
        y_range = 1.0f;

    for (auto& series_ptr : axes.series())
    {
        if (!series_ptr || !series_ptr->visible())
            continue;

        const float* x_data = nullptr;
        const float* y_data = nullptr;
        size_t       count  = 0;

        if (auto* ls = dynamic_cast<LineSeries*>(series_ptr.get()))
        {
            x_data = ls->x_data().data();
            y_data = ls->y_data().data();
            count  = ls->point_count();
        }
        else if (auto* sc = dynamic_cast<ScatterSeries*>(series_ptr.get()))
        {
            x_data = sc->x_data().data();
            y_data = sc->y_data().data();
            count  = sc->point_count();
        }

        if (!x_data || !y_data || count == 0)
            continue;

        for (size_t i = 0; i < count; ++i)
        {
            float norm_x = (x_data[i] - xlim.min) / x_range;
            float norm_y = (y_data[i] - ylim.min) / y_range;
            float sx     = viewport.x + norm_x * viewport.w;
            float sy     = viewport.y + (1.0f - norm_y) * viewport.h;

            float dx   = cursor_screen_x - sx;
            float dy   = cursor_screen_y - sy;
            float dist = std::sqrt(dx * dx + dy * dy);

            if (dist < best.distance_px)
            {
                best.found       = true;
                best.series      = series_ptr.get();
                best.point_index = i;
                best.data_x      = x_data[i];
                best.data_y      = y_data[i];
                best.screen_x    = sx;
                best.screen_y    = sy;
                best.distance_px = dist;
            }
        }
    }

    return best;
}

}   // anonymous namespace

// ─── Tests ──────────────────────────────────────────────────────────────────

class DataInteractionTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        // Create axes with known viewport and limits
        axes_ = std::make_unique<Axes>();
        axes_->xlim(0.0f, 10.0f);
        axes_->ylim(0.0f, 10.0f);
        axes_->set_viewport(Rect{100.0f, 100.0f, 800.0f, 600.0f});

        // Add a line series with known points
        std::vector<float> x    = {0.0f, 2.5f, 5.0f, 7.5f, 10.0f};
        std::vector<float> y    = {0.0f, 5.0f, 10.0f, 5.0f, 0.0f};
        auto&              line = axes_->line(x, y);
        line.label("test_series");
    }

    std::unique_ptr<Axes> axes_;
};

TEST_F(DataInteractionTest, NearestPointFindsExactMatch)
{
    // Point (5.0, 10.0) maps to screen (500, 100) in our viewport
    // viewport: x=100, y=100, w=800, h=600
    // norm_x = 0.5 -> screen_x = 100 + 0.5*800 = 500
    // norm_y = 1.0 -> screen_y = 100 + (1-1)*600 = 100
    auto result = find_nearest_standalone(500.0f, 100.0f, *axes_, axes_->viewport());
    ASSERT_TRUE(result.found);
    EXPECT_EQ(result.point_index, 2u);
    EXPECT_FLOAT_EQ(result.data_x, 5.0f);
    EXPECT_FLOAT_EQ(result.data_y, 10.0f);
    EXPECT_NEAR(result.distance_px, 0.0f, 0.5f);
}

TEST_F(DataInteractionTest, NearestPointFindsClosest)
{
    // Cursor near point (2.5, 5.0) -> screen (300, 400)
    // norm_x = 0.25 -> 100 + 0.25*800 = 300
    // norm_y = 0.5  -> 100 + 0.5*600 = 400
    auto result = find_nearest_standalone(305.0f, 405.0f, *axes_, axes_->viewport());
    ASSERT_TRUE(result.found);
    EXPECT_EQ(result.point_index, 1u);
    EXPECT_FLOAT_EQ(result.data_x, 2.5f);
    EXPECT_FLOAT_EQ(result.data_y, 5.0f);
}

TEST_F(DataInteractionTest, NearestPointSnapsToActualData)
{
    // Cursor between two points — should snap to nearest, not interpolate
    // Midpoint between (2.5,5) and (5,10) in screen space
    // (2.5,5) -> screen (300, 400)
    // (5,10)  -> screen (500, 100)
    // Midpoint: (400, 250)
    auto result = find_nearest_standalone(400.0f, 250.0f, *axes_, axes_->viewport());
    ASSERT_TRUE(result.found);
    // Should be one of the actual data points, not an interpolated value
    bool is_actual_point = (result.point_index == 1 || result.point_index == 2);
    EXPECT_TRUE(is_actual_point);
}

TEST_F(DataInteractionTest, NearestPointEmptySeriesReturnsNotFound)
{
    Axes empty_axes;
    empty_axes.xlim(0.0f, 10.0f);
    empty_axes.ylim(0.0f, 10.0f);
    empty_axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});

    auto result = find_nearest_standalone(400.0f, 300.0f, empty_axes, empty_axes.viewport());
    EXPECT_FALSE(result.found);
}

TEST_F(DataInteractionTest, NearestPointHiddenSeriesSkipped)
{
    // Hide the series
    for (auto& s : axes_->series_mut())
    {
        if (s)
            s->visible(false);
    }

    auto result = find_nearest_standalone(500.0f, 100.0f, *axes_, axes_->viewport());
    EXPECT_FALSE(result.found);
}

TEST_F(DataInteractionTest, NearestPointScatterSeries)
{
    Axes scatter_axes;
    scatter_axes.xlim(0.0f, 100.0f);
    scatter_axes.ylim(0.0f, 100.0f);
    scatter_axes.set_viewport(Rect{0.0f, 0.0f, 1000.0f, 1000.0f});

    std::vector<float> x = {10.0f, 50.0f, 90.0f};
    std::vector<float> y = {10.0f, 50.0f, 90.0f};
    scatter_axes.scatter(x, y).label("scatter_test");

    // Cursor near (50, 50) -> screen (500, 500)
    auto result = find_nearest_standalone(500.0f, 500.0f, scatter_axes, scatter_axes.viewport());
    ASSERT_TRUE(result.found);
    EXPECT_EQ(result.point_index, 1u);
    EXPECT_FLOAT_EQ(result.data_x, 50.0f);
    EXPECT_FLOAT_EQ(result.data_y, 50.0f);
}

TEST_F(DataInteractionTest, NearestPointFirstAndLastPoints)
{
    // Test snapping to first point (0, 0) -> screen (100, 700)
    auto result = find_nearest_standalone(100.0f, 700.0f, *axes_, axes_->viewport());
    ASSERT_TRUE(result.found);
    EXPECT_EQ(result.point_index, 0u);
    EXPECT_FLOAT_EQ(result.data_x, 0.0f);
    EXPECT_FLOAT_EQ(result.data_y, 0.0f);

    // Test snapping to last point (10, 0) -> screen (900, 700)
    result = find_nearest_standalone(900.0f, 700.0f, *axes_, axes_->viewport());
    ASSERT_TRUE(result.found);
    EXPECT_EQ(result.point_index, 4u);
    EXPECT_FLOAT_EQ(result.data_x, 10.0f);
    EXPECT_FLOAT_EQ(result.data_y, 0.0f);
}

// ─── DataMarker logic tests (standalone, no ImGui) ──────────────────────────

namespace
{

struct TestMarker
{
    float         data_x, data_y;
    const Series* series;
    size_t        point_index;
};

// Standalone data_to_screen for testing
void data_to_screen(float       data_x,
                    float       data_y,
                    const Rect& viewport,
                    float       xlim_min,
                    float       xlim_max,
                    float       ylim_min,
                    float       ylim_max,
                    float&      screen_x,
                    float&      screen_y)
{
    float x_range = xlim_max - xlim_min;
    float y_range = ylim_max - ylim_min;
    if (x_range == 0.0f)
        x_range = 1.0f;
    if (y_range == 0.0f)
        y_range = 1.0f;
    float norm_x = (data_x - xlim_min) / x_range;
    float norm_y = (data_y - ylim_min) / y_range;
    screen_x     = viewport.x + norm_x * viewport.w;
    screen_y     = viewport.y + (1.0f - norm_y) * viewport.h;
}

int marker_hit_test(const std::vector<TestMarker>& markers,
                    float                          screen_x,
                    float                          screen_y,
                    const Rect&                    viewport,
                    float                          xlim_min,
                    float                          xlim_max,
                    float                          ylim_min,
                    float                          ylim_max,
                    float                          radius_px = 10.0f)
{
    for (size_t i = 0; i < markers.size(); ++i)
    {
        float sx, sy;
        data_to_screen(markers[i].data_x,
                       markers[i].data_y,
                       viewport,
                       xlim_min,
                       xlim_max,
                       ylim_min,
                       ylim_max,
                       sx,
                       sy);
        float dx = screen_x - sx;
        float dy = screen_y - sy;
        if (dx * dx + dy * dy <= radius_px * radius_px)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

}   // anonymous namespace

TEST(DataMarkerTest, HitTestFindsMarker)
{
    Rect                    vp{0.0f, 0.0f, 1000.0f, 1000.0f};
    std::vector<TestMarker> markers;
    markers.push_back({50.0f, 50.0f, nullptr, 0});

    // Marker at (50,50) -> screen (500, 500)
    int idx = marker_hit_test(markers, 502.0f, 498.0f, vp, 0.0f, 100.0f, 0.0f, 100.0f);
    EXPECT_EQ(idx, 0);
}

TEST(DataMarkerTest, HitTestMissesDistantClick)
{
    Rect                    vp{0.0f, 0.0f, 1000.0f, 1000.0f};
    std::vector<TestMarker> markers;
    markers.push_back({50.0f, 50.0f, nullptr, 0});

    // Click far from marker
    int idx = marker_hit_test(markers, 100.0f, 100.0f, vp, 0.0f, 100.0f, 0.0f, 100.0f);
    EXPECT_EQ(idx, -1);
}

TEST(DataMarkerTest, HitTestMultipleMarkers)
{
    Rect                    vp{0.0f, 0.0f, 1000.0f, 1000.0f};
    std::vector<TestMarker> markers;
    markers.push_back({10.0f, 10.0f, nullptr, 0});
    markers.push_back({90.0f, 90.0f, nullptr, 1});

    // Click near second marker (90,90) -> screen (900, 100)
    int idx = marker_hit_test(markers, 901.0f, 101.0f, vp, 0.0f, 100.0f, 0.0f, 100.0f);
    EXPECT_EQ(idx, 1);
}

TEST(DataMarkerTest, MarkerPersistsThroughZoom)
{
    // Verify that data_to_screen correctly maps after limit changes
    Rect  vp{0.0f, 0.0f, 1000.0f, 1000.0f};
    float sx1, sy1, sx2, sy2;

    // Before zoom: limits [0, 100]
    data_to_screen(50.0f, 50.0f, vp, 0.0f, 100.0f, 0.0f, 100.0f, sx1, sy1);
    EXPECT_FLOAT_EQ(sx1, 500.0f);
    EXPECT_FLOAT_EQ(sy1, 500.0f);

    // After zoom: limits [25, 75] — marker should move to edges
    data_to_screen(50.0f, 50.0f, vp, 25.0f, 75.0f, 25.0f, 75.0f, sx2, sy2);
    EXPECT_FLOAT_EQ(sx2, 500.0f);   // Still centered
    EXPECT_FLOAT_EQ(sy2, 500.0f);

    // Point at (25, 25) should now be at bottom-left
    data_to_screen(25.0f, 25.0f, vp, 25.0f, 75.0f, 25.0f, 75.0f, sx2, sy2);
    EXPECT_FLOAT_EQ(sx2, 0.0f);
    EXPECT_FLOAT_EQ(sy2, 1000.0f);
}

// ─── 3D nearest-point pick ───────────────────────────────────────────────────

TEST(Axes3DPickTest, FindsNearestScatterPoint)
{
    Axes3D axes;
    axes.xlim(-2.0, 2.0);
    axes.ylim(-2.0, 2.0);
    axes.zlim(-2.0, 2.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    axes.camera().set_azimuth(45.0f).set_elevation(30.0f).set_distance(8.0f);

    std::vector<float> xs = {0.0f, 1.5f};
    std::vector<float> ys = {0.0f, 0.0f};
    std::vector<float> zs = {0.0f, 0.0f};
    axes.scatter3d(xs, ys, zs);

    const Projected3DPoint origin = project_axes3d_data_point(axes, {0.0f, 0.0f, 0.0f});
    ASSERT_TRUE(origin.visible);

    auto pick = find_nearest_3d_in_axes(axes, origin.screen_x + 2.0f, origin.screen_y + 2.0f);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.point_index, 0u);
    EXPECT_FLOAT_EQ(pick.data_x, 0.0f);
    EXPECT_FLOAT_EQ(pick.data_y, 0.0f);
    EXPECT_FLOAT_EQ(pick.data_z, 0.0f);
    EXPECT_LT(pick.distance_px, 8.0f);
}

TEST(Axes3DPickTest, PrefersFrontmostWhenOverlapping)
{
    Axes3D axes;
    axes.xlim(-2.0, 2.0);
    axes.ylim(-2.0, 2.0);
    axes.zlim(-2.0, 2.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    axes.camera().set_azimuth(0.0f).set_elevation(0.0f).set_distance(8.0f);

    std::vector<float> xs2 = {0.0f, 0.0f};
    std::vector<float> ys2 = {0.0f, 0.0f};
    std::vector<float> zs2 = {-1.0f, 1.0f};
    axes.scatter3d(xs2, ys2, zs2);

    const Projected3DPoint proj = project_axes3d_data_point(axes, {0.0f, 0.0f, 1.0f});
    ASSERT_TRUE(proj.visible);

    auto pick = find_nearest_3d_in_axes(axes, proj.screen_x, proj.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_FLOAT_EQ(pick.data_z, 1.0f);
}

namespace
{

// 5 x 5 surface z = x + y over [-2, 2]^2 in a 2D-like top view.
Axes3D& surface_axes(Axes3D& axes)
{
    axes.xlim(-2.0, 2.0);
    axes.ylim(-2.0, 2.0);
    axes.zlim(-5.0, 5.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    axes.camera().set_azimuth(30.0f).set_elevation(40.0f).set_distance(10.0f);
    std::vector<float> g = {-2.0f, -1.0f, 0.0f, 1.0f, 2.0f};
    std::vector<float> z;
    for (float y : g)
        for (float x : g)
            z.push_back(x + y);
    axes.surface(g, g, z);
    return axes;
}

}   // namespace

TEST(Axes3DPickTest, SurfaceUnderCursorSnapsToVertex)
{
    Axes3D axes;
    surface_axes(axes);

    // Cursor a little off the projection of vertex (1, 0, 1): the ray hits the
    // surface next to it and the pick snaps to that grid vertex.
    const Projected3DPoint v = project_axes3d_data_point(axes, {1.0f, 0.0f, 1.0f});
    ASSERT_TRUE(v.visible);
    const auto pick = find_nearest_3d_in_axes(axes, v.screen_x + 3.0f, v.screen_y - 2.0f);
    ASSERT_TRUE(pick.found);
    EXPECT_NE(dynamic_cast<const SurfaceSeries*>(pick.series), nullptr);
    EXPECT_FLOAT_EQ(pick.data_x, 1.0f);
    EXPECT_FLOAT_EQ(pick.data_y, 0.0f);
    EXPECT_FLOAT_EQ(pick.data_z, 1.0f);
    EXPECT_EQ(pick.point_index, 2u * 5u + 3u);   // row y = 0, column x = 1
    EXPECT_FLOAT_EQ(pick.distance_px, 0.0f);
}

TEST(Axes3DPickTest, NoSurfaceHitOffTheSurface)
{
    Axes3D axes;
    surface_axes(axes);
    // Top-left corner of the viewport: outside the projected surface.
    const auto pick = pick_surface_3d_in_axes(axes, 2.0f, 2.0f);
    EXPECT_FALSE(pick.found);
}

TEST(Axes3DPickTest, MeshUnderCursorIsPicked)
{
    Axes3D axes;
    axes.xlim(-1.0, 1.0);
    axes.ylim(-1.0, 1.0);
    axes.zlim(-1.0, 1.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 600.0f, 600.0f});
    axes.camera().set_azimuth(20.0f).set_elevation(60.0f).set_distance(10.0f);
    // One triangle in the z = 0.5 plane: {x, y, z, nx, ny, nz} per vertex.
    std::vector<float> verts =
        {-0.8f, -0.8f, 0.5f, 0, 0, 1, 0.8f, -0.8f, 0.5f, 0, 0, 1, 0.0f, 0.8f, 0.5f, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    axes.mesh(verts, idx);

    const Projected3DPoint c = project_axes3d_data_point(axes, {0.0f, -0.2f, 0.5f});
    ASSERT_TRUE(c.visible);
    const auto pick = find_nearest_3d_in_axes(axes, c.screen_x, c.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_NE(dynamic_cast<const MeshSeries*>(pick.series), nullptr);
    EXPECT_FLOAT_EQ(pick.data_z, 0.5f);
}

TEST(Axes3DPickTest, WireframeSurfacePicksGridLinesNotCells)
{
    Axes3D axes;
    surface_axes(axes);
    auto* surf = dynamic_cast<SurfaceSeries*>(axes.series()[0].get());
    ASSERT_NE(surf, nullptr);
    surf->wireframe(true);

    // The middle of an open cell is see-through: nothing to pick.
    const Projected3DPoint cell = project_axes3d_data_point(axes, {0.5f, 0.5f, 1.0f});
    ASSERT_TRUE(cell.visible);
    EXPECT_FALSE(pick_surface_3d_in_axes(axes, cell.screen_x, cell.screen_y).found);

    // Near a grid line (row y = 0, between x = 0 and x = 1, closer to x = 1)
    // the line is picked and snaps to its nearer vertex.
    const Projected3DPoint line = project_axes3d_data_point(axes, {0.7f, 0.0f, 0.7f});
    ASSERT_TRUE(line.visible);
    const auto pick = pick_surface_3d_in_axes(axes, line.screen_x + 1.0f, line.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.series, surf);
    EXPECT_FLOAT_EQ(pick.data_x, 1.0f);
    EXPECT_FLOAT_EQ(pick.data_y, 0.0f);
    EXPECT_FLOAT_EQ(pick.data_z, 1.0f);
    EXPECT_LE(pick.distance_px, WIREFRAME_PICK_PX);
}

TEST(Axes3DPickTest, PointSeenThroughWireframeCellWins)
{
    Axes3D axes;
    surface_axes(axes);
    auto* surf = dynamic_cast<SurfaceSeries*>(axes.series()[0].get());
    ASSERT_NE(surf, nullptr);

    // A scatter point straight behind the middle of a cell, on the cursor ray.
    const Projected3DPoint cell = project_axes3d_data_point(axes, {0.5f, 0.5f, 1.0f});
    ASSERT_TRUE(cell.visible);
    vec3 o, d;
    ASSERT_TRUE(axes3d_cursor_ray(axes, cell.screen_x, cell.screen_y, o, d));
    const vec3         behind = vec3{0.5, 0.5, 1.0} + vec3_normalize(d) * 1.0;
    std::vector<float> xs     = {static_cast<float>(behind.x)};
    std::vector<float> ys     = {static_cast<float>(behind.y)};
    std::vector<float> zs     = {static_cast<float>(behind.z)};
    auto&              sc     = axes.scatter3d(xs, ys, zs);

    // Solid: the surface hides the point.
    auto pick = find_nearest_3d_in_axes(axes, cell.screen_x, cell.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.series, surf);

    // Wireframe: the cell is open, so the point is hovered.
    surf->wireframe(true);
    pick = find_nearest_3d_in_axes(axes, cell.screen_x, cell.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.series, &sc);
}

namespace
{

// One triangle in the z = 0.5 plane over [-1, 1]^3, seen from above.
MeshSeries& triangle_mesh_axes(Axes3D& axes)
{
    axes.xlim(-1.0, 1.0);
    axes.ylim(-1.0, 1.0);
    axes.zlim(-1.0, 1.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 600.0f, 600.0f});
    axes.camera().set_azimuth(20.0f).set_elevation(60.0f).set_distance(10.0f);
    std::vector<float> verts =
        {-0.8f, -0.8f, 0.5f, 0, 0, 1, 0.8f, -0.8f, 0.5f, 0, 0, 1, 0.0f, 0.8f, 0.5f, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    return axes.mesh(verts, idx);
}

}   // namespace

TEST(Axes3DPickTest, WireframeMeshPicksEdgesNotFaces)
{
    Axes3D axes;
    auto&  mesh = triangle_mesh_axes(axes);
    mesh.wireframe(true);

    // Inside the triangle, away from its edges: the face is open.
    const Projected3DPoint inside = project_axes3d_data_point(axes, {0.0f, -0.2f, 0.5f});
    ASSERT_TRUE(inside.visible);
    EXPECT_FALSE(pick_surface_3d_in_axes(axes, inside.screen_x, inside.screen_y).found);

    // On the bottom edge (y = -0.8), nearer its x = 0.8 end: the edge is
    // picked and snaps to that vertex.
    const Projected3DPoint edge = project_axes3d_data_point(axes, {0.5f, -0.8f, 0.5f});
    ASSERT_TRUE(edge.visible);
    const auto pick = pick_surface_3d_in_axes(axes, edge.screen_x, edge.screen_y + 1.0f);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.series, &mesh);
    EXPECT_EQ(pick.point_index, 1u);
    EXPECT_FLOAT_EQ(pick.data_x, 0.8f);
    EXPECT_FLOAT_EQ(pick.data_y, -0.8f);
    EXPECT_FLOAT_EQ(pick.data_z, 0.5f);
    EXPECT_LE(pick.distance_px, WIREFRAME_PICK_PX);
}

TEST(Axes3DPickTest, PointSeenThroughWireframeMeshWins)
{
    Axes3D axes;
    auto&  mesh = triangle_mesh_axes(axes);

    // A scatter point behind the middle of the triangle, on the cursor ray.
    const Projected3DPoint c = project_axes3d_data_point(axes, {0.0f, -0.2f, 0.5f});
    ASSERT_TRUE(c.visible);
    vec3 o, d;
    ASSERT_TRUE(axes3d_cursor_ray(axes, c.screen_x, c.screen_y, o, d));
    const vec3         behind = vec3{0.0, -0.2, 0.5} + vec3_normalize(d) * 0.8;
    std::vector<float> xs     = {static_cast<float>(behind.x)};
    std::vector<float> ys     = {static_cast<float>(behind.y)};
    std::vector<float> zs     = {static_cast<float>(behind.z)};
    auto&              sc     = axes.scatter3d(xs, ys, zs);

    // Solid: the face hides the point.
    auto pick = find_nearest_3d_in_axes(axes, c.screen_x, c.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.series, &mesh);

    // Wireframe: the face is open, so the point is hovered.
    mesh.wireframe(true);
    pick = find_nearest_3d_in_axes(axes, c.screen_x, c.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_EQ(pick.series, &sc);
}

TEST(Axes3DPickTest, PointInFrontOfSurfaceWins)
{
    Axes3D axes;
    surface_axes(axes);
    // A scatter point well above the surface at (0, 0): it is in front of the
    // surface hit under its own projection.
    std::vector<float> xs = {0.0f}, ys = {0.0f}, zs = {4.5f};
    axes.scatter3d(xs, ys, zs);
    const Projected3DPoint p = project_axes3d_data_point(axes, {0.0f, 0.0f, 4.5f});
    ASSERT_TRUE(p.visible);
    const auto pick = find_nearest_3d_in_axes(axes, p.screen_x, p.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_NE(dynamic_cast<const ScatterSeries3D*>(pick.series), nullptr);
    EXPECT_FLOAT_EQ(pick.data_z, 4.5f);
}

// The hover reads the samples of a 3D line, as a 2D one; far from them it says that
// its values are none.
TEST(Axes3DPickTest, LineSnapsToItsSamples)
{
    Axes3D axes;
    axes.xlim(0.0, 1.0);
    axes.ylim(0.0, 1.0);
    axes.zlim(0.0, 1.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    std::vector<float> t;
    for (int i = 0; i <= 200; ++i)
        t.push_back(static_cast<float>(i) / 200.0f);
    const std::vector<float> zero(t.size(), 0.5f);
    axes.line3d(t, zero, t);
    const auto at = [&](float f) { return project_axes3d_data_point(axes, {f, 0.5f, f}); };
    for (int i = 0; i <= 20; ++i)
    {
        const Projected3DPoint p    = at(0.4f + static_cast<float>(i) * 0.001f);
        const auto             pick = find_nearest_3d_in_axes(axes, p.screen_x, p.screen_y);
        ASSERT_TRUE(pick.found);
        EXPECT_FALSE(pick.interpolated);
        EXPECT_FLOAT_EQ(static_cast<float>(pick.data_z), t[pick.point_index]);
    }

    axes.clear_series();
    const std::vector<float> ends{0.0f, 1.0f}, half{0.5f, 0.5f};
    auto&                    line = axes.line3d(ends, half, ends);
    const Projected3DPoint   mid  = at(0.4f);
    auto                     pick = find_nearest_3d_in_axes(axes, mid.screen_x, mid.screen_y);
    ASSERT_TRUE(pick.found);
    EXPECT_TRUE(pick.interpolated);
    EXPECT_NEAR(pick.data_z, 0.4, 0.01);
    const Projected3DPoint end = at(1.0f);
    pick = find_nearest_3d_in_axes(axes, end.screen_x + 1.0f, end.screen_y + 2.0f);
    EXPECT_FALSE(pick.interpolated);
    EXPECT_EQ(pick.point_index, 1u);

    // Markers only: nothing is drawn between them.
    line.line_style(LineStyle::None).marker_style(MarkerStyle::Circle);
    pick = find_nearest_3d_in_axes(axes, mid.screen_x, mid.screen_y);
    EXPECT_FALSE(pick.interpolated);
    EXPECT_EQ(pick.point_index, 0u);
}

// A marker on a surface is drawn over it, so the hover reads the marker.
TEST(Axes3DPickTest, PointOnASurfaceWins)
{
    Axes3D axes;
    axes.xlim(-2.0, 2.0);
    axes.ylim(-2.0, 2.0);
    axes.zlim(-2.0, 2.0);
    axes.set_viewport(Rect{0.0f, 0.0f, 800.0f, 600.0f});
    const std::vector<float> grid{-1.7f, 0.1f, 1.9f};
    std::vector<float>       z;
    for (const float y : grid)
        for (const float x : grid)
            z.push_back(0.3f * x + 0.7f * y);
    axes.surface(grid, grid, z);
    std::vector<float> px, py, pz;
    for (int i = 0; i < 9; ++i)
    {
        px.push_back(-1.5f + 0.37f * static_cast<float>(i));
        py.push_back(1.7f - 0.4f * static_cast<float>(i % 7));
        pz.push_back(0.3f * px.back() + 0.7f * py.back() + 0.005f);   // a little behind it
    }
    const auto& points = axes.scatter3d(px, py, pz).size(6.0f);
    for (size_t i = 0; i < px.size(); ++i)
    {
        SCOPED_TRACE(i);
        const auto p    = project_axes3d_data_point(axes, {px[i], py[i], pz[i]});
        const auto pick = find_nearest_3d_in_axes(axes, p.screen_x, p.screen_y);
        ASSERT_TRUE(pick.found);
        EXPECT_EQ(pick.series, &points);
        EXPECT_EQ(pick.point_index, i);
    }
}

// QA S3-25: 3D readouts carry the digits the axis span resolves, not six
// significant digits (0.0512822 / -0.153846 on a -1..1 surface).
TEST(StatusCursorFormat, ThreeDDigitsFollowTheAxisSpan)
{
    EXPECT_EQ(ui::format_3d_value(0.0512822, 2.0), "0.051");
    EXPECT_EQ(ui::format_3d_value(-0.153846, 2.0), "-0.154");
    EXPECT_EQ(ui::format_3d_value(-0.83424, 2.0), "-0.834");
    EXPECT_EQ(ui::format_3d_value(123.456, 400.0), "123.5");
    EXPECT_EQ(ui::format_3d_value(0.0512822, 0.0), "0.051282");
    EXPECT_EQ(ui::format_status_cursor(true, true, 0.0512822, -0.153846, 0.0506543, 2.0, 2.0, 0.2),
              "X: 0.051  Y: -0.154  Z: 0.0507");
}

TEST(StatusCursorFormat, ShowsXYZOver3D)
{
    EXPECT_EQ(ui::format_status_cursor(true, false, 1.5, 2.0, 0.0), "X: 1.5000  Y: 2.0000");
    EXPECT_EQ(ui::format_status_cursor(false, false, 0.0, 0.0, 0.0), "X: —  Y: —");
    EXPECT_EQ(ui::format_status_cursor(true, true, 1.5, -2.0, 0.25), "X: 1.5  Y: -2  Z: 0.25");
    EXPECT_EQ(ui::format_status_cursor(false, true, 0.0, 0.0, 0.0), "X: —  Y: —  Z: —");
}

// ─── Real DataInteraction picking on log axes ───────────────────────────────

// ─── QA S3-11: where the data went when the view holds none ─────────────────

TEST(OffViewHint, PointsTowardDataAboveOrBelowTheView)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x(200), y(200);
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = 20.0f + std::sin(static_cast<float>(i) * 0.05f);
    }
    ax.line(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    ax.xlim(0.0, 199.0);
    ax.ylim(18.0, 22.0);
    EXPECT_FALSE(offview::find(ax).show());   // data in view: no hint

    ax.ylim(30.0, 40.0);   // the data is below
    offview::Result below = offview::find(ax);
    ASSERT_TRUE(below.show());
    ASSERT_EQ(below.targets.size(), 1u);
    EXPECT_LT(below.targets[0].fy, 0.0);
    EXPECT_GE(below.targets[0].fx, 0.0);
    EXPECT_LE(below.targets[0].fx, 1.0);

    ax.ylim(0.0, 10.0);   // the data is above
    offview::Result above = offview::find(ax);
    ASSERT_TRUE(above.show());
    EXPECT_GT(above.targets[0].fy, 1.0);

    ax.xlim(500.0, 600.0);   // right of all samples: point left
    ax.ylim(18.0, 22.0);
    offview::Result left = offview::find(ax);
    ASSERT_TRUE(left.show());
    EXPECT_LT(left.targets[0].fx, 0.0);
}

TEST(OffViewHint, ALineCrossingTheViewCountsAsInView)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 10.0f};
    std::vector<float> y  = {0.0f, 10.0f};
    auto&              ln = ax.line(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    ax.xlim(4.0, 6.0);
    ax.ylim(4.0, 6.0);
    // No sample in the view, but the line between them is drawn across it.
    EXPECT_FALSE(offview::find(ax).show());

    // Two samples above and below a narrow Y band: the line crosses it.
    ax.xlim(-1.0, 11.0);
    ax.ylim(4.9, 5.1);
    EXPECT_FALSE(offview::find(ax).show());

    // Not drawn: nothing to point at.
    ln.visible(false);
    EXPECT_FALSE(offview::find(ax).show());
}

TEST(OffViewHint, ScatterAndUnsortedXUseThePointsOnly)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 10.0f, 3.0f};
    std::vector<float> y  = {0.0f, 10.0f, 1.0f};
    ax.scatter(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    ax.xlim(4.0, 6.0);
    ax.ylim(4.0, 6.0);
    offview::Result r = offview::find(ax);
    ASSERT_TRUE(r.show());   // markers only: nothing between the points
    ASSERT_EQ(r.targets.size(), 1u);
    // The nearest point is (3, 1): left of and below the view.
    EXPECT_LT(r.targets[0].fx, 0.0);
    EXPECT_LT(r.targets[0].fy, 0.0);
}

// 2M samples: the search runs once per view (not per frame), a deep zoom
// looks at a handful of samples, and the worst case (every sample in the
// visible X range is off-screen in Y) stays a few milliseconds.
TEST(OffViewHint, TwoMillionSamplesCostOneSearchPerView)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    const size_t       n  = 2'000'000;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = static_cast<float>(i) * 1e-3f;
        y[i] = 20.0f + 3.0f * std::sin(static_cast<float>(i) * 1e-5f);
    }
    ax.line(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    offview::OffViewTracker tracker;
    ax.xlim(1000.0, 1000.05);   // deep zoom, then into empty Y
    ax.ylim(100.0, 101.0);
    ASSERT_TRUE(tracker.get(ax).show());
    EXPECT_LT(tracker.last_samples_examined(), 200u);
    for (int frame = 0; frame < 100; ++frame)
        (void)tracker.get(ax);
    EXPECT_EQ(tracker.recomputes(), 1u);   // unchanged view: cached

    // Worst case: all of X visible, the band empty.
    ax.xlim(0.0, 2000.0);
    ax.ylim(100.0, 101.0);
    const auto t0 = std::chrono::steady_clock::now();
    ASSERT_TRUE(tracker.get(ax).show());
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_EQ(tracker.recomputes(), 2u);
    std::printf("off-view search over 2M samples (worst case): %.2f ms\n", ms);
    EXPECT_LT(ms, 500.0);   // generous: sanitizer / debug builds

    // Data in view: the scan stops at the first visible sample.
    ax.ylim(15.0, 25.0);
    EXPECT_FALSE(tracker.get(ax).show());
    EXPECT_LT(tracker.last_samples_examined(), 10u);
}

TEST(OffViewHint, DestroyedAxesAreNotConfusedWithANewOne)
{
    offview::OffViewTracker tracker;
    {
        Figure             fig({.width = 900, .height = 600});
        auto&              ax = fig.subplot(1, 1, 1);
        std::vector<float> x  = {0.0f, 1.0f, 2.0f};
        std::vector<float> y  = {100.0f, 101.0f, 102.0f};
        ax.line(x, y);
        ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
        ax.ylim(0.0, 10.0);
        ASSERT_TRUE(tracker.get(ax).show());
        EXPECT_EQ(tracker.recomputes(), 1u);
    }   // The axes are destroyed here; a new one may take the same address.

    Figure             fig2({.width = 900, .height = 600});
    auto&              ax2 = fig2.subplot(1, 1, 1);
    std::vector<float> x2  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y2  = {-100.0f, -99.0f, -98.0f};
    ax2.line(x2, y2);
    ax2.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    ax2.ylim(0.0, 10.0);
    EXPECT_TRUE(tracker.get(ax2).show());
    EXPECT_EQ(tracker.recomputes(), 2u);
}

#ifdef SPECTRA_TEST_HOVER
namespace
{

// Hover (sx, sy) over a 900x600 viewport at the origin; return the pick.
spectra::NearestPointResult hover_pick(Figure& fig, double sx, double sy)
{
    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = sx;
    cur.screen_y = sy;
    di.update(cur, fig);
    ImGui::DestroyContext();
    return di.nearest_point();
}

}   // namespace

TEST(DataInteractionHover, ADataTipTellsMillisecondsApartAfterADay)
{
    constexpr double T0 = 1'700'000'000.0;
    constexpr double T1 = T0 + 86'400.0;
    for (const int kind : {0, 1, 2})
    {
        SCOPED_TRACE(kind);
        Figure  fig({.width = 900, .height = 600});
        auto&   ax = fig.subplot(1, 1, 1);
        Series& s  = kind == 0   ? static_cast<Series&>(ax.chunked_line())
                     : kind == 1 ? static_cast<Series&>(ax.line())
                                 : static_cast<Series&>(ax.scatter());
        s.append(T0, 5.0);
        for (int i = 0; i < 100; ++i)
            s.append(T1 + i * 1e-3, 5.0);
        ax.xlim(T1, T1 + 0.009);   // 100 pixels per sample
        ax.ylim(0.0, 10.0);
        ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
        for (int i = 1; i < 9; ++i)
        {
            const auto hit = hover_pick(fig, i * 100.0 + 2.0, 300.0);
            ASSERT_TRUE(hit.found);
            EXPECT_EQ(hit.point_index, static_cast<size_t>(i) + 1);
            EXPECT_NEAR(hit.data_x, T1 + i * 1e-3, 1e-6);
        }
    }
}

TEST(DataInteractionHover, NothingIsPickedWhileTheHoverIsSuppressed)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y  = {5.0f, 5.0f, 5.0f};
    ax.line(x, y);
    ax.xlim(0.0, 2.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;

    di.update(cur, fig);
    EXPECT_TRUE(di.nearest_point().found);

    // A panel over the axes has the pointer.
    di.set_hover_suppressed(true);
    di.update(cur, fig);
    EXPECT_FALSE(di.nearest_point().found);
    EXPECT_EQ(di.active_axes(), nullptr);
    EXPECT_FALSE(di.last_cursor().valid);

    di.set_hover_suppressed(false);
    di.update(cur, fig);
    EXPECT_TRUE(di.nearest_point().found);
    ImGui::DestroyContext();
}

// A series destroyed without notify_series_removed: the next update and pick
// resolve it away instead of dangling.
TEST(DataInteractionHover, SeriesDestroyedWithoutNotificationIsNotReported)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y  = {5.0f, 5.0f, 5.0f};
    ax.line(x, y);
    ax.xlim(0.0, 2.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;
    di.update(cur, fig);
    ASSERT_TRUE(di.nearest_point().found);
    ASSERT_NE(di.nearest_point().series.get(), nullptr);

    ax.series_mut().clear();   // destroyed silently: no notify_series_removed
    di.update(cur, fig);       // must not crash
    const auto np = di.nearest_point();
    EXPECT_FALSE(np.found);
    EXPECT_EQ(np.series.get(), nullptr);
    ImGui::DestroyContext();
}

// The axes that were active are destroyed without forget_axes: a mouse event
// and the next update must not touch the dead axes.
TEST(DataInteractionHover, AxesDestroyedWithoutForgetDoNotCrash)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y  = {5.0f, 7.0f, 5.0f};
    ax.line(x, y);
    ax.xlim(0.0, 2.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;
    di.update(cur, fig);
    ASSERT_TRUE(di.nearest_point().found);
    ASSERT_NE(di.active_axes(), nullptr);

    fig.axes_mut()[0].reset();            // destroyed silently: no forget_axes
    di.on_mouse_click(0, 450.0, 300.0);   // stale nearest_: must not deref it
    di.update(cur, fig);                  // next frame: no crash
    EXPECT_EQ(di.active_axes(), nullptr);
    ImGui::DestroyContext();
}

// A marker pinned on a series removed without notify_series_removed: the next
// update drops it instead of drawing / hit-testing a dead target.
TEST(DataInteractionHover, MarkerOnSeriesRemovedSilentlyIsDropped)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y  = {5.0f, 7.0f, 5.0f};
    Series&            s  = ax.line(x, y);
    ax.xlim(0.0, 2.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    di.add_marker(1.0, 7.0, &s, 1, &ax);
    ASSERT_EQ(di.markers().size(), 1u);

    ax.series_mut().clear();   // destroyed silently: no notify_series_removed
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;
    di.update(cur, fig);   // must not crash
    EXPECT_EQ(di.markers().size(), 0u);
    ImGui::DestroyContext();
}

// An annotation on an axes destroyed without forget_axes: the next update
// drops it instead of drawing / hit-testing the dead axes.
TEST(DataInteractionHover, AnnotationOnAxesDestroyedSilentlyIsDropped)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y  = {5.0f, 7.0f, 5.0f};
    ax.line(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ui::ThemeManager theme;
    ui::ThemeManager::set_current(&theme);   // AnnotationManager::add reads the accent
    di.annotations().add(1.0, 5.0, &ax);
    ASSERT_EQ(di.annotations().count(), 1u);

    fig.axes_mut()[0].reset();   // destroyed silently: no forget_axes
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;
    di.update(cur, fig);   // must not crash
    EXPECT_EQ(di.annotations().count(), 0u);
    ui::ThemeManager::set_current(nullptr);
    ImGui::DestroyContext();
}

// QA S3-18: with the crosshair on, it sits on the sample the tooltip reads,
// so the crosshair labels and the tooltip show the same X and Y.
TEST(DataInteractionHover, CrosshairSnapsToTheSampleTheTooltipReads)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f};
    std::vector<float> y  = {5.0f, 7.0f, 5.0f};
    ax.line(x, y).line_style(LineStyle::None);
    ax.xlim(0.0, 2.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    DataInteraction di;
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    di.set_crosshair(true);
    di.set_compare_suppressed(true);   // Measure: crosshair + single tooltip
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 455.0;   // sample 1 is at (450, 180)
    cur.screen_y = 183.0;
    cur.data_x   = 455.0 / 450.0;
    cur.data_y   = 10.0 - 183.0 / 60.0;
    di.update(cur, fig);
    ASSERT_TRUE(di.nearest_point().found);

    CursorReadout c = di.crosshair_cursor();
    EXPECT_TRUE(c.snapped);
    EXPECT_DOUBLE_EQ(c.data_x, 1.0);
    EXPECT_DOUBLE_EQ(c.data_y, 7.0);
    EXPECT_NEAR(c.screen_x, 450.0, 1e-3);
    EXPECT_NEAR(c.screen_y, 180.0, 1e-3);

    // Compare-at-X shown instead reads at the pointer: the crosshair stays
    // there too.
    di.set_compare_suppressed(false);
    c = di.crosshair_cursor();
    EXPECT_FALSE(c.snapped);
    EXPECT_DOUBLE_EQ(c.screen_x, 455.0);
    // Compare turned off (Shift+C): the single tooltip, so the snap again.
    di.set_compare_enabled(false);
    EXPECT_TRUE(di.crosshair_cursor().snapped);

    // Far from any sample: the pointer.
    cur.screen_x = 300.0;
    cur.screen_y = 500.0;
    di.update(cur, fig);
    EXPECT_FALSE(di.crosshair_cursor().snapped);
    EXPECT_DOUBLE_EQ(di.crosshair_cursor().screen_x, 300.0);
    ImGui::DestroyContext();
}

// QA S3-22: over a NaN or inf sample of a line (a gap) the tooltip says what
// the value is instead of vanishing.
TEST(DataInteractionHover, GapReadsNaNOrInf)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax  = fig.subplot(1, 1, 1);
    const float        inf = std::numeric_limits<float>::infinity();
    const float        nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<float> x   = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    std::vector<float> y   = {1.0f, 2.0f, inf, 2.0f, nan, 1.0f, -inf};
    ax.line(x, y);
    ax.xlim(0.0, 6.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    // x = 2 is at 300 px, x = 4 at 600 px; the curve is near the bottom.
    auto rows_at = [&](double sx)
    {
        const spectra::NearestPointResult n = hover_pick(fig, sx, 100.0);
        EXPECT_TRUE(n.found);
        EXPECT_EQ(n.kind, HoverHitKind::Gap);
        return tooltip_rows(n);
    };
    auto y_of = [](const std::vector<TooltipRow>& rows)
    {
        for (const auto& r : rows)
            if (r.label == "Y")
                return r.value;
        return std::string("<none>");
    };
    EXPECT_EQ(y_of(rows_at(302.0)), "+inf");
    EXPECT_EQ(y_of(rows_at(598.0)), "NaN (gap)");
    EXPECT_EQ(y_of(rows_at(897.0)), "-inf");

    // On the curve itself the sample still wins.
    const spectra::NearestPointResult on = hover_pick(fig, 151.0, 481.0);
    ASSERT_TRUE(on.found);
    EXPECT_EQ(on.kind, HoverHitKind::Vertex);
}

// Over a strip of states: which one, from when to when, in its colour.
TEST(DataInteractionHover, AStripTellsItsState)
{
    Figure fig({.width = 900, .height = 600});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0, 6}, std::vector<float>{9, 9});
    StateSeries& s = ax.states(std::vector<double>{0, 1, 4, 5, 6},
                               std::vector<std::string>{"OK", "FAULT", "", "OK", "OK"});
    s.x_offset(1000.0);
    ax.series()[0]->x_offset(1000.0);
    ax.xlim(1000.0, 1006.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    const auto strips = state_strips(ax);
    ASSERT_EQ(strips.size(), 1u);
    const double y = strips[0].row.y + strips[0].row.h * 0.5;

    const spectra::NearestPointResult n = hover_pick(fig, 300.0, y);
    ASSERT_TRUE(n.found);
    EXPECT_EQ(n.kind, HoverHitKind::State);
    EXPECT_EQ(n.series.get(), &s);
    std::vector<std::string> text;
    for (const auto& r : tooltip_rows(n))
        text.push_back(r.label + "=" + r.value);
    EXPECT_NE(std::find(text.begin(), text.end(), "State=FAULT"), text.end());
    EXPECT_NE(std::find(text.begin(), text.end(), "Lasts=3"), text.end())
        << (text.empty() ? "" : text.back());
    // In the gap there is nothing.
    const auto gap = hover_pick(fig, 675.0, y);
    EXPECT_NE(gap.series.get(), &s) << static_cast<int>(gap.kind);

    // A click on the strip pins no data tip: it has no y value.  One on the line does.
    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    DataInteraction di;
    int             deselected = 0;
    di.set_on_series_deselected([&deselected] { ++deselected; });
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 300.0;
    cur.screen_y = y;
    di.update(cur, fig);
    ASSERT_EQ(di.nearest_point().kind, HoverHitKind::State);
    di.on_mouse_click_datatip_only(0, cur.screen_x, cur.screen_y);
    EXPECT_TRUE(di.markers().empty());
    EXPECT_EQ(deselected, 0) << "a click on the strip is not one on the empty plot";
    cur.screen_y = 300.0;
    di.update(cur, fig);
    di.on_mouse_click_datatip_only(0, cur.screen_x, cur.screen_y);
    EXPECT_TRUE(di.markers().empty());
    EXPECT_EQ(deselected, 1);
    cur.screen_x = 0.0;
    cur.screen_y = ax.viewport().h * 0.1;
    di.update(cur, fig);
    ASSERT_TRUE(di.nearest_point().found);
    di.on_mouse_click_datatip_only(0, cur.screen_x, cur.screen_y);
    EXPECT_EQ(di.markers().size(), 1u);
    ImGui::DestroyContext();
}

// The tooltip reads only what is drawn: with the view at Y 20..22.25 a sample
// at 19.98 (5.3 px under the plot) is not picked, even with the pointer 2 px
// above the bottom edge, inside the 8 px snap radius.  Found in the QA round 2.
TEST(DataInteractionHover, SamplesOutsideTheViewAreNotRead)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> y  = {19.98f, 19.98f, 19.98f, 19.98f, 21.0f};
    ax.line(x, y);
    ax.xlim(0.0, 4.0);
    ax.ylim(20.0, 22.25);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    // Pointer at x = 1 (225 px), 2 px above the bottom edge: the sample is
    // 7.3 px away, but under the plot.
    const spectra::NearestPointResult under = hover_pick(fig, 225.0, 598.0);
    if (under.found && under.distance_px <= 8.0f)
    {
        EXPECT_GE(under.data_y, 20.0) << "read a sample under the plot";
    }

    // The part of the line that is inside the view still reads: the sample
    // (4, 21) at (900, 333.3).
    const spectra::NearestPointResult on = hover_pick(fig, 897.0, 335.0);
    ASSERT_TRUE(on.found);
    EXPECT_LE(on.distance_px, 8.0f);
    EXPECT_NEAR(on.data_y, 21.0, 1e-4);
}

TEST(DataInteractionLog, PicksPointInLogAxisSpace)
{
    // Limits [1, 1000] on a log10 x axis: x = 10 is drawn one third across.
    // A linear mapping would put it at ~0.9% and pick x = 1 instead.
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {1.0f, 10.0f, 100.0f, 1000.0f};
    std::vector<float> y  = {5.0f, 5.0f, 5.0f, 5.0f};
    ax.line(x, y);
    ax.xscale(ScaleType::Log10);
    ax.xlim(1.0, 1000.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    const auto np = hover_pick(fig, 300.0, 300.0);
    ASSERT_TRUE(np.found);
    EXPECT_EQ(np.point_index, 1u);
    EXPECT_NEAR(np.screen_x, 300.0f, 0.5f);
    EXPECT_LT(np.distance_px, 1.0f);
}

TEST(DataInteractionLog, SortedQueryUsesLogBoundsAndSkipsNonPositive)
{
    // > 64 sorted points takes the binary-searched snap window; it must be
    // computed in log space too.  Non-positive values are not drawn on a log
    // axis and must never be picked.
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x, y;
    x.push_back(-5.0f);
    y.push_back(1.0f);
    x.push_back(0.0f);
    y.push_back(1.0f);
    for (int i = 0; i <= 300; ++i)   // 1 .. 1000, log-spaced
    {
        x.push_back(static_cast<float>(std::pow(10.0, i / 100.0)));
        y.push_back(1.0f);
    }
    ax.line(x, y);
    ax.xscale(ScaleType::Log10);
    ax.yscale(ScaleType::Log10);
    ax.xlim(1.0, 1000.0);
    ax.ylim(0.1, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    // x = 100 is two thirds across; y = 1 is half way up on [0.1, 10].
    const auto np = hover_pick(fig, 600.0, 300.0);
    ASSERT_TRUE(np.found);
    EXPECT_EQ(np.point_index, 2u + 200u);
    EXPECT_NEAR(np.data_x, 100.0, 1e-3);
    EXPECT_LT(np.distance_px, 1.0f);

    // At the far left the nearest drawn point is x = 1, not 0 or -5.
    const auto left = hover_pick(fig, 0.0, 300.0);
    ASSERT_TRUE(left.found);
    EXPECT_EQ(left.point_index, 2u);
}

TEST(DataInteractionSqrt, PicksPointInSqrtAxisSpace)
{
    // Limits [0, 100] on a sqrt x axis: x = 25 is drawn half way across,
    // x = 49 at 70%.  A linear mapping would pick x = 49 at the midpoint.
    // The sorted path (> 64 points) builds its snap window in sqrt space too.
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x, y;
    for (int i = 0; i <= 100; ++i)
    {
        x.push_back(static_cast<float>(i));
        y.push_back(5.0f);
    }
    ax.line(x, y);
    ax.xscale(ScaleType::Sqrt);
    ax.xlim(0.0, 100.0);
    ax.ylim(0.0, 10.0);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});

    const auto np = hover_pick(fig, 450.0, 300.0);
    ASSERT_TRUE(np.found);
    EXPECT_EQ(np.point_index, 25u);
    EXPECT_NEAR(np.screen_x, 450.0f, 0.5f);
    EXPECT_LT(np.distance_px, 1.0f);

    const auto right = hover_pick(fig, 630.0, 300.0);
    ASSERT_TRUE(right.found);
    EXPECT_EQ(right.point_index, 49u);
}
// Redo of "Pin data tip" after its series was deleted put back a marker on
// freed memory, and the next frame's refresh_from_series() aborted the app
// (spectra-px4: pin a tip, Close All, undo the pin, redo it).
TEST(DataInteractionUndo, RedoOfAPinDoesNotBringBackATipOfADeletedSeries)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1.0f, 4.0f, 9.0f};
    auto&              s  = ax.line(x, y);

    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    DataInteraction di;
    UndoManager     undo;
    di.set_undo_manager(&undo);
    CursorReadout cur;
    di.update(cur, fig);

    ASSERT_TRUE(di.add_tip_near_x(ax, &s, 2.0));
    ASSERT_EQ(di.markers().size(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(di.markers().empty());

    // The series is deleted outside the undo history.
    ax.clear_series();
    di.drop_dead_targets();
    ASSERT_TRUE(undo.redo());
    EXPECT_TRUE(di.markers().empty()) << "the tip came back on a deleted series";

    // A live series still gets its tip back.
    auto& t = ax.line(x, y);
    di.update(cur, fig);
    ASSERT_TRUE(di.add_tip_near_x(ax, &t, 1.0));
    ASSERT_TRUE(undo.undo());
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_EQ(di.markers()[0].series.get(), &t);
    ImGui::DestroyContext();
}

// "Add Data Tip at View Center" (D) looked only at the left axis: a series on
// the right Y axis (twinx) never got a tip, even when it was the selected one.
TEST(DataInteractionTips, AddTipNearXUsesRightAxisSeriesInTheirUnits)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1000.0f, 2000.0f, 3000.0f};
    std::vector<float> yt = {20.0f, 21.0f, 22.0f, 23.0f};
    ax.line(x, y);
    Axes& tw   = ax.twinx();
    auto& temp = tw.line(x, yt);
    ax.xlim(0.0, 3.0);
    ax.ylim(0.0, 3000.0);
    tw.ylim(20.0, 23.0);

    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    DataInteraction di;
    CursorReadout   cur;
    di.update(cur, fig);

    // The selected series is on the right axis: the tip goes there.
    ASSERT_TRUE(di.add_tip_near_x(ax, &temp, 2.0));
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_EQ(di.markers()[0].series.get(), &temp);
    EXPECT_EQ(di.markers()[0].axes.get(), &tw);
    EXPECT_DOUBLE_EQ(di.markers()[0].data_y, 22.0);

    // Zooming about it uses its height in the left axis' units.
    double cx = 0.0, cy = 0.0;
    ASSERT_TRUE(di.selected_tip_position(ax, cx, cy));
    EXPECT_DOUBLE_EQ(cx, 2.0);
    EXPECT_NEAR(cy, 2000.0, 1e-9);

    // With nothing usable on the left, the right axis' first series is used.
    di.clear_markers();
    ax.clear_series();
    ASSERT_TRUE(di.add_tip_near_x(ax, nullptr, 1.0));
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_EQ(di.markers()[0].series.get(), &temp);
    ImGui::DestroyContext();
}

// Pinning a tip pushes a step owned by &UI_STATE_OWNER: window state, not
// document state, so a window process's push hook keeps its callbacks.
TEST(DataInteractionUndo, TipStepsAreUiState)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1.0f, 4.0f, 9.0f};
    auto&              s  = ax.line(x, y);

    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    DataInteraction di;
    UndoManager     undo;
    di.set_undo_manager(&undo);
    std::vector<const void*> owners;
    undo.set_push_hook([&](UndoAction& a) { owners.push_back(a.owner); });
    CursorReadout cur;
    di.update(cur, fig);

    ASSERT_TRUE(di.add_tip_near_x(ax, &s, 2.0));
    ASSERT_EQ(owners.size(), 1u);
    EXPECT_EQ(owners[0], static_cast<const void*>(&UI_STATE_OWNER));
    ImGui::DestroyContext();
}

// Undo/redo of a tip step after the DataInteraction is destroyed does nothing
// and still reports success: the step's alive token has expired.
TEST(DataInteractionUndo, TipUndoAfterTheOverlayIsGoneDoesNothing)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1.0f, 4.0f, 9.0f};
    auto&              s  = ax.line(x, y);

    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    auto        di           = std::make_unique<DataInteraction>();
    UndoManager undo;
    di->set_undo_manager(&undo);
    CursorReadout cur;
    di->update(cur, fig);

    ASSERT_TRUE(di->add_tip_near_x(ax, &s, 2.0));
    di.reset();   // overlay gone: the step's alive token expires
    EXPECT_TRUE(undo.undo());
    EXPECT_TRUE(undo.redo());
    ImGui::DestroyContext();
}

// "Step data tip" undo finds the tip by its series id: after tip A (index 0)
// is removed outside the history, B sits at index 0 and undo still moves it
// back to its old point.
TEST(DataInteractionUndo, StepUndoFindsTheTipByItsSeriesNotItsIndex)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> y  = {0.0f, 10.0f, 20.0f, 30.0f, 40.0f, 50.0f};
    auto&              s1 = ax.line(x, y);
    auto&              s2 = ax.line(x, y);

    ImGui::CreateContext();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    DataInteraction di;
    UndoManager     undo;
    di.set_undo_manager(&undo);
    CursorReadout cur;
    di.update(cur, fig);

    di.add_marker(1.0, 10.0, &s1, 0, &ax);   // tip A, index 0
    di.add_marker(1.0, 10.0, &s2, 1, &ax);   // tip B, index 1
    DataMarker b = di.markers()[1];
    b.selected   = true;
    di.remove_marker(1);
    di.insert_marker(1, b);   // only B is selected

    ASSERT_TRUE(di.step_selected_markers(1));
    ASSERT_EQ(di.markers().size(), 2u);
    ASSERT_EQ(di.markers()[1].point_index, 2u);   // B stepped 1 -> 2

    di.remove_marker(0);   // A removed outside the history; B is now index 0
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_EQ(di.markers()[0].series.get(), &s2);
    EXPECT_EQ(di.markers()[0].point_index, 1u);   // found by series id, not index
    ImGui::DestroyContext();
}

// Adding an annotation pushes a UI-state step: undo removes it, redo puts it
// back on the same axes (by node id) at the same data position.
TEST(DataInteractionUndo, AnnotationAddUndoesAndRedoes)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1.0f, 4.0f, 9.0f};
    ax.line(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    ax.xlim(0.0, 3.0);
    ax.ylim(0.0, 10.0);

    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(900.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            fw = 0, fh = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &fw, &fh);
    ImGui::NewFrame();   // hit_test reads ImGui::GetFont(): it needs an open frame
    ui::ThemeManager theme;
    ui::ThemeManager::set_current(&theme);   // AnnotationManager::add reads the accent
    DataInteraction di;
    UndoManager     undo;
    di.set_undo_manager(&undo);
    std::vector<const void*> owners;
    undo.set_push_hook([&](UndoAction& a) { owners.push_back(a.owner); });
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;
    di.update(cur, fig);

    ASSERT_TRUE(di.on_mouse_click_annotate(0, 450.0, 300.0));
    ASSERT_EQ(di.annotations().count(), 1u);
    EXPECT_FALSE(undo.can_undo());   // nothing to keep before it has a text
    di.annotations().commit_edit("note");
    const Annotation a0 = di.annotations().annotations()[0];
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(di.annotations().count(), 0u);
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(di.annotations().count(), 1u);
    const Annotation& a1 = di.annotations().annotations()[0];
    EXPECT_DOUBLE_EQ(a1.data_x, a0.data_x);
    EXPECT_DOUBLE_EQ(a1.data_y, a0.data_y);
    EXPECT_EQ(a1.axes, a0.axes);
    EXPECT_EQ(a1.text, "note");
    EXPECT_FALSE(a1.editing);
    ASSERT_EQ(owners.size(), 1u);
    EXPECT_EQ(owners[0], static_cast<const void*>(&UI_STATE_OWNER));

    // Another text, then a drag: a step each.
    di.annotations().begin_edit(0);
    di.annotations().commit_edit("other");
    di.begin_annotation_drag(450.0, 300.0);
    ASSERT_TRUE(di.is_annotation_dragging());
    di.update_annotation_drag(500.0, 340.0);
    di.end_annotation_drag();
    const float moved = di.annotations().annotations()[0].offset_x;
    EXPECT_FLOAT_EQ(moved, a0.offset_x + 50.0f);
    ASSERT_TRUE(undo.undo());
    EXPECT_FLOAT_EQ(di.annotations().annotations()[0].offset_x, a0.offset_x);
    EXPECT_EQ(di.annotations().annotations()[0].text, "other");
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(di.annotations().count(), 1u);
    EXPECT_EQ(di.annotations().annotations()[0].text, "note");
    ASSERT_TRUE(undo.redo());
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(di.annotations().count(), 1u);
    EXPECT_FLOAT_EQ(di.annotations().annotations()[0].offset_x, moved);
    ui::ThemeManager::set_current(nullptr);
    ImGui::EndFrame();
    ImGui::DestroyContext();
}

// Redoing "Add annotation" after its axes is gone does nothing: the step holds
// the axes' node id and finds nothing in the current figure.
TEST(DataInteractionUndo, AnnotationRedoAfterItsAxesIsGoneDoesNothing)
{
    Figure             fig({.width = 900, .height = 600});
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y  = {0.0f, 1.0f, 4.0f, 9.0f};
    ax.line(x, y);
    ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
    ax.xlim(0.0, 3.0);
    ax.ylim(0.0, 10.0);

    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(900.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            fw = 0, fh = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &fw, &fh);
    ImGui::NewFrame();   // hit_test reads ImGui::GetFont(): it needs an open frame
    ui::ThemeManager theme;
    ui::ThemeManager::set_current(&theme);   // AnnotationManager::add reads the accent
    DataInteraction di;
    UndoManager     undo;
    di.set_undo_manager(&undo);
    CursorReadout cur;
    cur.valid    = true;
    cur.screen_x = 450.0;
    cur.screen_y = 300.0;
    di.update(cur, fig);

    ASSERT_TRUE(di.on_mouse_click_annotate(0, 450.0, 300.0));
    ASSERT_EQ(di.annotations().count(), 1u);
    di.annotations().commit_edit("note");
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(di.annotations().count(), 0u);

    fig.axes_mut().clear();   // axes gone; all_axes_ must stay consistent
    fig.all_axes_mut().clear();
    di.update(cur, fig);
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(di.annotations().count(), 0u);
    ui::ThemeManager::set_current(nullptr);
    ImGui::EndFrame();
    ImGui::DestroyContext();
}

// An unrelated axes dies while an annotation is dragged: pruning keeps the
// drag on the same annotation (its index moves down); a drag whose own
// annotation goes ends.
TEST(DataInteractionAnnotations, PruneKeepsTheDraggedAnnotation)
{
    auto              gone = std::make_unique<Axes>();
    Axes              kept;
    AnnotationManager mgr;
    for (const Axes* on : std::initializer_list<const Axes*>{gone.get(), &kept, &kept})
    {
        Annotation a;
        a.axes     = on;
        a.offset_x = 0.0f;
        mgr.annotations_mut().push_back(a);
    }
    mgr.annotations_mut()[2].text = "dragged";
    mgr.begin_drag(2, 100.0f, 100.0f);

    gone.reset();
    mgr.prune();
    ASSERT_EQ(mgr.count(), 2u);
    ASSERT_TRUE(mgr.is_dragging());
    mgr.update_drag(110.0f, 100.0f);
    EXPECT_EQ(mgr.annotations()[1].text, "dragged");
    EXPECT_FLOAT_EQ(mgr.annotations()[1].offset_x, 10.0f);
    EXPECT_FLOAT_EQ(mgr.annotations()[0].offset_x, 0.0f);

    mgr.remove_for_axes(&kept);
    EXPECT_EQ(mgr.count(), 0u);
    EXPECT_FALSE(mgr.is_dragging());
}

namespace
{
// Two one-subplot figures (their axes share a node ID) and an open ImGui
// frame, for undo steps run after a tab switch.
struct TwoFigures
{
    struct Context
    {
        Context() { ImGui::CreateContext(); }
    } context;   // first: made before the DataInteraction
    Figure             a{{.width = 900, .height = 600}};
    Figure             b{{.width = 900, .height = 600}};
    std::vector<float> x = {0.0f, 1.0f, 2.0f, 3.0f};
    std::vector<float> y = {0.0f, 1.0f, 4.0f, 9.0f};
    Axes&              ax_a;
    Axes&              ax_b;
    Series&            s_a;
    ui::ThemeManager   theme;
    DataInteraction    di;
    UndoManager        undo;
    CursorReadout      cur;

    TwoFigures() : ax_a(a.subplot(1, 1, 1)), ax_b(b.subplot(1, 1, 1)), s_a(ax_a.line(x, y))
    {
        ax_b.line(x, y);
        for (Axes* ax : {&ax_a, &ax_b})
        {
            ax->set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
            ax->xlim(0.0, 3.0);
            ax->ylim(0.0, 10.0);
        }
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(900.0f, 600.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            fw = 0, fh = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &fw, &fh);
        ImGui::NewFrame();   // hit_test reads ImGui::GetFont()
        ui::ThemeManager::set_current(&theme);
        di.set_undo_manager(&undo);
        cur.valid    = true;
        cur.screen_x = 450.0;
        cur.screen_y = 300.0;
        doc::capture_document(a);   // node IDs: each figure counts from the same start
        doc::capture_document(b);
    }
    ~TwoFigures()
    {
        ui::ThemeManager::set_current(nullptr);
        ImGui::EndFrame();
        ImGui::DestroyContext();
    }
    // The app's lookup: figure IDs 1 (a) and 2 (b).
    void install_lookup()
    {
        FigureLookup lookup;
        lookup.id_of = [this](const Figure* f) -> FigureId {
            return f == &a ? 1 : f == &b ? 2 : 0;
        };
        lookup.resolve = [this](FigureId id) -> Figure* {
            return id == 1 ? &a : id == 2 ? &b : nullptr;
        };
        di.set_figure_lookup(std::move(lookup));
    }
};
}   // namespace

// Annotation steps act on the figure they were made on: after a switch to a
// figure whose axes has the same node ID, undo and redo still reach the first.
TEST(DataInteractionUndo, AnnotationUndoAfterATabSwitchReachesItsFigure)
{
    TwoFigures t;
    ASSERT_EQ(t.ax_a.node_id(), t.ax_b.node_id());
    t.install_lookup();
    t.di.update(t.cur, t.a);
    ASSERT_TRUE(t.di.on_mouse_click_annotate(0, 450.0, 300.0));   // add
    t.di.annotations().commit_edit("note");
    ASSERT_TRUE(t.di.on_mouse_click_annotate(1, 450.0, 300.0));   // remove
    ASSERT_EQ(t.di.annotations().count(), 0u);

    t.di.update(t.cur, t.b);
    ASSERT_TRUE(t.undo.undo());   // the remove
    ASSERT_EQ(t.di.annotations().count(), 1u);
    EXPECT_EQ(t.di.annotations().annotations()[0].axes.get(), &t.ax_a);
    ASSERT_TRUE(t.undo.undo());   // the add
    EXPECT_EQ(t.di.annotations().count(), 0u);
    ASSERT_TRUE(t.undo.redo());
    ASSERT_EQ(t.di.annotations().count(), 1u);
    EXPECT_EQ(t.di.annotations().annotations()[0].axes.get(), &t.ax_a);
}

// A note being typed is kept when something else takes over; only Esc drops it.
TEST(DataInteractionAnnotations, TheTextOfAnOpenNoteIsKept)
{
    TwoFigures   t;
    InputHandler input;
    t.di.set_theme_manager(&t.theme);
    t.install_lookup();
    input.set_figure(&t.a);
    input.set_data_interaction(&t.di);
    t.di.update(t.cur, t.a);
    auto&      notes = t.di.annotations();
    const auto frame = [&]()
    {
        t.di.draw_overlays(900.0f, 600.0f, &t.a);
        ImGui::EndFrame();
        ImGui::NewFrame();
    };
    const auto type = [&](const char* text)
    {
        for (int i = 0; i < 3; ++i)   // the text field of the note before is gone
            frame();
        input.set_tool_mode(ToolMode::Annotate);
        ASSERT_TRUE(t.di.on_mouse_click_annotate(0, 450.0, 300.0));
        frame();
        frame();
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame();
        frame();
        ASSERT_TRUE(notes.is_editing());
    };

    type("tool");
    input.set_tool_mode(ToolMode::Pan);
    ASSERT_EQ(notes.count(), 1u);
    EXPECT_EQ(notes.annotations()[0].text, "tool");
    EXPECT_FALSE(notes.is_editing());
    ASSERT_TRUE(t.undo.undo());
    EXPECT_EQ(notes.count(), 0u);

    type("window");
    input.on_focus_lost();
    ASSERT_EQ(notes.count(), 1u);
    EXPECT_EQ(notes.annotations()[0].text, "window");
    ASSERT_TRUE(t.undo.undo());

    type("first");
    ASSERT_TRUE(t.di.on_mouse_click_annotate(0, 200.0, 100.0));
    ASSERT_EQ(notes.count(), 2u);
    EXPECT_EQ(notes.annotations()[0].text, "first");
    EXPECT_TRUE(notes.annotations()[1].editing);

    // An existing one gets its new text; an empty new one goes.
    input.set_tool_mode(ToolMode::Pan);
    ASSERT_EQ(notes.count(), 1u);
    type(" more");
    input.set_tool_mode(ToolMode::Pan);
    ASSERT_EQ(notes.count(), 1u);
    EXPECT_NE(notes.annotations()[0].text, "first");

    type("dropped");
    EXPECT_TRUE(input.cancel_active_gesture());
    ASSERT_EQ(notes.count(), 1u);
    EXPECT_NE(notes.annotations()[0].text, "dropped");
}

// Without a figure lookup, a step acts only while its figure is current: it
// never lands on another figure's axes that has the same node ID.
TEST(DataInteractionUndo, AnnotationStepsWithoutALookupNeverTouchAnotherFigure)
{
    TwoFigures t;
    ASSERT_EQ(t.ax_a.node_id(), t.ax_b.node_id());
    t.di.update(t.cur, t.a);
    ASSERT_TRUE(t.di.on_mouse_click_annotate(0, 450.0, 300.0));   // add
    t.di.annotations().commit_edit("note");
    ASSERT_TRUE(t.di.on_mouse_click_annotate(1, 450.0, 300.0));   // remove
    t.di.update(t.cur, t.b);
    ASSERT_TRUE(t.undo.undo());   // the remove: not put on b's axes
    EXPECT_EQ(t.di.annotations().count(), 0u);
    ASSERT_TRUE(t.undo.undo());   // the add: nothing to take
    ASSERT_TRUE(t.undo.redo());   // the add again: not on b's axes
    EXPECT_EQ(t.di.annotations().count(), 0u);
    ASSERT_TRUE(t.undo.redo());   // the remove
    EXPECT_EQ(t.di.annotations().count(), 0u);
}

// A right-click on a tip removes it, and undo brings it back.
TEST(DataInteractionUndo, RightClickRemovalOfATipUndoes)
{
    TwoFigures t;
    t.di.update(t.cur, t.a);
    ASSERT_TRUE(t.di.add_tip_near_x(t.ax_a, &t.s_a, 2.0));
    ASSERT_EQ(t.di.markers().size(), 1u);
    const AxisMapping m(t.ax_a);
    const double      x = m.to_screen_x(t.di.markers()[0].data_x);
    const double      y = m.to_screen_y(t.di.markers()[0].data_y);
    ASSERT_TRUE(t.di.on_mouse_click_datatip_only(1, x, y));
    EXPECT_TRUE(t.di.markers().empty());
    ASSERT_TRUE(t.undo.undo());
    ASSERT_EQ(t.di.markers().size(), 1u);
    EXPECT_EQ(t.di.markers()[0].series.get(), &t.s_a);
}

// A tip pinned in one figure is unpinned by undo after a tab switch, and
// redo puts it back on its own series.
TEST(DataInteractionUndo, TipUndoAfterATabSwitchReachesItsFigure)
{
    TwoFigures t;
    t.install_lookup();
    t.di.update(t.cur, t.a);
    ASSERT_TRUE(t.di.add_tip_near_x(t.ax_a, &t.s_a, 2.0));
    ASSERT_EQ(t.di.markers().size(), 1u);
    t.di.update(t.cur, t.b);
    ASSERT_TRUE(t.undo.undo());
    EXPECT_TRUE(t.di.markers().empty());
    ASSERT_TRUE(t.undo.redo());
    ASSERT_EQ(t.di.markers().size(), 1u);
    EXPECT_EQ(t.di.markers()[0].series.get(), &t.s_a);
    EXPECT_EQ(t.di.markers()[0].axes.get(), &t.ax_a);
}

// The first click of a double-click pins a tip under the pointer: the second
// one takes it back and fits, instead of grabbing the tip.  Two clicks on a
// tip that was there before still select and remove it.
TEST(DataInteractionHover, DoubleClickOnACurveFitsAndLeavesNoTip)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(900.0f, 600.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            fw = 0, fh = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &fw, &fh);
    ImGui::NewFrame();   // hit_test reads ImGui::GetFont()
    {
        Figure fig({.width = 900, .height = 600});
        Axes&  ax = fig.subplot(1, 1, 1);
        ax.line(std::vector<float>{0.0f, 5.0f, 10.0f, 100.0f},
                std::vector<float>{0.0f, 5.0f, 10.0f, 100.0f});
        ax.set_viewport(Rect{0.0f, 0.0f, 900.0f, 600.0f});
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);

        UndoManager       undo;
        DataInteraction   di;
        GestureRecognizer gesture;
        InputHandler      in;
        di.set_undo_manager(&undo);
        in.set_figure(&fig);
        in.set_undo_manager(&undo);
        in.set_data_interaction(&di);
        in.set_gesture_recognizer(&gesture);
        const auto click = [&](double x, double y)
        {
            in.on_mouse_move(x, y);
            di.update(in.cursor_readout(), fig);
            in.on_mouse_button(0, 1, 0, x, y);
            in.on_mouse_button(0, 0, 0, x, y);
        };

        click(450.0, 300.0);
        ASSERT_EQ(di.markers().size(), 1u);
        EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.0);
        click(450.0, 300.0);
        EXPECT_TRUE(di.markers().empty());
        EXPECT_GE(ax.x_limits().max, 100.0);

        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
        gesture.cancel_click();
        click(450.0, 300.0);
        ASSERT_EQ(di.markers().size(), 1u);
        gesture.cancel_click();
        click(450.0, 300.0);
        EXPECT_TRUE(di.markers().empty());
        EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.0);
    }
    ImGui::EndFrame();
    ImGui::DestroyContext();
}

// With two panes side by side, the inactive one shows its tips and notes, and
// hovering or clicking it works before it becomes the active one.
TEST(DataInteractionHover, InactivePaneShowsItsOverlaysAndTakesThePointer)
{
    TwoFigures t;
    t.ax_a.set_viewport(Rect{0.0f, 0.0f, 440.0f, 600.0f});
    t.ax_b.set_viewport(Rect{460.0f, 0.0f, 440.0f, 600.0f});
    t.di.set_theme_manager(&t.theme);
    const Series* in_b = t.ax_b.series()[0].get();
    // The second sample of b: x = 1 of 0..3, y = 1 of 0..10.
    t.cur.screen_x = 460.0 + 440.0 / 3.0;
    t.cur.screen_y = 540.0;
    t.di.update(t.cur, t.a, &t.b);
    ASSERT_TRUE(t.di.nearest_point().found);
    EXPECT_EQ(t.di.nearest_point().series, in_b);

    t.di.on_mouse_click(0, t.cur.screen_x, t.cur.screen_y);
    ASSERT_EQ(t.di.markers().size(), 1u);
    EXPECT_EQ(t.di.markers()[0].series.get(), in_b);

    ImDrawList dl(ImGui::GetDrawListSharedData());
    dl._ResetForNewFrame();
    dl.PushClipRectFullScreen();
    dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
    t.di.draw_pinned_overlays(t.a, &dl);
    EXPECT_EQ(dl.VtxBuffer.Size, 0);
    t.di.draw_pinned_overlays(t.b, &dl);
    EXPECT_GT(dl.VtxBuffer.Size, 0);

    t.di.clear_figure_cache(&t.b);
    EXPECT_FALSE(t.di.nearest_point().found);
}

// The region selection and its statistics are on screen only with their figure.
TEST(DataInteractionHover, RegionSelectionShowsWithItsFigureOnly)
{
    TwoFigures t;
    t.di.set_theme_manager(&t.theme);
    t.di.update(t.cur, t.a);
    t.di.begin_region_select(200.0, 100.0);
    t.di.update_region_drag(700.0, 500.0);
    t.di.finish_region_select();
    ASSERT_TRUE(t.di.has_region_selection());

    const auto shown = [&](Figure& front)
    {
        ImGui::EndFrame();
        ImGui::NewFrame();
        ImDrawList dl(ImGui::GetDrawListSharedData());
        dl._ResetForNewFrame();
        dl.PushClipRectFullScreen();
        dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
        t.di.update(t.cur, front);
        t.di.draw_overlays(900.0f, 600.0f, &front, &dl);
        const ImGuiWindow* w = ImGui::FindWindowByName("##region_stats");
        return w && w->Active;
    };
    EXPECT_TRUE(shown(t.a));
    EXPECT_FALSE(shown(t.b));
    EXPECT_TRUE(t.di.has_region_selection());
    EXPECT_TRUE(shown(t.a));
}

// A tip on a series of the right Y axis sits on that series, in its units, and is
// found there again.
TEST(DataInteractionHover, ATipOnTheRightAxisSitsOnItsCurve)
{
    TwoFigures t;
    t.ax_a.ylim(0.0, 1000.0);
    Axes& right = t.ax_a.twinx();
    right.set_viewport(t.ax_a.viewport());
    right.ylim(0.0, 1.0);
    const Series& s = right.line(t.x, std::vector<float>(4, 0.5f));
    t.cur.screen_x  = 300.0;   // x = 1
    t.cur.screen_y  = 300.0;   // 0.5 on the right axis
    t.di.update(t.cur, t.a);
    ASSERT_EQ(t.di.nearest_point().series, &s);
    ASSERT_TRUE(t.di.on_mouse_click_datatip_only(0, 300.0, 300.0));
    ASSERT_EQ(t.di.markers().size(), 1u);
    EXPECT_EQ(t.di.markers()[0].axes.get(), &right);
    EXPECT_DOUBLE_EQ(t.di.markers()[0].data_y, 0.5);
    EXPECT_TRUE(t.di.begin_marker_drag(300.0, 300.0));
    t.di.cancel_marker_drag();
    EXPECT_TRUE(t.di.on_mouse_click_datatip_only(1, 300.0, 300.0));
    EXPECT_TRUE(t.di.markers().empty());
}

// The box at the hovered point does not lie over the label of a data tip there,
// nor over one that a key just moved.
TEST(DataInteractionHover, NoHoverBoxOverADataTip)
{
    TwoFigures t;
    t.di.set_theme_manager(&t.theme);
    const auto drawn = [&](bool hover_box)
    {
        t.di.set_tooltip(hover_box);
        int n = 0;
        for (int i = 0; i < 60; ++i)   // fades end
        {
            ImDrawList dl(ImGui::GetDrawListSharedData());
            dl._ResetForNewFrame();
            dl.PushClipRectFullScreen();
            dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
            t.di.update(t.cur, t.a);
            t.di.draw_overlays(900.0f, 600.0f, &t.a, &dl);
            n = dl.VtxBuffer.Size;
        }
        return n;
    };
    t.cur.screen_x = 300.0;   // the second sample: 1, 1
    t.cur.screen_y = 540.0;
    EXPECT_GT(drawn(true), drawn(false));
    ASSERT_TRUE(t.di.on_mouse_click_datatip_only(0, 300.0, 540.0));
    ASSERT_EQ(t.di.markers().size(), 1u);
    EXPECT_EQ(drawn(true), drawn(false));

    ASSERT_TRUE(t.di.step_selected_markers(1, false));
    ASSERT_EQ(t.di.markers()[0].point_index, 2u);
    EXPECT_EQ(drawn(true), drawn(false));
    t.cur.screen_x += 1.0;
    EXPECT_GT(drawn(true), drawn(false));
}

// A live series drops its oldest samples: a data tip stays on its sample, also for
// undo, and goes when that sample goes.
TEST(DataInteractionHover, ATipStaysOnItsSampleOfALiveSeries)
{
    for (const bool line : {false, true})
    {
        SCOPED_TRACE(line);
        TwoFigures t;
        Series&    s =
            line ? static_cast<Series&>(t.ax_b.line()) : static_cast<Series&>(t.ax_b.scatter());
        const auto roll = [&](double from, double to)
        {
            for (double x = from; x < to; x += 1.0)
                s.append(x, 2.0 * x);
            s.trim_to_max_points(100);
            t.di.update(t.cur, t.b);
        };
        roll(0.0, 100.0);
        ASSERT_TRUE(t.di.add_tip_near_x(t.ax_b, &s, 50.0));   // selected
        const auto& tips = t.di.markers();
        ASSERT_EQ(tips.size(), 1u);
        roll(100.0, 130.0);
        ASSERT_EQ(tips.size(), 1u);
        EXPECT_DOUBLE_EQ(tips[0].data_x, 50.0);
        EXPECT_DOUBLE_EQ(tips[0].data_y, 100.0);

        // A step with the keys, taken back after more samples went.
        ASSERT_TRUE(t.di.step_selected_markers(5, false));
        EXPECT_DOUBLE_EQ(tips[0].data_x, 55.0);
        roll(130.0, 140.0);
        EXPECT_DOUBLE_EQ(tips[0].data_x, 55.0);
        ASSERT_TRUE(t.undo.undo());
        EXPECT_DOUBLE_EQ(tips[0].data_x, 50.0);

        roll(140.0, 150.0);
        ASSERT_EQ(tips.size(), 1u);   // now the oldest one
        EXPECT_DOUBLE_EQ(tips[0].data_x, 50.0);
        roll(150.0, 151.0);
        EXPECT_TRUE(tips.empty());
    }
}

// A legend beside the plot can be dragged into it, and a drag is an undo step.
TEST(DataInteractionHover, ALegendIsDraggedIntoThePlotAndBack)
{
    TwoFigures t;
    ImGui::EndFrame();
    t.di.set_theme_manager(&t.theme);
    t.s_a.label("a series");
    t.a.legend().position = LegendPosition::OutsideRight;
    t.a.compute_layout();
    ImGui::GetIO().ConfigInputTrickleEventQueue = false;

    const auto frame = [&](ImVec2 mouse, bool down)
    {
        ImGui::GetIO().AddMousePosEvent(mouse.x, mouse.y);
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        t.di.update(t.cur, t.a);
        t.di.draw_legend_for_figure(t.a);
        ImGui::Render();
        t.a.compute_layout();
    };
    const auto card = [&]
    {
        const std::string name = t.di.legend().window_name(reinterpret_cast<uintptr_t>(&t.a), 0);
        return ImGui::FindWindowByName(name.c_str());
    };
    // Grabs the card at its upper right, off the row, and lets it go at @p to.
    const auto drag = [&](ImVec2 to)
    {
        frame({1.0f, 1.0f}, false);
        const ImVec2 at(card()->Pos.x + card()->Size.x - 6.0f, card()->Pos.y + 4.0f);
        frame(at, false);
        frame(at, true);
        frame({(at.x + to.x) * 0.5f, at.y}, true);
        frame(to, true);
        frame(to, true);
        const ImVec2 held = card()->Pos;
        frame(to, false);
        frame({1.0f, 1.0f}, false);
        EXPECT_NEAR(card()->Pos.x, held.x, 1.0f);
        EXPECT_NEAR(card()->Pos.y, held.y, 1.0f);
    };

    frame({1.0f, 1.0f}, false);
    const float  plot_w = t.ax_a.viewport().w;
    const ImVec2 strip  = card()->Pos;
    ASSERT_GT(strip.x, t.ax_a.viewport().x + plot_w);

    drag({strip.x + card()->Size.x - 6.0f, strip.y + 104.0f});   // down in the strip
    EXPECT_EQ(t.a.legend().position, LegendPosition::OutsideRight);
    EXPECT_NEAR(card()->Pos.y, strip.y + 100.0f, 1.0f);
    EXPECT_EQ(t.undo.undo_description(), "Move legend");

    drag({400.0f, 300.0f});
    EXPECT_LT(card()->Pos.x, 400.0f);
    EXPECT_GT(card()->Pos.x + card()->Size.x, 400.0f);
    EXPECT_NEAR(card()->Pos.y, 296.0f, 1.0f);
    EXPECT_GT(t.ax_a.viewport().w, plot_w) << "the plot did not get the room back";

    ASSERT_TRUE(t.undo.undo());
    frame({1.0f, 1.0f}, false);
    frame({1.0f, 1.0f}, false);
    EXPECT_EQ(t.a.legend().position, LegendPosition::OutsideRight);
    EXPECT_NEAR(card()->Pos.x, strip.x, 1.0f);
    EXPECT_NEAR(card()->Pos.y, strip.y + 100.0f, 1.0f);
    ASSERT_TRUE(t.undo.undo());
    frame({1.0f, 1.0f}, false);
    EXPECT_NEAR(card()->Pos.y, strip.y, 1.0f);
    EXPECT_FALSE(t.undo.can_undo());
    ImGui::NewFrame();
}

// A page of plots that scrolls: a data tip and the crosshair do not reach over the
// panel below the pane.
TEST(DataInteractionHover, TipsAndCrosshairStayInsideThePaneOfTheirFigure)
{
    TwoFigures t;
    t.ax_a.set_viewport(Rect{0.0f, 0.0f, 440.0f, 600.0f});
    t.ax_b.set_viewport(Rect{460.0f, 0.0f, 440.0f, 600.0f});
    t.di.set_theme_manager(&t.theme);
    t.di.set_crosshair(true);
    t.cur.screen_x = 460.0 + 440.0 / 3.0;
    t.cur.screen_y = 540.0;
    t.di.update(t.cur, t.a, &t.b);
    t.di.on_mouse_click(0, t.cur.screen_x, t.cur.screen_y);
    ASSERT_EQ(t.di.markers().size(), 1u);
    t.di.set_tooltip(false);
    t.di.set_compare_suppressed(true);

    ui::set_figure_area(&t.a, Rect{0.0f, 40.0f, 440.0f, 360.0f});
    ui::set_figure_area(&t.b, Rect{460.0f, 40.0f, 440.0f, 360.0f});
    const auto lowest = [](const ImDrawList& dl)
    {
        float y = 0.0f;
        for (const ImDrawCmd& cmd : dl.CmdBuffer)
            if (cmd.ElemCount > 0)
                y = std::max(y, cmd.ClipRect.w);
        return y;
    };
    ImDrawList tips(ImGui::GetDrawListSharedData());
    tips._ResetForNewFrame();
    tips.PushClipRectFullScreen();
    tips.PushTexture(ImGui::GetIO().Fonts->TexRef);
    t.di.draw_pinned_overlays(t.b, &tips);
    EXPECT_GT(tips.VtxBuffer.Size, 0);
    EXPECT_LE(lowest(tips), 400.0f);

    // With every overlay of the hovered figure, the crosshair too.
    ImDrawList all(ImGui::GetDrawListSharedData());
    all._ResetForNewFrame();
    all.PushClipRectFullScreen();
    all.PushTexture(ImGui::GetIO().Fonts->TexRef);
    t.di.draw_overlays(900.0f, 600.0f, &t.a, &all);
    EXPECT_GT(all.VtxBuffer.Size, 0);
    EXPECT_LE(lowest(all), 400.0f);
}

// The crosshair in one pane shows its place on the linked axes of another.
TEST(DataInteractionHover, LinkedPaneShowsThePlaceOfTheCrosshair)
{
    TwoFigures t;
    t.ax_a.set_viewport(Rect{0.0f, 0.0f, 440.0f, 600.0f});
    t.ax_b.set_viewport(Rect{460.0f, 0.0f, 440.0f, 600.0f});
    t.ax_a.xlim(0.0, 10.0);
    t.ax_b.xlim(0.0, 10.0);
    AxisLinkManager links;
    t.di.set_axis_link_manager(&links);
    t.di.set_theme_manager(&t.theme);
    t.di.set_crosshair(true);
    t.cur.screen_x = 110.0;   // x = 2.5
    t.cur.screen_y = 300.0;

    ImDrawList dl(ImGui::GetDrawListSharedData());
    dl._ResetForNewFrame();
    dl.PushClipRectFullScreen();
    dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
    t.di.update(t.cur, t.a);
    for (int i = 0; i < 100; ++i)   // fade in
        t.di.draw_overlays(900.0f, 600.0f, &t.a, &dl);

    const auto on_b = [&]()
    {
        t.di.update(t.cur, t.a);
        ImDrawList list(ImGui::GetDrawListSharedData());
        list._ResetForNewFrame();
        list.PushClipRectFullScreen();
        list.PushTexture(ImGui::GetIO().Fonts->TexRef);
        t.di.draw_pinned_overlays(t.b, &list);
        float lo = 1e9f, hi = -1e9f;
        for (const ImDrawVert& v : list.VtxBuffer)
        {
            lo = std::min(lo, v.pos.x);
            hi = std::max(hi, v.pos.x);
        }
        return std::make_pair(lo, hi);
    };
    EXPECT_GT(on_b().first, on_b().second);   // nothing drawn
    links.link(&t.ax_a, &t.ax_b, LinkAxis::X);
    const auto [lo, hi] = on_b();   // one vertical line
    EXPECT_NEAR(lo, 460.0f + 110.0f, 3.0f);
    EXPECT_NEAR(hi, 460.0f + 110.0f, 3.0f);
}

// The boxes of data tips and notes grow with the UI scale, and so does the
// area that takes a click.
TEST(DataInteractionHover, TipsAndNotesFollowTheUiScale)
{
    TwoFigures        t;
    DataMarkerManager tips;
    tips.set_theme_manager(&t.theme);
    tips.add(1.0, 5.0, &t.s_a, 1, &t.ax_a);
    AnnotationManager notes;
    notes.set_theme_manager(&t.theme);
    notes.annotations_mut()[notes.add(1.0, 5.0, &t.ax_a)].text = "a note";
    const AxisMapping map(t.ax_a);
    const auto        drawn_height = [&](auto& manager)
    {
        ImDrawList dl(ImGui::GetDrawListSharedData());
        dl._ResetForNewFrame();
        dl.PushClipRectFullScreen();
        dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
        manager.draw(map, 1.0f, &t.ax_a, &dl);
        float lo = 1e9f, hi = -1e9f;
        for (const ImDrawVert& v : dl.VtxBuffer)
        {
            lo = std::min(lo, v.pos.y);
            hi = std::max(hi, v.pos.y);
        }
        return hi - lo;
    };
    const float tip_h = drawn_height(tips);
    EXPECT_EQ(tips.hit_test(300.0f, 240.0f, map, 10.0f), -1);
    ImGui::GetStyle().FontScaleMain = 2.0f;
    EXPECT_GT(drawn_height(tips), 1.8f * tip_h);
    EXPECT_EQ(tips.hit_test(300.0f, 240.0f, map, 10.0f), 0);
    // The note's box stays centred on its offset: twice as tall there.
    EXPECT_EQ(notes.hit_test(300.0f, 243.0f, map, 10.0f), 0);
    ImGui::GetStyle().FontScaleMain = 1.0f;
    EXPECT_EQ(notes.hit_test(300.0f, 243.0f, map, 10.0f), -1);
}

// A tip or note panned out of the plot is not drawn, so the plot's edge does
// not catch clicks for it.
TEST(DataInteractionHover, TipsAndNotesOutOfViewDoNotCatchClicks)
{
    TwoFigures t;
    t.ax_a.xlim(0.0, 3.0);
    t.ax_a.ylim(0.0, 10.0);
    DataMarkerManager tips;
    tips.set_theme_manager(&t.theme);
    tips.add(1.0, 5.0, &t.s_a, 1, &t.ax_a);
    ASSERT_EQ(tips.count(), 1u);
    AnnotationManager notes;
    notes.set_theme_manager(&t.theme);
    notes.add(1.0, 5.0, &t.ax_a);

    // Where the label box is: just above the point, held inside the plot.
    const auto tip_at = [&](float x)
    { return tips.hit_test(x, 275.0f, AxisMapping(t.ax_a), 10.0f, &t.ax_a); };
    const auto note_at = [&](float x)
    { return notes.hit_test(x, 300.0f, AxisMapping(t.ax_a), 10.0f, &t.ax_a); };

    EXPECT_EQ(tip_at(300.0f), 0);
    EXPECT_EQ(note_at(300.0f), 0);
    t.ax_a.xlim(1.01, 4.01);   // the point is 3 px left of the plot
    EXPECT_EQ(tip_at(10.0f), -1);
    EXPECT_EQ(note_at(3.0f), -1);
}

#endif
