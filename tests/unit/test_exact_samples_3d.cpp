// 3D data far from zero, such as map coordinates in metres: a float holds a
// northing of 5 250 000 m to half a metre only.

#include <gtest/gtest.h>

#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>

#include <cmath>
#include <vector>

#include "draw/axes3d_view.hpp"
#include "draw/series3d_module.hpp"
#include "ui/overlay/axes3d_pick.hpp"

using namespace spectra;

namespace
{

using Doubles = std::vector<double>;

const vec3 NONE{};
const vec3 FAR_AWAY{500000.0, 5250000.0, -2000000.0};

Doubles moved(Doubles v, double by)
{
    for (double& x : v)
        x += by;
    return v;
}

const Doubles A{-0.75, -0.5, 0.25, 0.625};
const Doubles B{-0.5, 0.75, 0.125, -0.25};
const Doubles C{-0.25, 0.5, -0.625, 0.875};

// One series of each type around `at`.
void fill(Axes3D& ax, const vec3& at)
{
    ax.line3d(moved(A, at.x), moved(B, at.y), moved(C, at.z));
    ax.scatter3d(moved(B, at.x), moved(C, at.y), moved(A, at.z));
    ax.surface(moved({-1, 0, 1}, at.x),
               moved({-1, 0, 1}, at.y),
               moved({-1, -0.5, 0, -0.5, 0, 0.5, 0, 0.5, 1}, at.z))
        .colormap(ColormapType::Viridis)
        .contour_projection(true);
    Doubles vertices;
    for (const vec3& p : {vec3{-0.5, -0.5, 0.5}, vec3{0.5, -0.5, 0.5}, vec3{0.0, 0.5, 0.75}})
        vertices.insert(vertices.end(), {at.x + p.x, at.y + p.y, at.z + p.z, 0.0, 0.0, 1.0});
    ax.mesh(vertices, std::vector<uint32_t>{0, 1, 2});
    ax.shapes3d()
        .box(at.x + 0.5, at.y, at.z, 0.25, 0.125, 0.0625)
        .sphere(at.x, at.y + 0.5, at.z, 0.25)
        .cylinder(at.x, at.y, at.z, at.x + 0.5, at.y + 0.5, at.z + 0.5, 0.125);
    ax.xlim(at.x - 1.0, at.x + 1.0);
    ax.ylim(at.y - 1.0, at.y + 1.0);
    ax.zlim(at.z - 1.0, at.z + 1.0);
}

template <typename S>
void expect_exact_points()
{
    const Doubles y = moved(B, FAR_AWAY.y);
    S             s(moved(A, FAR_AWAY.x), y, moved(C, FAR_AWAY.z));
    ASSERT_EQ(s.point_count(), 4u);
    for (size_t i = 0; i < 4; ++i)
        EXPECT_EQ(s.y_samples()[i], y[i]);
    EXPECT_EQ(s.y_data()[1], static_cast<float>(y[1]));

    // Added and edited points are as exact, also the first that a float rounds.
    S grown;
    grown.append(1.0, 2.0, 3.0);
    EXPECT_FALSE(grown.y_samples().floats().empty());
    grown.append(0.1, FAR_AWAY.y + 0.01, 4.0);
    EXPECT_EQ(grown.x_samples()[0], 1.0);
    EXPECT_EQ(grown.x_samples()[1], 0.1);
    EXPECT_EQ(grown.y_samples()[1], FAR_AWAY.y + 0.01);
    EXPECT_TRUE(grown.set_point_y(0, FAR_AWAY.y + 0.02));
    EXPECT_TRUE(grown.set_point_z(1, 0.3));
    EXPECT_FALSE(grown.set_point_z(2, 0.3));
    EXPECT_EQ(grown.y_samples()[0], FAR_AWAY.y + 0.02);
    EXPECT_EQ(grown.z_samples()[0], 3.0);
    EXPECT_EQ(grown.z_samples()[1], 0.3);

    vec3 lo, hi;
    s.get_bounds(lo, hi);
    EXPECT_EQ(lo.y, FAR_AWAY.y - 0.5);
    EXPECT_EQ(hi.y, FAR_AWAY.y + 0.75);
    EXPECT_NEAR(s.compute_centroid().x, FAR_AWAY.x - 0.09375, 1e-6);
}

}   // namespace

