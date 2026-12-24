// 3D markers and lines in front of others.  Their soft edges must blend with
// what is behind them, not with the background it was drawn over.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "render/backend.hpp"
#include "ui/overlay/axes3d_pick.hpp"

using namespace spectra;

namespace
{

constexpr uint32_t W = 640;
constexpr uint32_t H = 480;

using Points = std::vector<float>;

struct Scene
{
    Axes3D& ax;
    vec3    near_point;
    vec3    far_point;   // behind near_point on the screen
    vec3    across;      // moves along the screen
};

vec3 at_same_pixel(const Axes3D& ax, float depth)
{
    const Axes3DProjector project(ax);
    const auto            o = project({0.0, 0.0, 0.0});
    const auto            x = project({1e-2, 0.0, 0.0});
    const auto            y = project({0.0, 1e-2, 0.0});
    const auto            z = project({0.0, 0.0, 1e-2});
    const vec3 gx{x.screen_x - o.screen_x, y.screen_x - o.screen_x, z.screen_x - o.screen_x};
    const vec3 gy{x.screen_y - o.screen_y, y.screen_y - o.screen_y, z.screen_y - o.screen_y};
    const vec3 along = vec3_normalize(vec3_cross(gx, gy));
    const bool away  = project(along * 0.1).ndc_depth > o.ndc_depth;
    return along * (away ? depth : -depth);
}

// What is seen around the centre of the plot, on a dark canvas.
struct Middle
{
    bool ok      = false;
    int  red     = 0;     // at the centre: red minus blue
    int  darkest = 510;   // least red + blue; mixes of red and blue all have 255
    int  bluest  = 0;     // most blue minus red
};

Middle draw(const std::function<void(const Scene&)>& fill)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        return {};
    auto& fig = app.figure({.width = W, .height = H});
    auto& ax  = fig.subplot3d(1, 1, 1);
    ax.xlim(-1.0, 1.0);
    ax.ylim(-1.0, 1.0);
    ax.zlim(-1.0, 1.0);
    ax.grid_planes(Axes3D::GridPlane::None);
    ax.show_bounding_box(false);
    ax.camera().projection_mode = Camera::ProjectionMode::Orthographic;
    fig.legend().visible        = false;
    fig.compute_layout();
    fill({ax, at_same_pixel(ax, -0.3f), at_same_pixel(ax, 0.3f), vec3_normalize({1.0, -1.0, 0.0})});
    app.run();

    std::vector<uint8_t> px(size_t{W} * H * 4);
    if (!app.backend()->readback_framebuffer(px.data(), W, H))
        return {};
    fig.compute_layout();
    const auto centre = project_axes3d_data_point(ax, {0.0, 0.0, 0.0});
    const int  cx     = static_cast<int>(centre.screen_x);
    const int  cy     = static_cast<int>(centre.screen_y);
    auto       at     = [&](int x, int y) { return &px[(static_cast<size_t>(y) * W + x) * 4]; };
    Middle     out{.ok = true, .red = at(cx, cy)[0] - at(cx, cy)[2]};
    for (int y = -16; y <= 16; ++y)
        for (int x = -16; x <= 16; ++x)
        {
            const uint8_t* p = at(cx + x, cy + y);
            out.darkest      = std::min(out.darkest, p[0] + p[2]);
            out.bluest       = std::max(out.bluest, p[2] - p[0]);
        }
    return out;
}

void add_marker(Axes3D& ax, const vec3& p, float size, const Color& color)
{
    ax.scatter3d(Points{static_cast<float>(p.x)},
                 Points{static_cast<float>(p.y)},
                 Points{static_cast<float>(p.z)})
        .marker_style(MarkerStyle::FilledCircle)
        .size(size)
        .depth_shade(false)
        .color(color);
}

}   // namespace

