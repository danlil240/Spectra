// test_draw_list.cpp - the recorded draw list replays a DrawSink session
// exactly: same call sequence, same values (after the handle mapping), and it
// owns the strings, points and pixels it recorded.

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <sstream>
#include <span>
#include <string>
#include <vector>

#include "draw/data_map.hpp"
#include "draw/draw_list.hpp"

namespace spectra
{
namespace
{

// A DrawSink that logs every call as one line, so two sinks that see the same
// sequence produce identical logs.  Its definition handles start at 7 (clips)
// and 3 (gradients), so the recorder's handle mapping is visible in the logs.
class FakeSink final : public DrawSink
{
   public:
    std::string log;

   private:
    std::ostringstream os;
    int                next_clip = 7;
    int                next_grad = 3;

    void flush()
    {
        log += os.str();
        os.str("");
    }

    static void paint(std::ostringstream& o, const char* name, const VectorPaint& p)
    {
        o << " " << name << "=" << static_cast<int>(p.kind) << ":" << p.gradient;
    }

    void style(const VectorStyle& s)
    {
        os << " cls=" << s.cls;
        paint(os, "fill", s.fill);
        paint(os, "stroke", s.stroke);
    }

    static void points(std::ostringstream& o, std::span<const VectorPoint> pts)
    {
        o << " pts=";
        for (size_t i = 0; i < pts.size(); ++i)
            o << (i ? ";" : "") << pts[i].x << "," << pts[i].y;
    }

    static void put_color(std::ostringstream& o, const Color& c)
    {
        o << c.r << "," << c.g << "," << c.b << "," << c.a;
    }

    static void hex(std::ostringstream& o, std::span<const uint8_t> rgba)
    {
        static const char digits[] = "0123456789abcdef";
        o << " rgba=";
        for (const uint8_t b : rgba)
            o << digits[b >> 4] << digits[b & 15];
    }

   public:
    int define_clip_rect(double x, double y, double w, double h) override
    {
        const int handle = next_clip++;
        os << "clip " << x << " " << y << " " << w << " " << h << " -> " << handle << "\n";
        flush();
        return handle;
    }

    int define_linear_gradient(double       x1,
                               double       y1,
                               double       x2,
                               double       y2,
                               const Color& color,
                               float        a0,
                               float        a1) override
    {
        const int handle = next_grad++;
        os << "grad " << x1 << " " << y1 << " " << x2 << " " << y2 << " ";
        put_color(os, color);
        os << " " << a0 << " " << a1 << " -> " << handle << "\n";
        flush();
        return handle;
    }

    void define_marker(int id, std::span<const MarkerPart> parts) override
    {
        os << "marker id=" << id << " n=" << parts.size();
        for (const MarkerPart& p : parts)
        {
            os << " part kind=" << static_cast<int>(p.kind) << " filled=" << p.filled
               << " r=" << p.radius << " sw=" << p.stroke_width;
            points(os, p.points);
            os << " d=" << p.d << " rim=" << p.rim << " rimw=" << p.rim_white
               << " rimop=" << p.rim_opacity;
        }
        os << "\n";
        flush();
    }

    void begin_group(const VectorGroup& g) override
    {
        os << "group indent=" << g.indent << " clip=" << g.clip << " dtype=" << g.data_type
           << " tip=" << (g.tooltip ? *g.tooltip : std::string_view("-"));
        style(g.style);
        os << "\n";
        flush();
    }

    void end_group() override
    {
        os << "end\n";
        flush();
    }

    void path(int indent, std::string_view d, const VectorStyle& s) override
    {
        os << "path " << indent << " d=" << d;
        style(s);
        os << "\n";
        flush();
    }

    void line(int indent, double x1, double y1, double x2, double y2, const VectorStyle& s) override
    {
        os << "line " << indent << " " << x1 << " " << y1 << " " << x2 << " " << y2;
        style(s);
        os << "\n";
        flush();
    }

