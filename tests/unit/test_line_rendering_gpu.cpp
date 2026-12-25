// Rendered 2D line joins and dash continuity (line.vert / line.frag).
//
// Headless exports (lavapipe in CI) measured on the PNG:
//   * a 3000-point dashed straight line keeps a constant dash period from the
//     first to the last vertex (the dash phase is precomputed per vertex);
//   * a translucent thick polyline is blended exactly once at its vertices
//     (no darker overlap where segment quads meet);
//   * an opaque thick polyline has a round join (no V-notch) at a sharp turn;
//   * the edge of a line is as sharp in an export at twice the size;
//   * a segment whose ends are far outside the view stays on its line;
//   * a sample between two gaps is a dot as wide as the line.

#include <gtest/gtest.h>

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "stb_image.h"

namespace fs = std::filesystem;

namespace
{

constexpr uint32_t kW = 800;
constexpr uint32_t kH = 400;

struct Image
{
    int                  w = 0;
    int                  h = 0;
    std::vector<uint8_t> rgba;

    const uint8_t* px(int x, int y) const { return &rgba[(static_cast<size_t>(y) * w + x) * 4]; }
    // Largest per-channel difference between two pixels.
    int diff(int x0, int y0, int x1, int y1) const
    {
        const uint8_t* a = px(x0, y0);
        const uint8_t* b = px(x1, y1);
        int            d = 0;
        for (int c = 0; c < 3; ++c)
            d = std::max(d, std::abs(int(a[c]) - int(b[c])));
        return d;
    }
};

bool load(const fs::path& p, Image& img)
{
    int      ch   = 0;
    stbi_uc* data = stbi_load(p.string().c_str(), &img.w, &img.h, &ch, 4);
    if (!data)
        return false;
    img.rgba.assign(data, data + static_cast<size_t>(img.w) * img.h * 4);
    stbi_image_free(data);
    return true;
}

fs::path out_dir()
{
    const char* env = std::getenv("SPECTRA_LINE_TEST_DIR");
    fs::path    dir = env && *env ? fs::path(env) : fs::temp_directory_path() / "spectra_line_gpu";
    fs::create_directories(dir);
    return dir;
}

// Render one figure filled by `fill` (unit data limits, no grid) and return
// its PNG plus the plot viewport.
template <typename Fill>
bool render(const std::string& name, Fill fill, Image& img, spectra::Rect& vp, uint32_t scale = 1)
{
    const fs::path path = out_dir() / name;
    {
        spectra::App app({.headless = true, .socket_path = ""});
        auto&        fig = app.figure({.width = kW, .height = kH});
        auto&        ax  = fig.subplot(1, 1, 1);
        ax.xlim(0.0, 1.0);
        ax.ylim(0.0, 1.0);
        ax.grid(false);
        fill(ax);
        fig.save_png(path.string(), {.width = kW * scale, .height = kH * scale, .theme = "light"});
        app.run();
        fig.compute_layout();
        vp = fig.axes()[0]->viewport();
    }
    return load(path, img);
}

int to_px_x(const spectra::Rect& vp, double x)
{
    return static_cast<int>(std::lround(vp.x + x * vp.w - 0.5));
}
int to_px_y(const spectra::Rect& vp, double y)
{
    return static_cast<int>(std::lround(vp.y + (1.0 - y) * vp.h - 0.5));
}

}   // namespace

// 3000 collinear points, dashed: every dash period along the row through the
// line must equal the pattern length (12 x width), including far beyond the
// first 512 vertices.
TEST(LineRenderingGpu, LongDashedLineKeepsConstantPeriod)
{
    constexpr float  kWidth = 2.0f;
    constexpr size_t kN     = 3000;
    Image            img;
    spectra::Rect    vp{};
    ASSERT_TRUE(render(
        "dash_period.png",
        [&](spectra::Axes& ax)
        {
            std::vector<float> x(kN), y(kN, 0.5f);
            for (size_t i = 0; i < kN; ++i)
                x[i] = 0.02f + 0.96f * static_cast<float>(i) / static_cast<float>(kN - 1);
            ax.plot(x, y, "--").width(kWidth);
        },
        img,
        vp));
    ASSERT_GT(vp.w, 400.0f);

    const int row = to_px_y(vp, 0.5);
    const int bgy = to_px_y(vp, 0.8);
    const int x0  = to_px_x(vp, 0.05);
    const int x1  = to_px_x(vp, 0.95);
    ASSERT_LT(x1, img.w);

    // Ink: clearly different from the canvas just above the line.
    std::vector<bool> ink;
    for (int x = x0; x <= x1; ++x)
        ink.push_back(img.diff(x, row, x, bgy) > 60);

    std::vector<int> rising;
    for (size_t i = 1; i < ink.size(); ++i)
        if (ink[i] && !ink[i - 1])
            rising.push_back(static_cast<int>(i));

    const double period = 12.0 * kWidth;
    const double span   = static_cast<double>(x1 - x0);
    ASSERT_GE(rising.size(), static_cast<size_t>(span / period) - 2);
    for (size_t i = 1; i < rising.size(); ++i)
        EXPECT_NEAR(rising[i] - rising[i - 1], period, 1.5)
            << "dash " << i << " at x=" << rising[i];
}