TEST(ExactSamples3D, PointsKeepTheirDoubles)
{
    expect_exact_points<LineSeries3D>();
    expect_exact_points<ScatterSeries3D>();
}

TEST(ExactSamples3D, FloatDataTakesNoMoreRoom)
{
    LineSeries3D s(Doubles{0.5, 2.0, NAN}, Doubles{1.0, 2.0, 3.0}, Doubles{0.1, 0.2, 0.3});
    EXPECT_TRUE(s.x_samples().doubles().empty());
    EXPECT_TRUE(s.y_samples().doubles().empty());
    EXPECT_FALSE(s.z_samples().doubles().empty());
    s.set_z(std::vector<float>{0.1f, 0.2f, 0.3f});
    EXPECT_TRUE(s.z_samples().doubles().empty());
}

TEST(ExactSamples3D, TheFrontOfACoordinateGoesFromBothCopies)
{
    detail::Coordinates c;
    c.assign(std::span<const double>(Doubles{0.1, 0.2, 0.3}));
    c.erase_front(2);
    ASSERT_EQ(c.size(), 1u);
    EXPECT_EQ(c.samples()[0], 0.3);
    EXPECT_EQ(c.floats()[0], 0.3f);
    c.erase_front(5);
    EXPECT_EQ(c.size(), 0u);
}

TEST(ExactSamples3D, AutoLimitsFitASmallAreaFarFromZero)
{
    Figure fig;
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.line3d(moved({-1.0, 1.0}, FAR_AWAY.x),
              moved({-1.0, 1.0}, FAR_AWAY.y),
              moved({-1.0, 1.0}, FAR_AWAY.z));
    ax.auto_fit();
    EXPECT_LT(ax.y_limits().min, FAR_AWAY.y - 0.999);
    EXPECT_GT(ax.y_limits().max, FAR_AWAY.y + 0.999);
    EXPECT_LT(ax.y_limits().max - ax.y_limits().min, 3.0);
}

TEST(ExactSamples3D, TheDrawOriginIsZeroNearZeroAndSteadyFarFromIt)
{
    Figure fig;
    auto&  ax = fig.subplot3d(1, 1, 1);
    ax.xlim(-1.0, 1.0);
    ax.ylim(1000.0, 1002.0);
    ax.zlim(5.0e6 - 1.0, 5.0e6 + 1.0);
    const vec3 o = ax.draw_origin();
    EXPECT_EQ(o.x, 0.0);
    EXPECT_EQ(o.y, 0.0);
    EXPECT_LE(std::abs(o.z - 5.0e6), 512.0);

    // Panning by a part of the view and zooming a little keep it.
    ax.zlim(5.0e6 - 0.8, 5.0e6 + 1.4);
    EXPECT_EQ(ax.draw_origin(), o);
}

// What goes to the GPU for data far away is what goes there for the same data
// around zero, when both are taken relative to where they are.
TEST(ExactSamples3D, GeometryRelativeToAnOriginIsThatOfTheMovedData)
{
    Figure near_fig, far_fig;
    auto&  near_ax = near_fig.subplot3d(1, 1, 1);
    auto&  far_ax  = far_fig.subplot3d(1, 1, 1);
    fill(near_ax, NONE);
    fill(far_ax, FAR_AWAY);
    ASSERT_EQ(near_ax.series().size(), far_ax.series().size());
    for (size_t i = 0; i < near_ax.series().size(); ++i)
    {
        Series&               n      = *near_ax.series()[i];
        Series&               f      = *far_ax.series()[i];
        const Series3DModule* module = find_series3d_module(n);
        ASSERT_NE(module, nullptr);
        SCOPED_TRACE(module->name);
        if (module->prepare)
        {
            module->prepare(n);
            module->prepare(f);
        }
        const Series3DGeometry a = module->geometry(n, NONE);
        const Series3DGeometry b = module->geometry(f, FAR_AWAY);

        const auto same = [](std::span<const float> want, std::span<const float> got)
        {
            ASSERT_EQ(want.size(), got.size());
            for (size_t k = 0; k < want.size(); ++k)
                ASSERT_NEAR(want[k], got[k], 1e-6) << k;
        };
        same(a.x, b.x);
        same(a.y, b.y);
        same(a.z, b.z);
        same(a.vertices, b.vertices);
        EXPECT_TRUE(std::equal(a.triangles.begin(),
                               a.triangles.end(),
                               b.triangles.begin(),
                               b.triangles.end()));
        if (module->floor_lines)
        {
            const auto lines = module->floor_lines(n, NONE);
            EXPECT_FALSE(lines.empty());
            // The levels are round numbers, which the far data has too.
            same(lines, module->floor_lines(f, FAR_AWAY));
        }
    }
}

