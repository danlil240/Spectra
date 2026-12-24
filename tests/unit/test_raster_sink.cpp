// The picture an export embeds in place of a very large series: shapes land on
// the pixels they cover, in the colour and strength an SVG viewer gives them.

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <vector>

#include "io/raster_sink.hpp"

namespace spectra
{
namespace
{

using Rgba = std::array<int, 4>;

Rgba at(const RasterSink& sink, uint32_t x, uint32_t y)
{
    const std::vector<uint8_t> px = sink.pixels();
    const size_t               i  = (size_t{y} * sink.width() + x) * 4;
    return {px[i], px[i + 1], px[i + 2], px[i + 3]};
}

// How much of the picture is covered, in pixels.
double coverage(const RasterSink& sink)
{
    const std::vector<uint8_t> px  = sink.pixels();
    double                     sum = 0.0;
    for (size_t i = 3; i < px.size(); i += 4)
        sum += px[i] / 255.0;
    return sum;
}

VectorStyle filled(const Color& c, float opacity = 1.0f)
{
    VectorStyle s;
    s.fill         = VectorPaint::rgb(c);
    s.fill_opacity = opacity;
    return s;
}

VectorStyle stroked(const Color& c, float width)
{
    VectorStyle s;
    s.stroke       = VectorPaint::rgb(c);
    s.stroke_width = width;
    s.fill         = VectorPaint::none();
    return s;
}

const Color RED{1.0f, 0.0f, 0.0f, 1.0f};
const Color BLUE{0.0f, 0.0f, 1.0f, 1.0f};

}   // namespace

TEST(RasterSink, ARectangleCoversItsPixels)
{
    // The part of the figure from (100, 50), two pixels for each of its own.
    RasterSink sink(Rect{100.0f, 50.0f, 20.0f, 10.0f}, 2.0);
    ASSERT_EQ(sink.width(), 40u);
    ASSERT_EQ(sink.height(), 20u);
    sink.rect(0, 105.0, 52.0, 4.0, 3.0, 0.0, filled(RED));
    EXPECT_EQ(at(sink, 10, 4), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(at(sink, 17, 9), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(at(sink, 9, 4)[3], 0);
    EXPECT_EQ(at(sink, 18, 4)[3], 0);
    EXPECT_EQ(at(sink, 10, 3)[3], 0);
    EXPECT_EQ(at(sink, 10, 10)[3], 0);
    EXPECT_NEAR(coverage(sink), 48.0, 1e-6);
}

TEST(RasterSink, EdgesAreSmooth)
{
    RasterSink sink(Rect{0.0f, 0.0f, 100.0f, 100.0f}, 1.0);
    sink.circle(0, 50.0, 50.0, 30.0, filled(RED));
    EXPECT_NEAR(coverage(sink), 3.14159265 * 900.0, 10.0);

    // Half a pixel wide: half as strong, not twice as wide.
    RasterSink thin(Rect{0.0f, 0.0f, 100.0f, 100.0f}, 1.0);
    thin.line(0, 10.0, 50.5, 90.0, 50.5, stroked(RED, 0.5f));
    EXPECT_NEAR(coverage(thin), 40.0, 2.0);
}

TEST(RasterSink, AStrokeHasItsWidthAndOneStrength)
{
    RasterSink  sink(Rect{0.0f, 0.0f, 100.0f, 100.0f}, 1.0);
    VectorStyle s    = stroked(RED, 4.0f);
    s.stroke_opacity = 0.5f;
    // Crosses itself: SVG paints a stroke once.
    sink.path(0, "M10,50L90,50L50,50L50,10L50,90", s);
    EXPECT_NEAR(at(sink, 30, 50)[3], 128, 1);
    EXPECT_NEAR(at(sink, 50, 50)[3], 128, 1);
    EXPECT_EQ(at(sink, 30, 53)[3], 0);
}

TEST(RasterSink, DashesLeaveGaps)
{
    RasterSink  sink(Rect{0.0f, 0.0f, 100.0f, 10.0f}, 1.0);
    VectorStyle s = stroked(RED, 2.0f);
    s.dash        = {10.0f, 5.0f};
    sink.path(0, "M0,5L100,5", s);
    EXPECT_EQ(at(sink, 5, 5)[3], 255);
    EXPECT_EQ(at(sink, 12, 5)[3], 0);
    EXPECT_EQ(at(sink, 20, 5)[3], 255);
}

TEST(RasterSink, TranslucentShapesAddUp)
{
    RasterSink sink(Rect{0.0f, 0.0f, 10.0f, 10.0f}, 1.0);
    sink.rect(0, 0.0, 0.0, 10.0, 10.0, 0.0, filled(RED, 0.5f));
    sink.rect(0, 5.0, 0.0, 5.0, 10.0, 0.0, filled(BLUE, 0.5f));
    EXPECT_NEAR(at(sink, 2, 5)[3], 128, 1);
    const Rgba both = at(sink, 7, 5);
    EXPECT_NEAR(both[3], 191, 1);
    EXPECT_NEAR(both[0], 85, 1);
    EXPECT_NEAR(both[2], 170, 1);
}

TEST(RasterSink, GroupsPassOnTheirStyleAndClip)
{
    RasterSink  sink(Rect{0.0f, 0.0f, 20.0f, 20.0f}, 1.0);
    VectorGroup g;
    g.style = filled(BLUE);
    g.clip  = sink.define_clip_rect(5.0, 5.0, 10.0, 10.0);
    sink.begin_group(g);
    sink.rect(0, 0.0, 0.0, 20.0, 20.0, 0.0, VectorStyle{});
    sink.end_group();
    EXPECT_EQ(at(sink, 10, 10), (Rgba{0, 0, 255, 255}));
    EXPECT_NEAR(coverage(sink), 100.0, 1e-6);
}

TEST(RasterSink, AGradientFades)
{
    RasterSink  sink(Rect{0.0f, 0.0f, 10.0f, 100.0f}, 1.0);
    VectorStyle s;
    s.fill = VectorPaint::gradient_ref(
        sink.define_linear_gradient(0.0, 0.0, 0.0, 100.0, RED, 1.0f, 0.0f));
    sink.path(0, "M0,0L10,0L10,100L0,100Z", s);
    EXPECT_NEAR(at(sink, 5, 0)[3], 254, 2);
    EXPECT_NEAR(at(sink, 5, 50)[3], 127, 2);
    EXPECT_NEAR(at(sink, 5, 99)[3], 1, 2);
    EXPECT_EQ(at(sink, 5, 50)[0], 255);
}

TEST(RasterSink, MarkersTakeTheirGroupsColor)
{
    RasterSink sink(Rect{0.0f, 0.0f, 40.0f, 20.0f}, 2.0);
    MarkerPart dot;
    dot.kind   = MarkerPart::Kind::Circle;
    dot.radius = 3.0f;
    dot.filled = true;
    sink.define_marker(4, std::span<const MarkerPart>(&dot, 1));
    VectorGroup g;
    g.style.color        = BLUE;
    g.style.fill_opacity = 0.5f;
    sink.begin_group(g);
    sink.use_marker(0, 4, 10.25, 10.25, VectorStyle{});
    VectorStyle own;
    own.color = RED;
    sink.use_marker(0, 4, 30.25, 10.25, own);
    // Outside the picture: nothing, and no fault.
    sink.use_marker(0, 4, -100.0, 10.0, own);
    sink.use_marker(0, 4, 1e300, std::nan(""), own);
    sink.end_group();
    EXPECT_NEAR(at(sink, 20, 20)[3], 128, 1);
    EXPECT_EQ(at(sink, 20, 20)[2], 255);
    EXPECT_EQ(at(sink, 60, 20)[0], 255);
    EXPECT_NEAR(coverage(sink), 2.0 * 0.5 * 3.14159265 * 36.0, 3.0);
}

TEST(RasterSink, CellsSideBySideHaveNoSeam)
{
    RasterSink  sink(Rect{0.0f, 0.0f, 10.0f, 10.0f}, 1.0);
    VectorStyle s = filled(RED);
    s.crisp_edges = true;
    for (int i = 0; i < 30; ++i)
        sink.rect(0, i / 3.0, 0.0, 1.0 / 3.0, 10.0, 0.0, s);
    EXPECT_NEAR(coverage(sink), 100.0, 1e-6);
}

}   // namespace spectra