    void polygon(int indent, std::span<const VectorPoint> pts, const VectorStyle& s) override
    {
        os << "polygon " << indent << " n=" << pts.size();
        points(os, pts);
        style(s);
        os << "\n";
        flush();
    }

    void circle(int indent, double cx, double cy, double r, const VectorStyle& s) override
    {
        os << "circle " << indent << " " << cx << " " << cy << " " << r;
        style(s);
        os << "\n";
        flush();
    }

    void rect(int indent, double x, double y, double w, double h, double rx, const VectorStyle& s)
        override
    {
        os << "rect " << indent << " " << x << " " << y << " " << w << " " << h << " " << rx;
        style(s);
        os << "\n";
        flush();
    }

    void use_marker(int indent, int marker, double x, double y, const VectorStyle& s) override
    {
        os << "use_marker " << indent << " marker=" << marker << " " << x << " " << y;
        style(s);
        os << "\n";
        flush();
    }

    void image(int                      indent,
               double                   x,
               double                   y,
               double                   w,
               double                   h,
               std::span<const uint8_t> rgba,
               uint32_t                 px_w,
               uint32_t                 px_h,
               bool                     pixelated,
               float                    opacity,
               std::string_view         cls) override
    {
        os << "image " << indent << " " << x << " " << y << " " << w << " " << h << " " << px_w
           << " " << px_h << " pix=" << pixelated << " op=" << opacity << " cls=" << cls;
        hex(os, rgba);
        os << "\n";
        flush();
    }

    void text(const VectorText& t) override
    {
        os << "text indent=" << t.indent << " txt=" << t.text << " x=" << t.x << " y=" << t.y
           << " font=" << t.font_px << " color=";
        put_color(os, t.color);
        os << " anchor=" << static_cast<int>(t.anchor) << " cls=" << t.cls
           << " med=" << t.medium_weight << " rot=" << t.rotated << " deg=" << t.rot_deg
           << " rx=" << t.rot_x << " ry=" << t.rot_y << " halo=" << t.halo << " hcolor=";
        put_color(os, t.halo_color);
        os << " hwidth=" << t.halo_width << "\n";
        flush();
    }

    void note_skipped_series(std::string_view type_name,
                             std::string_view label,
                             std::string_view reason) override
    {
        os << "skipped " << type_name << " " << label << " " << reason << "\n";
        flush();
    }