TEST(Overlap3DGpu, AMarkerOnAMarkerHasNoBackgroundOutline)
{
    const Middle seen = draw(
        [](const Scene& s)
        {
            add_marker(s.ax, s.near_point, 20.0f, rgb(1.0f, 0.0f, 0.0f));
            add_marker(s.ax, s.far_point, 90.0f, rgb(0.0f, 0.0f, 1.0f));
        });
    if (!seen.ok)
        GTEST_SKIP() << "No Vulkan device";
    EXPECT_GT(seen.red, 200) << "the near marker is not in front";
    EXPECT_GT(seen.darkest, 230);
}

TEST(Overlap3DGpu, PointsOfOneSeriesHaveNoBackgroundOutline)
{
    const Middle seen = draw(
        [](const Scene& s)
        {
            const vec3 a = s.near_point;
            const vec3 b = s.far_point;
            s.ax.scatter3d(Points{static_cast<float>(a.x), static_cast<float>(b.x)},
                           Points{static_cast<float>(a.y), static_cast<float>(b.y)},
                           Points{static_cast<float>(a.z), static_cast<float>(b.z)})
                .marker_style(MarkerStyle::FilledCircle)
                .sizes(Points{20.0f, 90.0f})
                .depth_shade(false)
                .color(rgb(1.0f, 0.0f, 0.0f));
        });
    if (!seen.ok)
        GTEST_SKIP() << "No Vulkan device";
    EXPECT_GT(seen.red, 200);
    EXPECT_GT(seen.darkest, 230);
}

TEST(Overlap3DGpu, ALineOverAMarkerHasNoBackgroundOutline)
{
    const Middle seen = draw(
        [](const Scene& s)
        {
            const vec3 a = s.near_point - s.across * 0.8;
            const vec3 b = s.near_point + s.across * 0.8;
            s.ax.line3d(Points{static_cast<float>(a.x), static_cast<float>(b.x)},
                        Points{static_cast<float>(a.y), static_cast<float>(b.y)},
                        Points{static_cast<float>(a.z), static_cast<float>(b.z)})
                .width(6.0f)
                .depth_shade(false)
                .color(rgb(1.0f, 0.0f, 0.0f));
            add_marker(s.ax, s.far_point, 90.0f, rgb(0.0f, 0.0f, 1.0f));
        });
    if (!seen.ok)
        GTEST_SKIP() << "No Vulkan device";
    EXPECT_GT(seen.red, 200) << "the line is not in front";
    EXPECT_GT(seen.darkest, 230);
}

// Strokes are too thin to cover a pixel fully, but still hide what is behind
// them, also when that is added (and drawn) later.
TEST(Overlap3DGpu, AThinStrokeHidesTheOneBehindIt)
{
    const Middle seen = draw(
        [](const Scene& s)
        {
            const vec3 a = s.near_point;
            const vec3 b = s.far_point;
            s.ax.scatter3d(Points{static_cast<float>(a.x), static_cast<float>(b.x)},
                           Points{static_cast<float>(a.y), static_cast<float>(b.y)},
                           Points{static_cast<float>(a.z), static_cast<float>(b.z)})
                .marker_style(MarkerStyle::Circle)
                .size(24.0f)
                .color_values(Points{1.0f, 0.0f})
                .colormap(ColormapType::Coolwarm)   // near: red, far: blue
                .depth_shade(false);
        });
    if (!seen.ok)
        GTEST_SKIP() << "No Vulkan device";
    EXPECT_LT(seen.bluest, 60) << "the far marker shows through the near one";
}

