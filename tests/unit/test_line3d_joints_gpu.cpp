// The shape of 3D lines on the screen: the same width near and far, filled
// joints, and translucent joints that are not darker than the rest; dashes,
// markers and the dots of lone samples.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series3d.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "render/backend.hpp"
#include "ui/overlay/axes3d_pick.hpp"

using namespace spectra;

namespace
{

constexpr uint32_t W = 800;
constexpr uint32_t H = 600;

struct Px
{
    double x = 0.0;
    double y = 0.0;
};

struct Picture
{
    std::vector<uint8_t> rgba;
    std::vector<Px>      at;   // where the points of the line are

    // Difference from the empty canvas in the corner.
    int ink(double x, double y) const { return diff(x, y, 3.0, 3.0); }
    int diff(double x, double y, double x2, double y2) const
    {
        const uint8_t* a = px(x, y);
        const uint8_t* b = px(x2, y2);
        int            d = 0;
        for (int c = 0; c < 3; ++c)
            d = std::max(d, std::abs(int(a[c]) - int(b[c])));
        return d;
    }

   private:
    const uint8_t* px(double x, double y) const
    {
        const auto ix = static_cast<size_t>(std::clamp(x, 0.0, W - 1.0));
        const auto iy = static_cast<size_t>(std::clamp(y, 0.0, H - 1.0));
        return &rgba[(iy * W + ix) * 4];
    }
};

Picture draw_line(const std::vector<vec3>& points,
                  float                    width,
                  const Color&             color,
                  float                    distance = 0.0f,
                  const PlotStyle&         style    = {})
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
    ax.camera().fov = 80.0f;
    if (distance > 0.0f)
        ax.camera().set_distance(distance);
    fig.legend().visible = false;

    std::vector<float> x, y, z;
    for (const vec3& p : points)
    {
        x.push_back(static_cast<float>(p.x));
        y.push_back(static_cast<float>(p.y));
        z.push_back(static_cast<float>(p.z));
    }
    ax.line3d(x, y, z)
        .width(width)
        .color(color)
        .line_style(style.line_style)
        .marker_style(style.marker_style)
        .marker_size(style.marker_size);
    app.run();

    Picture out;
    out.rgba.resize(size_t{W} * H * 4);
    if (!app.backend()->readback_framebuffer(out.rgba.data(), W, H))
        return {};
    fig.compute_layout();
    for (const vec3& p : points)
    {
        const auto s = project_axes3d_data_point(ax, p);
        out.at.push_back({s.screen_x, s.screen_y});
    }
    return out;
}

Px towards(const Px& from, const Px& to, double px)
{
    const double len = std::hypot(to.x - from.x, to.y - from.y);
    return {from.x + (to.x - from.x) / len * px, from.y + (to.y - from.y) / len * px};
}

// A zigzag across the plot with sharp turns.
const std::vector<vec3> ZIGZAG{{-0.8, 0.8, -0.5},
                               {-0.3, 0.3, 0.7},
                               {0.1, -0.1, -0.5},
                               {0.6, -0.6, 0.7}};

}   // namespace

TEST(Line3DGpu, WidthIsTheSameNearAndFar)
{
    // From the front to the back of the box, seen from close by.  Edges fade out over the pixel
    // beyond the width, as those of 2D lines do: half a pixel more to a side.
    const Picture p =
        draw_line({{0.9, 0.9, -0.7}, {-0.9, -0.5, 0.7}}, 24.0f, rgb(0.0f, 0.0f, 1.0f), 7.0f);
    ASSERT_FALSE(p.rgba.empty());
    const Px     a   = p.at[0];
    const Px     b   = p.at[1];
    const double len = std::hypot(b.x - a.x, b.y - a.y);
    ASSERT_GT(len, 100.0);
    const double nx = -(b.y - a.y) / len;
    const double ny = (b.x - a.x) / len;
    // Ink on one side of the middle, in pixels: the mean of a stretch of the line.
    const auto side = [&](double from, double sign)
    {
        double ink = 0.0;
        for (int i = 0; i < 50; ++i)
        {
            const double t = from + i * 0.004;
            const double x = a.x + (b.x - a.x) * t;
            const double y = a.y + (b.y - a.y) * t;
            for (double d = 0.05; d < 20.0; d += 0.1)
                ink += p.ink(x + nx * d * sign, y + ny * d * sign) / double(p.ink(x, y)) * 0.1;
        }
        return ink / 50.0;
    };
    for (const double from : {0.05, 0.4, 0.75})
    {
        EXPECT_NEAR(side(from, 1.0), 12.5, 0.2) << "from " << from;
        EXPECT_NEAR(side(from, -1.0), 12.5, 0.2) << "from " << from;
    }
}