TEST(ExactSamples3D, TheViewPutsFarDataWhereNearDataIs)
{
    Figure near_fig, far_fig;
    auto&  near_ax = near_fig.subplot3d(1, 1, 1);
    auto&  far_ax  = far_fig.subplot3d(1, 1, 1);
    fill(near_ax, NONE);
    fill(far_ax, FAR_AWAY);
    near_fig.compute_layout();
    far_fig.compute_layout();
    const Axes3DView near_view = axes3d_view(near_ax);
    const Axes3DView far_view  = axes3d_view(far_ax);
    for (size_t i = 0; i < A.size(); ++i)
    {
        const vec3 p{A[i], B[i], C[i]};
        const auto a = near_view.project(p);
        const auto b = far_view.project(FAR_AWAY + p);
        ASSERT_TRUE(a && b);
        EXPECT_NEAR(a->x, b->x, 0.05);
        EXPECT_NEAR(a->y, b->y, 0.05);
    }

    // The nearest point under the mouse, with its whole coordinates.
    Figure dots;
    auto&  ax = dots.subplot3d(1, 1, 1);
    ax.scatter3d(moved(A, FAR_AWAY.x), moved(B, FAR_AWAY.y), moved(C, FAR_AWAY.z));
    ax.xlim(FAR_AWAY.x - 1.0, FAR_AWAY.x + 1.0);
    ax.ylim(FAR_AWAY.y - 1.0, FAR_AWAY.y + 1.0);
    ax.zlim(FAR_AWAY.z - 1.0, FAR_AWAY.z + 1.0);
    dots.compute_layout();
    const auto at  = axes3d_view(ax).project(FAR_AWAY + vec3{A[2], B[2], C[2]});
    const auto hit = find_nearest_3d_in_axes(ax, at->x, at->y);
    ASSERT_TRUE(hit.found);
    EXPECT_EQ(hit.point_index, 2u);
    EXPECT_EQ(hit.data_x, FAR_AWAY.x + A[2]);
    EXPECT_EQ(hit.data_y, FAR_AWAY.y + B[2]);
    EXPECT_EQ(hit.data_z, FAR_AWAY.z + C[2]);
}

TEST(ExactSamples3D, ShapesFarFromZeroKeepTheirSize)
{
    ShapeSeries3D s;
    s.sphere(FAR_AWAY.x, FAR_AWAY.y, FAR_AWAY.z, 0.05);
    vec3 lo, hi;
    s.get_bounds(lo, hi);
    EXPECT_NEAR(hi.y - lo.y, 0.1, 1e-3);
    EXPECT_NEAR(lo.y, FAR_AWAY.y - 0.05, 1e-3);
    EXPECT_NEAR(s.compute_centroid().y, FAR_AWAY.y, 1e-2);
}

// Terrain with 1 m cells: the light on it comes from the differences.
TEST(ExactSamples3D, ASurfaceFarFromZeroHasTheSameSlopes)
{
    const Doubles z{0.0, 0.1, 0.4, 0.2, 0.3, 0.7, 0.1, 0.5, 0.9};
    const Doubles g{0.0, 0.25, 0.5};
    SurfaceSeries near_s(g, g, z);
    SurfaceSeries far_s(moved(g, FAR_AWAY.x), moved(g, FAR_AWAY.y), moved(z, 1000000.0));
    near_s.generate_mesh();
    far_s.generate_mesh();
    const auto& a = near_s.mesh().vertices;
    const auto& b = far_s.mesh().vertices;
    ASSERT_EQ(a.size(), b.size());
    for (size_t v = 0; v < a.size(); v += 6)
        for (size_t k = 3; k < 6; ++k)
            EXPECT_NEAR(a[v + k], b[v + k], 1e-6);
    EXPECT_EQ(far_s.color_value_max(), 1000000.9);
}