namespace
{

// Something of every kind around `at`, without the labels around the box.
std::vector<uint8_t> picture_around(const vec3& at)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        return {};
    auto&      fig = app.figure({.width = W, .height = H});
    auto&      ax  = fig.subplot3d(1, 1, 1);
    const auto x   = [&](std::vector<double> v)
    {
        for (double& d : v)
            d += at.x;
        return v;
    };
    const auto y = [&](std::vector<double> v)
    {
        for (double& d : v)
            d += at.y;
        return v;
    };
    const auto z = [&](std::vector<double> v)
    {
        for (double& d : v)
            d += at.z;
        return v;
    };
    ax.surface(x({-1, 0, 1}), y({-1, 0, 1}), z({-1, -0.5, 0, -0.5, 0, 0.5, 0, 0.5, 1}))
        .colormap(ColormapType::Viridis)
        .contour_projection(true)
        .opacity(0.6f);
    ax.line3d(x({-0.75, -0.5, 0.25, 0.625}),
              y({-0.5, 0.75, 0.125, -0.25}),
              z({-0.25, 0.5, -0.625, 0.875}));
    ax.scatter3d(x({-0.5, 0.5}), y({0.5, -0.5}), z({0.25, 0.5})).size(20.0f);
    ax.shapes3d()
        .box(at.x + 0.5, at.y, at.z, 0.25, 0.125, 0.0625)
        .sphere(at.x, at.y + 0.5, at.z + 0.5, 0.25)
        .opacity(0.5f);
    ax.xlim(at.x - 1.0, at.x + 1.0);
    ax.ylim(at.y - 1.0, at.y + 1.0);
    ax.zlim(at.z - 1.0, at.z + 1.0);
    fig.legend().visible = false;
    app.run();

    std::vector<uint8_t> px(size_t{W} * H * 4);
    if (!app.backend()->readback_framebuffer(px.data(), W, H))
        return {};
    return px;
}

}   // namespace

// A float holds these to half a metre at best: drawn from floats, the scene would
// be a few steps.
TEST(FarFromZero3DGpu, APlotLooksAsItDoesAroundZero)
{
    const auto near_zero = picture_around({0.0, 0.0, 0.0});
    const auto far_away  = picture_around({500000.0, 5250000.0, -2000000.0});
    if (near_zero.empty() || far_away.empty())
        GTEST_SKIP() << "No Vulkan device";
    size_t seen = 0, different = 0;
    // The inside of the box, away from the tick labels.
    for (uint32_t py = H / 4; py < H * 3 / 4; ++py)
        for (uint32_t px = W * 3 / 8; px < W * 5 / 8; ++px)
        {
            const uint8_t* a = &near_zero[(size_t{py} * W + px) * 4];
            const uint8_t* b = &far_away[(size_t{py} * W + px) * 4];
            int            d = 0;
            for (int c = 0; c < 3; ++c)
                d = std::max(d, std::abs(a[c] - b[c]));
            ++seen;
            different += d > 16 ? 1 : 0;
        }
    EXPECT_LT(different, seen / 100);
}

// The front corner of the box is a little below the plot area in the start
// view.  It is drawn there, in the margin, and at the place it projects to.
TEST(Start3DViewGpu, TheFrontCornerOfTheBoxIsDrawn)
{
    App app({.headless = true, .socket_path = ""});
    if (!app.ok())
        GTEST_SKIP() << "No Vulkan device";
    auto& fig = app.figure({.width = 1280, .height = 960});
    auto& ax  = fig.subplot3d(1, 1, 1);
    ax.xlim(-1.0, 1.0);
    ax.ylim(-1.0, 1.0);
    ax.zlim(-1.0, 1.0);
    ax.grid_planes(Axes3D::GridPlane::None);
    fig.legend().visible = false;
    app.run();

    std::vector<uint8_t> px(size_t{1280} * 960 * 4);
    ASSERT_TRUE(app.backend()->readback_framebuffer(px.data(), 1280, 960));
    const auto at     = [&](int x, int y) { return &px[(static_cast<size_t>(y) * 1280 + x) * 4]; };
    const auto corner = project_axes3d_data_point(ax, {1.0, 1.0, -1.0});
    const int  cx     = static_cast<int>(corner.screen_x);
    const int  cy     = static_cast<int>(corner.screen_y);
    ASSERT_GT(corner.screen_y, ax.viewport().y + ax.viewport().h + 4.0f);

    const uint8_t* background = at(2, 2);
    int            drawn      = 0;
    for (int y = cy - 2; y <= cy + 1; ++y)
        for (int x = cx - 4; x <= cx + 4; ++x)
            for (int c = 0; c < 3; ++c)
                drawn = std::max(drawn, std::abs(at(x, y)[c] - background[c]));
    EXPECT_GT(drawn, 25) << "nothing at the corner";
}