    const char* format_name() const override { return "fake"; }
};

// The call sequence every test drives: 2 clip rects, 1 gradient, define_marker,
// nested groups using the clip handles, one element per kind (text with
// rotation and halo), a style whose fill is a gradient, note_skipped_series.
// 18 calls in total.
constexpr size_t drive_calls = 18;

void drive(DrawSink& w)
{
    const int clip0 = w.define_clip_rect(0, 0, 100, 50);
    const int clip1 = w.define_clip_rect(10, 10, 20, 20);
    const int grad  = w.define_linear_gradient(0, 0, 1, 1, rgb(1.0f, 0.0f, 0.0f), 1.0f, 0.0f);

    std::vector<MarkerPart> parts(2);
    parts[0].kind   = MarkerPart::Kind::Circle;
    parts[0].radius = 3.0f;
    parts[1].kind   = MarkerPart::Kind::Path;
    parts[1].filled = false;
    parts[1].d      = "M-1 0L1 0";
    w.define_marker(5, parts);

    VectorGroup outer;
    outer.indent    = 0;
    outer.clip      = clip0;
    outer.data_type = "axes";
    outer.style.cls = "axes";
    w.begin_group(outer);

    VectorGroup inner;
    inner.indent    = 2;
    inner.clip      = clip1;
    inner.style.cls = "grid";
    inner.tooltip   = std::string_view("hover");
    w.begin_group(inner);

    VectorStyle s;
    s.cls          = "line";
    s.stroke       = VectorPaint::rgb(rgb(0.0f, 0.0f, 1.0f));
    s.stroke_width = 1.5f;
    w.path(4, "M0 0L1 1", s);

    s.cls = "axis";
    w.line(4, 0, 0, 10, 10, s);

    std::vector<VectorPoint> pts = {VectorPoint{0, 0}, VectorPoint{1, 0}, VectorPoint{1, 1}};
    w.polygon(4, pts, s);

    w.circle(4, 5, 5, 2, s);
    w.rect(4, 1, 2, 3, 4, 0.5, s);

    VectorStyle ms = s;
    ms.cls         = "marker";
    w.use_marker(4, 5, 7, 8, ms);

    VectorStyle gs = s;
    gs.cls         = "area";
    gs.fill        = VectorPaint::gradient_ref(grad);
    w.path(4, "M0 0L2 2", gs);

    std::vector<uint8_t> rgba = {255, 0, 0, 255, 0, 255, 0, 128};
    w.image(4, 0, 0, 2, 2, rgba, 2, 2, true, 0.5f, "raster");

    VectorText t;
    t.text       = "hello";
    t.x          = 3;
    t.y          = 4;
    t.font_px    = 12.0f;
    t.color      = rgb(0.0f, 0.0f, 0.0f);
    t.rotated    = true;
    t.rot_deg    = 30.0;
    t.rot_x      = 3.0;
    t.rot_y      = 4.0;
    t.halo       = true;
    t.halo_color = rgb(1.0f, 1.0f, 1.0f);
    t.halo_width = 2.0f;
    w.text(t);

    w.end_group();
    w.end_group();

    w.note_skipped_series("plotly", "series 1", "unsupported");
}

void drive_markers(DrawSink& w)
{
    VectorStyle s;
    for (int i = 0; i < 1000; ++i)
        w.use_marker(4, 5, i, i * 2, s);
    VectorStyle s2 = s;
    s2.cls         = "colored";
    w.use_marker(4, 5, 1000, 2000, s2);
    for (int i = 0; i < 10; ++i)
        w.use_marker(4, 5, 1000 + i, 2000 + i, s);
}

void drive_alt(DrawSink& w)
{
    VectorStyle a;
    a.cls         = "A";
    VectorStyle b = a;
    b.cls         = "B";
    w.circle(0, 0, 0, 1, a);
    w.circle(0, 1, 1, 1, b);
    w.circle(0, 2, 2, 1, a);
    w.circle(0, 3, 3, 1, b);
}

}   // namespace

TEST(DrawList, RecordReplayMatchesDirect)
{
    FakeSink a;
    drive(a);

    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        drive(rec);
    }

    FakeSink b;
    list.replay(b);
    EXPECT_EQ(a.log, b.log);
}

TEST(DrawList, OwnsItsStrings)
{
    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        std::string      d  = "M0 0L1 1";
        std::string      tx = "original text";
        VectorStyle      s;
        s.cls = "area";
        rec.path(4, d, s);
        VectorText t;
        t.text = tx;
        rec.text(t);
        // The callers' storage dies here; the list must keep the text.
        d.assign("clobbered-path");
        tx.assign("clobbered-text");
    }
    FakeSink b;
    list.replay(b);
    EXPECT_NE(b.log.find("M0 0L1 1"), std::string::npos);
    EXPECT_NE(b.log.find("original text"), std::string::npos);
    EXPECT_EQ(b.log.find("clobbered"), std::string::npos);
}

TEST(DrawList, ReplayTwice)
{
    DrawList list;
    {
        DrawListRecorder rec(list, "PDF");
        drive(rec);
    }

    FakeSink b1;
    FakeSink b2;
    list.replay(b1);
    list.replay(b2);
    EXPECT_EQ(b1.log, b2.log);
    EXPECT_EQ(list.size(), drive_calls);
    EXPECT_GT(list.bytes(), 0u);

    list.clear();
    EXPECT_TRUE(list.empty());
    EXPECT_EQ(list.size(), 0u);
}

TEST(DrawList, FormatName)
{
    DrawList         list;
    DrawListRecorder svg(list, "SVG");
    DrawListRecorder pdf(list, "PDF");
    EXPECT_STREQ(svg.format_name(), "SVG");
    EXPECT_STREQ(pdf.format_name(), "PDF");
}