// A translucent 24 px polyline: the pixels around each interior vertex have
// the same colour as the middle of a segment (blended once, not twice).
TEST(LineRenderingGpu, TranslucentJoinsBlendOnce)
{
    const std::vector<float> x = {0.1f, 0.3f, 0.5f, 0.7f, 0.9f};
    const std::vector<float> y = {0.25f, 0.75f, 0.3f, 0.75f, 0.25f};
    Image                    img;
    spectra::Rect            vp{};
    ASSERT_TRUE(render(
        "translucent_join.png",
        [&](spectra::Axes& ax)
        { ax.line(x, y).width(24.0f).color(spectra::rgba(0.8f, 0.1f, 0.1f, 0.5f)); },
        img,
        vp));

    // Reference: middle of the first segment.
    const int rx = to_px_x(vp, 0.2);
    const int ry = to_px_y(vp, 0.5);
    // Sanity: the reference pixel is inked.
    ASSERT_GT(img.diff(rx, ry, to_px_x(vp, 0.2), to_px_y(vp, 0.95)), 40);

    for (size_t v = 1; v + 1 < x.size(); ++v)
    {
        const int cx    = to_px_x(vp, x[v]);
        const int cy    = to_px_y(vp, y[v]);
        int       worst = 0;
        for (int dy = -8; dy <= 8; ++dy)
            for (int dx = -8; dx <= 8; ++dx)
                if (dx * dx + dy * dy <= 64)
                    worst = std::max(worst, img.diff(cx + dx, cy + dy, rx, ry));
        EXPECT_LE(worst, 4) << "vertex " << v;
    }
}

// An opaque 24 px polyline with a sharp peak: the outer side of the join is
// filled (round join), where separate segment quads would leave a notch.
TEST(LineRenderingGpu, SharpTurnHasRoundJoin)
{
    const std::vector<float> x = {0.35f, 0.5f, 0.65f};
    const std::vector<float> y = {0.2f, 0.7f, 0.2f};
    Image                    img;
    spectra::Rect            vp{};
    ASSERT_TRUE(render(
        "round_join.png",
        [&](spectra::Axes& ax)
        { ax.line(x, y).width(24.0f).color(spectra::rgb(0.1f, 0.2f, 0.8f)); },
        img,
        vp));

    const int cx = to_px_x(vp, 0.5);
    const int cy = to_px_y(vp, 0.7);
    const int bx = to_px_x(vp, 0.5);
    const int by = to_px_y(vp, 0.95);   // canvas above the peak
    // 8 px straight above the vertex: inside the round join (radius 12).
    EXPECT_GT(img.diff(cx, cy - 8, bx, by), 100);
    // 16 px above: outside the line.
    EXPECT_LT(img.diff(cx, cy - 16, bx, by), 10);
    // Free ends get round caps: 8 px beyond the first point along the
    // segment direction is still inked, 16 px beyond is not.
    const double dxp = (x[1] - x[0]) * vp.w;
    const double dyp = -(y[1] - y[0]) * vp.h;
    const double len = std::hypot(dxp, dyp);
    const int    sx  = to_px_x(vp, x[0]);
    const int    sy  = to_px_y(vp, y[0]);
    auto         at  = [&](double d, int& px, int& py)
    {
        px = static_cast<int>(std::lround(sx - dxp / len * d));
        py = static_cast<int>(std::lround(sy - dyp / len * d));
    };
    int px = 0, py = 0;
    at(8.0, px, py);
    EXPECT_GT(img.diff(px, py, bx, by), 100);
    at(16.0, px, py);
    EXPECT_LT(img.diff(px, py, bx, by), 10);
}