TEST(Line3DGpu, JointsHaveNoNotch)
{
    const Picture p = draw_line(ZIGZAG, 24.0f, rgb(0.0f, 0.0f, 1.0f));
    ASSERT_FALSE(p.rgba.empty());
    for (size_t i = 1; i + 1 < p.at.size(); ++i)
    {
        // Straight out of the turn, away from both neighbours.
        const Px a   = towards(p.at[i], p.at[i - 1], -1.0);
        const Px b   = towards(p.at[i], p.at[i + 1], -1.0);
        const Px mid = {(a.x + b.x) / 2.0, (a.y + b.y) / 2.0};
        const Px in  = towards(p.at[i], mid, 9.0);
        const Px out = towards(p.at[i], mid, 16.0);
        EXPECT_GT(p.ink(in.x, in.y), 100) << "joint " << i;
        EXPECT_LT(p.ink(out.x, out.y), 10) << "joint " << i;
    }
}

TEST(Line3DGpu, TranslucentJointsBlendOnce)
{
    const Picture p = draw_line(ZIGZAG, 24.0f, rgba(0.0f, 0.0f, 1.0f, 0.5f));
    ASSERT_FALSE(p.rgba.empty());
    const Px middle{(p.at[0].x + p.at[1].x) / 2.0, (p.at[0].y + p.at[1].y) / 2.0};
    ASSERT_GT(p.ink(middle.x, middle.y), 40);
    for (size_t i = 1; i + 1 < p.at.size(); ++i)
    {
        int worst = 0;
        for (int dy = -8; dy <= 8; ++dy)
            for (int dx = -8; dx <= 8; ++dx)
                if (dx * dx + dy * dy <= 64)
                    worst =
                        std::max(worst, p.diff(p.at[i].x + dx, p.at[i].y + dy, middle.x, middle.y));
        EXPECT_LE(worst, 4) << "joint " << i;
    }
}

// The dashes are counted in pixels along the whole line, whatever its samples.
TEST(Line3DGpu, DashesAreTheSameForFewAndManyPoints)
{
    const vec3 from{0.9, -0.8, -0.6};
    const vec3 to{-0.8, 0.9, 0.7};
    PlotStyle  dashed;
    dashed.line_style = LineStyle::Dashed;
    for (const size_t segments : {size_t{1}, size_t{3}, size_t{5000}})
    {
        SCOPED_TRACE(segments);
        std::vector<vec3> points;
        for (size_t i = 0; i <= segments; ++i)
            points.push_back(from + (to - from) * (double(i) / double(segments)));
        const Picture p = draw_line(points, 4.0f, rgb(0.0f, 0.0f, 1.0f), 0.0f, dashed);
        if (p.rgba.empty())
            GTEST_SKIP() << "No Vulkan device";
        // Dashes of 32 px and gaps of 16 px from the first point on.
        const Px     a   = p.at.front();
        const Px     b   = p.at.back();
        const double len = std::hypot(b.x - a.x, b.y - a.y);
        ASSERT_GT(len, 150.0);
        for (double at = 0.0; at + 48.0 < len; at += 48.0)
        {
            SCOPED_TRACE(at);
            for (const double px : {4.0, 16.0, 28.0})
                EXPECT_GT(p.ink(towards(a, b, at + px).x, towards(a, b, at + px).y), 150) << px;
            for (const double px : {37.0, 40.0, 43.0})
                EXPECT_LT(p.ink(towards(a, b, at + px).x, towards(a, b, at + px).y), 20) << px;
        }
    }
}

TEST(Line3DGpu, MarkersAndLoneSamplesAreDrawn)
{
    const Color blue = rgb(0.0f, 0.0f, 1.0f);
    PlotStyle   markers;
    markers.line_style   = LineStyle::None;
    markers.marker_style = MarkerStyle::FilledCircle;
    markers.marker_size  = 12.0f;
    const Picture dots   = draw_line(ZIGZAG, 3.0f, blue, 0.0f, markers);
    if (dots.rgba.empty())
        GTEST_SKIP() << "No Vulkan device";
    for (size_t i = 0; i < ZIGZAG.size(); ++i)
    {
        EXPECT_GT(dots.ink(dots.at[i].x, dots.at[i].y), 100) << i;
        EXPECT_GT(dots.ink(dots.at[i].x + 4.0, dots.at[i].y), 100) << i;
        if (i > 0)
        {
            EXPECT_LT(dots.ink((dots.at[i].x + dots.at[i - 1].x) / 2,
                               (dots.at[i].y + dots.at[i - 1].y) / 2),
                      20)
                << i;
        }
    }

    // Samples between two gaps, and at either end of the line beside one.
    const double            n = std::nan("");
    const std::vector<vec3> points{ZIGZAG[0], {n, n, n}, ZIGZAG[1], {n, n, n}, ZIGZAG[3]};
    for (const LineStyle style : {LineStyle::Solid, LineStyle::Dashed})
    {
        PlotStyle line;
        line.line_style = style;
        const Picture p = draw_line(points, 8.0f, blue, 0.0f, line);
        for (const size_t i : {size_t{0}, size_t{2}, size_t{4}})
            EXPECT_GT(p.ink(p.at[i].x, p.at[i].y), 150) << i;
    }
}