TEST(DrawList, DedupesNamesButKeepsEmptyAndDistinct)
{
    // 1000 circles sharing one class name must not pay for 1000 arena strings:
    // the dedup run's bytes() stays far below a run with 1000 distinct names.
    DrawList dedup;
    {
        DrawListRecorder rec(dedup, "SVG");
        for (int i = 0; i < 1000; ++i)
        {
            VectorStyle s;
            s.cls = "grid-line";
            rec.circle(4, i, i, 2, s);
        }
    }
    DrawList distinct;
    {
        DrawListRecorder rec(distinct, "SVG");
        for (int i = 0; i < 1000; ++i)
        {
            // Longer than the small-string optimisation: each gets its own arena string.
            const std::string name = "grid-line-" + std::to_string(i) + "-unique";
            VectorStyle       s;
            s.cls = name;
            rec.circle(4, i, i, 2, s);
        }
    }
    EXPECT_LT(dedup.bytes() + 1000u * 16u, distinct.bytes());

    // An empty name stays an empty view (no arena entry); distinct names stay distinct.
    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        VectorStyle      s;   // cls stays empty
        rec.circle(0, 1, 2, 3, s);
        s.cls = "alpha";
        rec.circle(0, 4, 5, 6, s);
        s.cls = "beta";
        rec.circle(0, 7, 8, 9, s);
        s.cls = "alpha";
        rec.circle(0, 10, 11, 12, s);
    }
    FakeSink b;
    list.replay(b);
    // Empty class: nothing between "cls=" and the next logged field.
    EXPECT_NE(b.log.find("cls= fill="), std::string::npos);
    auto count = [](const std::string& hay, const std::string& needle)
    {
        size_t n = 0;
        for (size_t p = hay.find(needle); p != std::string::npos;
             p        = hay.find(needle, p + needle.size()))
            ++n;
        return n;
    };
    EXPECT_EQ(count(b.log, "cls=alpha"), 2u);
    EXPECT_EQ(count(b.log, "cls=beta"), 1u);
}

TEST(DrawList, PolygonPointsSurviveManyPolygons)
{
    // 1000 polygons with different point counts share one pool; every replay
    // must slice its own points out of it.
    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        for (int i = 0; i < 1000; ++i)
        {
            const int                n = (i % 7) + 1;
            std::vector<VectorPoint> pts;
            pts.reserve(static_cast<size_t>(n));
            for (int j = 0; j < n; ++j)
                pts.push_back(VectorPoint{static_cast<double>(j), static_cast<double>(i)});
            VectorStyle s;
            s.cls = "poly";
            rec.polygon(0, pts, s);
        }
    }
    EXPECT_EQ(list.size(), 1000u);

    FakeSink b;
    list.replay(b);
    size_t polygons = 0;
    for (size_t p = b.log.find("polygon "); p != std::string::npos;
         p        = b.log.find("polygon ", p + 1))
        ++polygons;
    EXPECT_EQ(polygons, 1000u);
    // Spot-check slices: i points are (0..n-1, i), n = i % 7 + 1.
    EXPECT_NE(b.log.find("pts=0,0"), std::string::npos);                       // i=0, n=1
    EXPECT_NE(b.log.find("pts=0,500;1,500;2,500;3,500"), std::string::npos);   // i=500, n=4
    EXPECT_NE(b.log.find("pts=0,999;1,999;2,999;3,999;4,999;5,999"),
              std::string::npos);   // i=999, n=6
}

TEST(DrawList, MarkerRunsReplayEveryPoint)
{
    FakeSink a;
    drive_markers(a);

    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        drive_markers(rec);
    }

    FakeSink b;
    list.replay(b);
    EXPECT_EQ(a.log, b.log);
    // Three runs (1000 + 1 + 10 points), not 1011 recorded calls.
    EXPECT_LT(list.size(), 10u);
}