// The soft edge is one pixel of the image, also when each pixel of the figure
// is drawn with two.
TEST(LineRenderingGpu, EdgesStaySharpInALargerExport)
{
    for (const uint32_t scale : {1u, 2u})
    {
        Image         img;
        spectra::Rect vp{};
        ASSERT_TRUE(render(
            "sharp_edge.png",
            [&](spectra::Axes& ax)
            {
                ax.line(std::vector<float>{0.1f, 0.9f}, std::vector<float>{0.5f, 0.5f})
                    .width(12.0f)
                    .color(spectra::rgb(0.0f, 0.0f, 0.0f));
            },
            img,
            vp,
            scale));
        const int s      = static_cast<int>(scale);
        const int x      = to_px_x(vp, 0.5) * s;
        const int middle = to_px_y(vp, 0.5) * s;
        const int canvas = middle - 20 * s;
        const int full   = img.diff(x, middle, x, canvas);
        ASSERT_GT(full, 200);
        int soft = 0;
        for (int y = canvas; y < middle; ++y)
        {
            const int ink = img.diff(x, y, x, canvas);
            soft += ink > 0 && ink < full;
        }
        EXPECT_LE(soft, 1) << "scale " << scale;
    }
}

// Two samples 1000 apart in a view 2 wide: the ends of the segment are 10^5 px
// away, but what is in view must still go through the data's straight line.
TEST(LineRenderingGpu, FarZoomedSegmentStaysOnItsLine)
{
    struct View
    {
        const char* name;
        double      x0, x1, y0, y1;
    };
    for (const View& v : {View{"zoom_both.png", 199.0, 201.0, 99.5, 100.5},
                          View{"zoom_near_end.png", 989.0, 991.0, 494.5, 495.5},
                          View{"zoom_x.png", 199.0, 201.0, 0.0, 200.0}})
    {
        SCOPED_TRACE(v.name);
        Image         img;
        spectra::Rect vp{};
        ASSERT_TRUE(render(
            v.name,
            [&](spectra::Axes& ax)
            {
                const std::vector<float> x = {0.0f, 1000.0f};
                const std::vector<float> y = {0.0f, 500.0f};
                ax.line(x, y).width(4.0f).color(spectra::rgb(0.1f, 0.2f, 0.8f));
                ax.xlim(v.x0, v.x1);
                ax.ylim(v.y0, v.y1);
            },
            img,
            vp));
        for (const double at : {0.1, 0.3, 0.5, 0.7, 0.9})
        {
            const double x  = v.x0 + at * (v.x1 - v.x0);
            const int    px = to_px_x(vp, at);
            const int    py = to_px_y(vp, (0.5 * x - v.y0) / (v.y1 - v.y0));
            const int    bg = py > vp.y + vp.h / 2 ? py - 60 : py + 60;
            EXPECT_GT(img.diff(px, py, px, bg), 100) << "no line at x=" << x;
            EXPECT_LT(img.diff(px, py - 12, px, bg), 10) << "line too high at x=" << x;
            EXPECT_LT(img.diff(px, py + 12, px, bg), 10) << "line too low at x=" << x;
        }
    }
}

// The dashes count from the first point, however far outside the view it is.
TEST(LineRenderingGpu, FarZoomedDashesCountFromTheFirstPoint)
{
    constexpr float kWidth = 2.0f;
    Image           img;
    spectra::Rect   vp{};
    ASSERT_TRUE(render(
        "zoom_dash.png",
        [&](spectra::Axes& ax)
        {
            const std::vector<float> x = {0.0f, 1000.0f};
            const std::vector<float> y = {0.5f, 0.5f};
            ax.plot(x, y, "--").width(kWidth);
            ax.xlim(199.0, 201.0);
        },
        img,
        vp));
    const int    row    = to_px_y(vp, 0.5);
    const int    bgy    = to_px_y(vp, 0.8);
    const double period = 12.0 * kWidth;
    const double start  = vp.x - 199.0 * vp.w / 2.0;   // px of the first point
    int          inked = 0, gaps = 0;
    for (int x = to_px_x(vp, 0.05); x < to_px_x(vp, 0.95); ++x)
    {
        const double phase = std::fmod(x + 0.5 - start, period);
        const bool   ink   = img.diff(x, row, x, bgy) > 60;
        if (phase > 3.0 && phase < 0.5 * period)
            inked += ink ? 1 : -1000;
        else if (phase > period - 4.0 && phase < period - 3.0)
            gaps += ink ? -1000 : 1;
    }
    EXPECT_GT(inked, 100);
    EXPECT_GT(gaps, 10);
}

// A reference line has no ends to count its dashes from.
TEST(LineRenderingGpu, DashesOfAReferenceLineAreEven)
{
    constexpr float kWidth = 2.0f;
    Image           img;
    spectra::Rect   vp{};
    ASSERT_TRUE(render(
        "reference_dash.png",
        [&](spectra::Axes& ax) { ax.hline(0.5, "--").color(spectra::colors::black).width(kWidth); },
        img,
        vp));
    const int        row = to_px_y(vp, 0.5);
    const int        bgy = to_px_y(vp, 0.8);
    std::vector<int> edges;   // where a dash starts or ends
    bool             ink = false;
    for (int x = to_px_x(vp, 0.05); x < to_px_x(vp, 0.95); ++x)
        if (const bool now = img.diff(x, row, x, bgy) > 200; now != ink)
        {
            ink = now;
            edges.push_back(x);
        }
    const double period = 12.0 * kWidth;
    ASSERT_GT(edges.size(), 2.0 * 0.9 * vp.w / period - 3.0);
    for (size_t i = 3; i < edges.size(); ++i)
        EXPECT_NEAR(edges[i] - edges[i - 2], period, 1.5) << "at x=" << edges[i];
}

// Zoomed into a long line only the points near the view are uploaded.  The
// picture is the same as with all of them.
TEST(LineRenderingGpu, LongLineLooksTheSameWithPartOfItsPoints)
{
    std::vector<float> x(200'000);
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = std::sin(static_cast<float>(i) * 0.05f);
    }
    for (const double from : {0.0, 100'000.0, 199'400.0})
    {
        SCOPED_TRACE(from);
        Image      img[2];
        const auto draw = [&](spectra::DenseLineMode mode, Image& out)
        {
            spectra::Rect vp{};
            return render(
                "long_line.png",
                [&](spectra::Axes& ax)
                {
                    ax.line(x, y).width(3.0f).dense_mode(mode);
                    ax.xlim(from, from + 600.0);
                    ax.ylim(-1.2, 1.2);
                },
                out,
                vp);
        };
        ASSERT_TRUE(draw(spectra::DenseLineMode::Auto, img[0]));
        ASSERT_TRUE(draw(spectra::DenseLineMode::Exact, img[1]));
        EXPECT_TRUE(img[0].rgba == img[1].rgba);
    }
}

// Samples between two gaps have no segment.  They were not drawn at all, so a
// column with values in every other row of a file gave an empty plot.
TEST(LineRenderingGpu, SampleBetweenTwoGapsIsADot)
{
    const float              gap = std::nanf("");
    const std::vector<float> x   = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f};
    const std::vector<float> y   = {0.5f, gap, 0.7f, gap, 0.2f, 0.2f, gap, gap, 0.6f};
    for (const auto style : {spectra::LineStyle::Solid, spectra::LineStyle::Dashed})
    {
        for (const float alpha : {1.0f, 0.5f})
        {
            SCOPED_TRACE(alpha);
            Image         img;
            spectra::Rect vp{};
            ASSERT_TRUE(render(
                "lone_samples.png",
                [&](spectra::Axes& ax) {
                    ax.line(x, y).width(12.0f).line_style(style).color(
                        spectra::rgba(0.0f, 0.0f, 0.0f, alpha));
                },
                img,
                vp));
            const int bx   = to_px_x(vp, 0.15);
            const int by   = to_px_y(vp, 0.9);
            const int full = img.diff(to_px_x(vp, 0.51), to_px_y(vp, 0.2), bx, by);
            ASSERT_GT(full, 100);
            for (const size_t i : {size_t{0}, size_t{2}, size_t{8}})
            {
                const int px = to_px_x(vp, x[i]);
                const int py = to_px_y(vp, y[i]);
                for (const auto& [dx, dy] : {std::pair{0, 0}, {4, 0}, {-4, 0}, {0, 4}, {0, -4}})
                {
                    EXPECT_NEAR(img.diff(px + dx, py + dy, bx, by), full, 4) << "sample " << i;
                }
                for (const auto& [dx, dy] : {std::pair{9, 0}, {-9, 0}, {0, 9}, {0, -9}, {6, 6}})
                {
                    EXPECT_LT(img.diff(px + dx, py + dy, bx, by), 10) << "sample " << i;
                }
            }
        }
    }
}