TEST(DrawList, MarkerSeriesReplaysLikeUseMarker)
{
    // A series with NaN gaps and points outside the viewport (one of them
    // still within the margin): the default DrawSink::marker_series() and a
    // recorded-then-replayed list must emit the same use_marker() calls.
    const float xs[] =
        {0.0f, 1.0f, std::numeric_limits<float>::quiet_NaN(), 3.0f, 10.0f, 4.0f, 5.3f};
    const float ys[] =
        {0.0f, 1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN(), 5.0f, -20.0f, 1.0f};
    DataMap2D map;
    map.vp_x  = 10.0f;
    map.vp_y  = 10.0f;
    map.vp_w  = 100.0f;
    map.vp_h  = 50.0f;
    map.x_min = 0.0;
    map.x_max = 5.0;
    map.y_min = 0.0;
    map.y_max = 5.0;
    const MarkerSeries series{
        std::span<const float>(xs),
        std::span<const float>(ys),
        map,
        0.0,
        0.0,
        8.0   // margin: (5.3, 1) lands 6 px right of the viewport
    };
    VectorStyle s;
    s.cls = "marker";

    FakeSink direct;
    direct.marker_series(8, 5, series, s);

    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        rec.marker_series(8, 5, series, s);
    }
    FakeSink replayed;
    list.replay(replayed);

    EXPECT_EQ(direct.log, replayed.log);
    // (0,0) and (1,1) inside; (5.3,1) within the margin; the NaN points and
    // the two far-out points (px 210, py 260) are dropped.
    EXPECT_NE(direct.log.find("use_marker 8 marker=5 30 50"), std::string::npos);
    EXPECT_NE(direct.log.find("use_marker 8 marker=5 116 50"), std::string::npos);
    EXPECT_EQ(direct.log.find("use_marker 8 marker=5 210"), std::string::npos);
    EXPECT_EQ(direct.log.find("use_marker 8 marker=5 10 260"), std::string::npos);
}

TEST(DrawList, ArenaViewsSurviveGrowthAndMove)
{
    // 5000 paths total far more than one 64 KiB chunk, plus one path longer
    // than a chunk: every recorded view must survive the arena growing and a
    // move of the list.
    DrawList                 list;
    std::vector<std::string> paths;
    {
        DrawListRecorder rec(list, "SVG");
        VectorStyle      s;
        s.cls = "surface";
        paths.reserve(5001);
        for (int i = 0; i < 5000; ++i)
        {
            const std::string d = "M0 0L" + std::to_string(i) + " " + std::to_string(i) + "Z";
            paths.push_back(d);
            rec.path(4, d, s);
        }
        const std::string big(70000, 'L');   // longer than one 64 KiB chunk
        paths.push_back(big);
        rec.path(4, big, s);
    }
    DrawList moved = std::move(list);
    EXPECT_EQ(moved.size(), 5001u);

    FakeSink b;
    moved.replay(b);
    size_t found = 0;
    for (const std::string& d : paths)
        if (b.log.find("d=" + d + " ") != std::string::npos)
            ++found;
    EXPECT_EQ(found, paths.size());
}

TEST(DrawList, StylesAreSharedButOrderKept)
{
    // 100 consecutive equal styles share one pool entry.
    DrawList list;
    {
        DrawListRecorder rec(list, "SVG");
        VectorStyle      a;
        a.cls = "A";
        for (int i = 0; i < 100; ++i)
            rec.circle(0, i, i, 1, a);
    }
    EXPECT_EQ(list.style_count(), 1u);

    // Alternating styles: every change pushes a new entry; replay keeps the order.
    FakeSink direct;
    drive_alt(direct);
    DrawList alt;
    {
        DrawListRecorder rec(alt, "SVG");
        drive_alt(rec);
    }
    FakeSink replayed;
    alt.replay(replayed);
    EXPECT_EQ(direct.log, replayed.log);
    EXPECT_EQ(alt.style_count(), 4u);
}

}   // namespace spectra