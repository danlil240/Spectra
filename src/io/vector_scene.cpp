// vector_scene.cpp — format-neutral vector export walk of a Figure, bypassing
// the GPU pipeline.  The walk draws through a VectorWriter (io/vector_writer.hpp):
// SvgWriter (svg_export.cpp) and PdfWriter (pdf_export.cpp) serialize it.
//
// Mirrors what the Vulkan renderer draws (src/render/render_2d.cpp,
// render_geometry.cpp, render_3d.cpp): theme colours for the chrome, the
// renderer's dash patterns and SDF marker shapes, the CPU-side fill/outline
// geometry of the statistical and shape series, and a painter-sorted
// projection of 3D axes through the axes' camera.  Plugin series are drawn
// by their type's vector export callback (SvgExportHost); text is laid out
// with the Inter advances.

#include "io/vector_scene.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "core/annotation_layout.hpp"
#include "core/axis_text_style.hpp"
#include "core/axes3d.hpp"
#include "core/axes3d_box.hpp"
#include "core/axis_scale.hpp"
#include "core/figure_layout.hpp"
#include "core/colorbar_layout.hpp"
#include "core/image_colormap.hpp"
#include "core/label_layout.hpp"
#include "draw/data_map.hpp"
#include <limits>

#include "data/line_decimation.hpp"
#include "io/svg_label_metrics.hpp"
#include "io/text_metrics.hpp"
#include "render/scatter_marker.hpp"
#include "render/stat_fill_style.hpp"
#include "ui/overlay/legend_layout.hpp"

namespace spectra
{

void vector_put_num(std::string& out, double v)
{
    if (!std::isfinite(v))
        v = 0.0;
    char  buf[48];
    auto  res = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::fixed, 2);
    char* end = res.ptr;
    char* dot = std::find(buf, end, '.');
    if (dot != end)
    {
        while (end > dot && end[-1] == '0')
            --end;
        if (end == dot + 1)
            end = dot;
    }
    std::string_view s(buf, static_cast<size_t>(end - buf));
    if (s == "-0")
        s = "0";
    out.append(s);
}

std::string vector_num(double v)
{
    std::string s;
    vector_put_num(s, v);
    return s;
}

bool for_each_path_command(std::string_view d, PathSink& sink)
{
    size_t i       = 0;
    auto   skip_ws = [&]()
    {
        while (i < d.size() && (d[i] == ' ' || d[i] == ',' || d[i] == '\t' || d[i] == '\n'))
            ++i;
    };
    // Decimal number [sign] digits [. digits] [e [sign] digits], parsed by hand:
    // locale-independent, and Apple libc++ has no floating-point from_chars.
    auto read_num = [&](double& v) -> bool
    {
        skip_ws();
        auto   digit = [&](size_t k) { return k < d.size() && d[k] >= '0' && d[k] <= '9'; };
        double sign  = 1.0;
        if (i < d.size() && (d[i] == '+' || d[i] == '-'))
            sign = d[i++] == '-' ? -1.0 : 1.0;
        double mant   = 0.0;
        int    scale  = 0;   // decimal exponent applied to mant
        bool   digits = false;
        for (; digit(i); ++i, digits = true)
            mant = mant * 10.0 + (d[i] - '0');
        if (i < d.size() && d[i] == '.')
            for (++i; digit(i); ++i, digits = true, --scale)
                mant = mant * 10.0 + (d[i] - '0');
        if (!digits)
            return false;
        if (i < d.size() && (d[i] == 'e' || d[i] == 'E'))
        {
            size_t k     = i + 1;
            int    esign = 1;
            if (k < d.size() && (d[k] == '+' || d[k] == '-'))
                esign = d[k++] == '-' ? -1 : 1;
            if (digit(k))
            {
                int e = 0;
                for (; digit(k); ++k)
                    e = std::min(e * 10 + (d[k] - '0'), 9999);
                scale += esign * e;
                i = k;
            }
        }
        v = sign * (scale < 0 ? mant / std::pow(10.0, -scale) : mant * std::pow(10.0, scale));
        return std::isfinite(v);
    };

    double cx = 0, cy = 0;   // current point
    double sx = 0, sy = 0;   // subpath start
    char   cmd = 0;
    while (true)
    {
        skip_ws();
        if (i >= d.size())
            return true;
        const char ch = d[i];
        if (std::string_view("MmLlHhVvZz").find(ch) != std::string_view::npos)
        {
            cmd = ch;
            ++i;
        }
        else if (cmd == 0 || cmd == 'Z' || cmd == 'z')
            return false;
        // Numbers without a command repeat the previous one (lineto after moveto).
        switch (cmd)
        {
            case 'M':
            case 'm':
            case 'L':
            case 'l':
            {
                double x = 0, y = 0;
                if (!read_num(x) || !read_num(y))
                    return false;
                const bool rel = cmd == 'm' || cmd == 'l';
                if (rel)
                {
                    x += cx;
                    y += cy;
                }
                cx = x;
                cy = y;
                if (cmd == 'M' || cmd == 'm')
                {
                    sx = x;
                    sy = y;
                    sink.move_to(x, y);
                    cmd = rel ? 'l' : 'L';
                }
                else
                    sink.line_to(x, y);
                break;
            }
            case 'H':
            case 'h':
            {
                double x = 0;
                if (!read_num(x))
                    return false;
                cx = cmd == 'h' ? cx + x : x;
                sink.line_to(cx, cy);
                break;
            }
            case 'V':
            case 'v':
            {
                double y = 0;
                if (!read_num(y))
                    return false;
                cy = cmd == 'v' ? cy + y : y;
                sink.line_to(cx, cy);
                break;
            }
            case 'Z':
            case 'z':
                sink.close();
                cx = sx;
                cy = sy;
                break;
            default:
                return false;
        }
    }
}

namespace
{

// ─── Formatting helpers ─────────────────────────────────────────────────────

// Pixel coordinates need sub-pixel precision regardless of magnitude, so a
// significant-digit format would be wrong for wide figures.
void put_num(std::string& out, double v)
{
    vector_put_num(out, v);
}

std::string num(double v)
{
    return vector_num(v);
}

float clamp01(float v)
{
    return std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
}

// Advance width of a UTF-8 string set at font-size `font_px`, measured with
// the embedded Inter font's real metrics (the exporter's first font-family
// choice).  Drives every layout decision (legend box, label fitting, overlap).
float measure_text_width(std::string_view s, float font_px)
{
    return inter_mathtext_width(s, font_px);
}

// Renderer font sizes (text_renderer.cpp FONT_PIXEL_SIZES).  Axis labels use
// THEME_LABEL_FONT_PX (core/axis_text_style.hpp), like the renderer.
constexpr float TICK_FONT_PX  = 13.0f;
constexpr float LABEL_FONT_PX = 14.0f;
constexpr float TITLE_FONT_PX = 18.0f;

float label_font_px(LabelFont f)
{
    switch (f)
    {
        case LabelFont::Tick:
            return TICK_FONT_PX;
        case LabelFont::Label:
            return THEME_LABEL_FONT_PX;   // axis labels (LABEL_FONT_PX: annotations)
        case LabelFont::Title:
            break;
    }
    return TITLE_FONT_PX;
}

// Plot label metrics for the shared fitting rules (core/label_layout): the same measured
// widths the exporter uses for every other layout decision (legend, ticks, offsets).
float label_width(const std::string& text, LabelFont f)
{
    return measure_text_width(text, label_font_px(f));
}

enum class VAlign
{
    Top,
    Middle,
    Bottom
};

float baseline_offset(VAlign v, float font_px)
{
    switch (v)
    {
        case VAlign::Top:
            return 0.80f * font_px;
        case VAlign::Middle:
            return 0.36f * font_px;
        case VAlign::Bottom:
        default:
            return -0.22f * font_px;
    }
}

// ─── Colormaps ──────────────────────────────────────────────────────────────

// The colormap lookup table the GPU shaders read (Colormap::sample).
Color scatter_colormap(const Colormap& cm, float t)
{
    return cm.sample(clamp01(t));
}

// ─── Export context ─────────────────────────────────────────────────────────

struct SceneContext
{
    const SvgStyle& style;
    VectorWriter&   w;
    // (marker style, size in 1/100 px, edge mix in 1/1000) -> marker id
    std::map<std::tuple<int, int, int>, int> marker_ids;

    // Plugin series export (SvgExportHost::custom_series); null exports none.
    const SvgExportHost*  host = nullptr;
    std::set<std::string> warned_types;   // plugin types already warned about

    SceneContext(const SvgStyle& s, VectorWriter& writer) : style(s), w(writer) {}

    // `edge_mix` != 0 selects the renderer's default scatter dot: a filled
    // circle whose ~1 px rim is tinted towards white (> 0) or black (< 0).
    int marker_symbol(MarkerStyle ms, float size, float edge_mix = 0.0f);
};

VectorStyle fill_style(const Color& col, float opacity)
{
    VectorStyle s;
    s.fill         = VectorPaint::rgb(col);
    s.fill_opacity = opacity;
    return s;
}

VectorStyle stroke_style(const Color& col, float width, float opacity)
{
    VectorStyle s;
    s.stroke         = VectorPaint::rgb(col);
    s.stroke_width   = width;
    s.stroke_opacity = opacity;
    return s;
}

VectorGroup named_group(int indent, std::string_view cls)
{
    VectorGroup g;
    g.indent    = indent;
    g.style.cls = cls;
    return g;
}

float luma(const Color& c)
{
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

// Same rule as ui::adapt_series_color_to_theme(): explicit pure black on a
// dark background (or pure white on a light one) is drawn in the theme
// foreground.
Color theme_series_color(const Series& s, const SvgStyle& st)
{
    Color       c       = s.color();
    const float bg_luma = luma(st.background);
    // Format-letter colours ("r--") use the shade tuned for the background,
    // as ui::resolve_auto_series_colors() does for the renderer.
    if (format_colors::is_letter(s.color_letter()))
    {
        const Color shade = format_colors::shade(s.color_letter(), bg_luma > 0.5f);
        return Color{shade.r, shade.g, shade.b, c.a};
    }
    const bool is_black = c.r == 0.0f && c.g == 0.0f && c.b == 0.0f;
    const bool is_white = c.r == 1.0f && c.g == 1.0f && c.b == 1.0f;
    if ((is_black && bg_luma < 0.35f) || (is_white && bg_luma > 0.65f))
    {
        c.r = st.text_primary.r;
        c.g = st.text_primary.g;
        c.b = st.text_primary.b;
    }
    return c;
}

float series_alpha(const Series& s)
{
    return clamp01(s.color().a * s.opacity());
}

// WCAG relative luminance, as ui::Color::luminance() (the renderer's
// scatter-marker rule uses it).
float wcag_luminance(const Color& c)
{
    auto lin = [](float v)
    { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
}

// Marker drawn for a scatter series (2D or 3D): an explicit style as is; no
// style selects the renderer's default dot (resolve_scatter_marker()).
struct ScatterMarker
{
    MarkerStyle style    = MarkerStyle::FilledCircle;
    float       edge_mix = 0.0f;
};

ScatterMarker scatter_marker(MarkerStyle ms, bool has_colormap, const SvgStyle& st)
{
    const ScatterMarkerParams p =
        resolve_scatter_marker(ms, has_colormap, wcag_luminance(st.background));
    if (p.marker_type == DEFAULT_SCATTER_MARKER_CODE)
        return {MarkerStyle::FilledCircle, p.edge_mix};
    return {ms, 0.0f};
}

// Legend swatch of a 2D scatter without an explicit marker (render_annotations.cpp):
// filled discs on light backgrounds, rings on dark ones.
MarkerStyle legend_scatter_marker(MarkerStyle ms, const SvgStyle& st)
{
    if (ms != MarkerStyle::None)
        return ms;
    return luma(st.background) > 0.80f ? MarkerStyle::FilledCircle : MarkerStyle::Circle;
}

// ─── Markers (one symbol per style+size, instanced per point) ───────────────

// Geometry follows the SDFs in scatter.frag.  The shader quad spans
// ±(size/2 + 1) px for UV ±1; outline shapes draw a ring of width
// clamp(4/size, 0.08, 0.25) UV inside the shape boundary.
std::vector<MarkerPart> marker_parts(MarkerStyle ms, float size, float edge_mix)
{
    const float s  = size * 0.5f + 1.0f;
    const float sw = std::clamp(4.0f / std::max(size, 1e-3f), 0.08f, 0.25f) * s;

    struct P
    {
        float x, y;
    };
    auto circle = [](float r, bool filled, float stroke_w)
    {
        MarkerPart p;
        p.kind         = MarkerPart::Kind::Circle;
        p.radius       = r;
        p.filled       = filled;
        p.stroke_width = stroke_w;
        return std::vector<MarkerPart>{p};
    };
    // uv (y-up) polygon -> pixel (y-down) points, inset for outlined shapes so
    // the stroke lies inside the shape boundary like the SDF ring.
    auto polygon = [&](const std::vector<P>& uv, bool filled, float inradius_uv)
    {
        const float k = filled ? s : s * std::max(0.1f, 1.0f - sw / (2.0f * inradius_uv * s));
        MarkerPart  p;
        p.kind         = MarkerPart::Kind::Polygon;
        p.filled       = filled;
        p.stroke_width = sw;
        for (const auto& q : uv)
            p.points.push_back({static_cast<double>(q.x) * k, -static_cast<double>(q.y) * k});
        return std::vector<MarkerPart>{p};
    };
    auto regular = [](int n, float r, float start_deg)
    {
        std::vector<P> pts;
        for (int i = 0; i < n; ++i)
        {
            const float a = (start_deg + 360.0f * static_cast<float>(i) / static_cast<float>(n))
                            * 3.14159265f / 180.0f;
            pts.push_back({r * std::cos(a), r * std::sin(a)});
        }
        return pts;
    };
    // sdf_triangle_up: equilateral, half side 0.75, shifted down by 0.15.
    const std::vector<P> tri_up    = {{-0.75f, -0.583f}, {0.75f, -0.583f}, {0.0f, 0.716f}};
    auto                 transform = [&](auto fn)
    {
        std::vector<P> out;
        for (const auto& p : tri_up)
            out.push_back(fn(p));
        return out;
    };
    constexpr float TRI_IN = 0.433f;

    switch (ms)
    {
        case MarkerStyle::Point:
            return circle(0.55f * s, true, 0.0f);
        case MarkerStyle::Circle:
            return circle(0.85f * s - sw * 0.5f, false, sw);
        case MarkerStyle::Plus:
        case MarkerStyle::Cross:
        {
            MarkerPart p;
            p.kind         = MarkerPart::Kind::Path;
            p.filled       = false;
            p.stroke_width = 0.3f * s;
            if (ms == MarkerStyle::Plus)
            {
                const float a = 0.75f * s;
                p.d           = "M" + num(-a) + " 0H" + num(a) + "M0 " + num(-a) + "V" + num(a);
            }
            else
            {
                const float a = 0.5303f * s;
                p.d = "M" + num(-a) + " " + num(-a) + "L" + num(a) + " " + num(a) + "M" + num(-a)
                      + " " + num(a) + "L" + num(a) + " " + num(-a);
            }
            return {p};
        }
        case MarkerStyle::Star:
        {
            // sdStar(r = 0.9, n = 5, m = 3): inner radius 0.4227.
            std::vector<P> pts;
            for (int i = 0; i < 10; ++i)
            {
                const float r = (i % 2 == 0) ? 0.9f : 0.4227f;
                const float a = (90.0f + 36.0f * static_cast<float>(i)) * 3.14159265f / 180.0f;
                pts.push_back({r * std::cos(a), r * std::sin(a)});
            }
            return polygon(pts, true, 0.4f);
        }
        case MarkerStyle::Square:
        case MarkerStyle::FilledSquare:
            return polygon({{-0.7f, -0.7f}, {0.7f, -0.7f}, {0.7f, 0.7f}, {-0.7f, 0.7f}},
                           ms == MarkerStyle::FilledSquare,
                           0.7f);
        case MarkerStyle::Diamond:
        case MarkerStyle::FilledDiamond:
            return polygon({{0.8485f, 0.0f}, {0.0f, 0.8485f}, {-0.8485f, 0.0f}, {0.0f, -0.8485f}},
                           ms == MarkerStyle::FilledDiamond,
                           0.6f);
        case MarkerStyle::TriangleUp:
        case MarkerStyle::FilledTriangleUp:
            return polygon(tri_up, ms == MarkerStyle::FilledTriangleUp, TRI_IN);
        case MarkerStyle::TriangleDown:
            return polygon(transform([](P p) { return P{p.x, -p.y}; }), false, TRI_IN);
        case MarkerStyle::TriangleLeft:
            return polygon(transform([](P p) { return P{-p.y, p.x}; }), false, TRI_IN);
        case MarkerStyle::TriangleRight:
            return polygon(transform([](P p) { return P{p.y, -p.x}; }), false, TRI_IN);
        case MarkerStyle::Pentagon:
            return polygon(regular(5, 0.8653f, 90.0f), false, 0.7f);
        case MarkerStyle::Hexagon:
            return polygon(regular(6, 0.866f, 0.0f), false, 0.75f);
        case MarkerStyle::FilledCircle:
        case MarkerStyle::None:
        default:
        {
            std::vector<MarkerPart> out = circle(0.85f * s, true, 0.0f);
            if (edge_mix != 0.0f)
            {
                // Default scatter dot (scatter.frag case 18): the rim band
                // [-edge_w, 0] of the SDF is mixed towards white/black by
                // |edge_mix|, i.e. an overlay ring of that opacity.
                const float rim = std::clamp(1.0f / s, 0.06f, 0.3f) * s;
                MarkerPart  p;
                p.kind         = MarkerPart::Kind::Circle;
                p.radius       = 0.85f * s - rim * 0.5f;
                p.filled       = false;
                p.stroke_width = rim;
                p.rim          = true;
                p.rim_white    = edge_mix > 0.0f;
                p.rim_opacity  = std::fabs(edge_mix);
                out.push_back(p);
            }
            return out;
        }
    }
}

int SceneContext::marker_symbol(MarkerStyle ms, float size, float edge_mix)
{
    if (!(size > 0.0f) || !std::isfinite(size))
        size = 6.0f;
    const auto key = std::make_tuple(static_cast<int>(ms),
                                     static_cast<int>(std::lround(size * 100.0f)),
                                     static_cast<int>(std::lround(edge_mix * 1000.0f)));
    auto       it  = marker_ids.find(key);
    if (it != marker_ids.end())
        return it->second;
    const int id = static_cast<int>(marker_ids.size());
    w.define_marker(id, marker_parts(ms, size, edge_mix));
    marker_ids.emplace(key, id);
    return id;
}

// ─── 2D mapping ─────────────────────────────────────────────────────────────

// The mapping lives in draw/data_map.hpp: the recorded marker series carries it.
using DataToSvg = DataMap2D;

// Clip segment a-b to the rectangle [x0,x1]x[y0,y1] (Liang-Barsky).
// Returns false when nothing is inside; t0/t1 give the visible parameter range.
bool clip_segment(double       ax,
                  double       ay,
                  double       bx,
                  double       by,
                  const double r[4],
                  double&      t0,
                  double&      t1)
{
    t0                = 0.0;
    t1                = 1.0;
    const double dx   = bx - ax;
    const double dy   = by - ay;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {ax - r[0], r[1] - ax, ay - r[2], r[3] - ay};
    for (int i = 0; i < 4; ++i)
    {
        if (p[i] == 0.0)
        {
            if (q[i] < 0.0)
                return false;
            continue;
        }
        const double t = q[i] / p[i];
        if (p[i] < 0.0)
            t0 = std::max(t0, t);
        else
            t1 = std::min(t1, t);
        if (t0 > t1)
            return false;
    }
    return true;
}

// Path data for a polyline, broken at non-finite samples (NaN gaps).  Segments
// are clipped to the plot area plus a generous margin so reference lines
// spanning +-1e12 (hline/vline) or far-off data keep sane coordinates.
std::string polyline_path(std::span<const float> x,
                          std::span<const float> y,
                          const DataToSvg&       m,
                          double                 x_offset,
                          double                 y_offset)
{
    const double margin  = std::max(m.vp_w, m.vp_h) + 50.0;
    const double rect[4] = {m.vp_x - margin,
                            m.vp_x + m.vp_w + margin,
                            m.vp_y - margin,
                            m.vp_y + m.vp_h + margin};
    std::string  d;
    const size_t n    = std::min(x.size(), y.size());
    bool         pen  = false;   // path currently ends exactly at the previous sample
    bool         have = false;   // previous sample is valid
    double       px = 0, py = 0;
    auto         put_pt = [&](char cmd, double ux, double uy)
    {
        d += cmd;
        put_num(d, ux);
        d += ' ';
        put_num(d, uy);
    };
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]))
        {
            pen  = false;
            have = false;
            continue;
        }
        const double cx = m.map_x(x_offset + x[i]);
        const double cy = m.map_y(y_offset + y[i]);
        if (have)
        {
            double t0 = 0, t1 = 1;
            if (clip_segment(px, py, cx, cy, rect, t0, t1))
            {
                if (!pen || t0 > 0.0)
                    put_pt('M', px + (cx - px) * t0, py + (cy - py) * t0);
                put_pt(' ', px + (cx - px) * t1, py + (cy - py) * t1);
                pen = t1 >= 1.0;
            }
            else
                pen = false;
        }
        px   = cx;
        py   = cy;
        have = true;
    }
    return d;
}

// Dash array for a round-capped stroke matching get_dash_pattern() as
// line.frag draws it: pattern lengths are visual, the round caps (one width
// across) sit inside each dash, so every dash shrinks by one width and every
// gap grows by as much.  A dash no longer than the width becomes a dot.
std::vector<float> dash_array(LineStyle ls, float width)
{
    if (ls == LineStyle::Solid || ls == LineStyle::None)
        return {};
    const DashPattern  dp = get_dash_pattern(ls, width);
    std::vector<float> out;
    for (int i = 0; i + 1 < dp.count && i < 8; i += 2)
    {
        const float on = std::max(dp.segments[i] - width, 0.0f);
        out.push_back(on);
        out.push_back(dp.segments[i + 1] + (dp.segments[i] - on));
    }
    return out;
}

// line.frag keeps full coverage out to width/2 and feathers over one more
// pixel, so the drawn line covers about width + 1 px.
constexpr float LINE_AA_EXTRA_PX = 1.0f;

void emit_stroke_path(SceneContext&      c,
                      const std::string& d,
                      const char*        cls,
                      const Color&       col,
                      float              alpha,
                      float              width,
                      LineStyle          ls = LineStyle::Solid)
{
    if (d.empty() || !(width > 0.0f))
        return;
    VectorStyle s = stroke_style(col, width + LINE_AA_EXTRA_PX, alpha);
    s.cls         = cls;
    s.fill        = VectorPaint::none();
    s.join        = VectorLineJoin::Round;
    s.dash        = dash_array(ls, width);
    s.cap         = VectorLineCap::Round;
    c.w.path(6, d, s);
}

// Instanced markers.  `colors`, when non-empty, gives a per-point colour.
// `borrow` false: x/y point at storage that dies before the list is replayed
// (rebuilt geometry, derived head tips), so the points are copied through
// use_marker() instead of borrowed by the series command.
void emit_markers(SceneContext&             c,
                  std::span<const float>    x,
                  std::span<const float>    y,
                  const DataToSvg&          m,
                  double                    x_offset,
                  double                    y_offset,
                  MarkerStyle               ms,
                  float                     size,
                  const Color&              col,
                  float                     alpha,
                  const std::vector<Color>& colors   = {},
                  float                     edge_mix = 0.0f,
                  bool                      borrow   = true)
{
    const size_t n = std::min(x.size(), y.size());
    if (n == 0 || ms == MarkerStyle::None)
        return;
    const int   id         = c.marker_symbol(ms, size, edge_mix);
    const float margin     = size + 2.0f;
    VectorGroup g          = named_group(6, "markers");
    g.style.color          = col;
    g.style.fill_opacity   = alpha;
    g.style.stroke_opacity = alpha;
    c.w.begin_group(g);
    VectorStyle plain;
    if (colors.empty() && borrow)
    {
        // One series call: the sink maps the points itself (draw_sink.cpp).
        c.w.marker_series(8,
                          id,
                          MarkerSeries{x.first(n), y.first(n), m, x_offset, y_offset, margin},
                          plain);
    }
    else
    {
        for (size_t i = 0; i < n; ++i)
        {
            if (!std::isfinite(x[i]) || !std::isfinite(y[i]))
                continue;
            const double px = m.map_x(x_offset + x[i]);
            const double py = m.map_y(y_offset + y[i]);
            if (px < m.vp_x - margin || px > m.vp_x + m.vp_w + margin || py < m.vp_y - margin
                || py > m.vp_y + m.vp_h + margin)
                continue;
            if (i < colors.size())
            {
                VectorStyle own;
                own.color   = colors[i];
                own.opacity = clamp01(colors[i].a);   // translucent user colormap entries
                c.w.use_marker(8, id, px, py, own);
            }
            else
                c.w.use_marker(8, id, px, py, plain);
        }
    }
    c.w.end_group();
}

// Filled triangle list with per-vertex alpha (interleaved x, y, alpha), as
// produced by the stat/shape series for the stat_fill pipeline.  Consecutive
// triangles whose alpha is the same affine function of position are merged
// into one path; a varying alpha becomes a linear gradient.  Merging also
// avoids anti-aliasing seams between the triangles of one shape.
void emit_fill(SceneContext&          c,
               std::span<const float> verts,
               const DataToSvg&       m,
               double                 x_offset,
               double                 y_offset,
               const Color&           col,
               float                  alpha_scale,
               const char*            cls)
{
    const size_t tri_count = verts.size() / 9;
    if (tri_count == 0 || !(alpha_scale > 0.0f))
        return;

    struct Group
    {
        double      gx = 0, gy = 0, c0 = 0;   // alpha(p) = c0 + gx*px + gy*py
        double      min_x = 1e300, min_y = 1e300, max_x = -1e300, max_y = -1e300;
        std::string d;
    };
    // A finished group: flat alpha, or a gradient along the alpha slope.
    struct Part
    {
        std::string d;
        bool        flat  = true;
        float       alpha = 0.0f;
        double      x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        float       a0 = 0.0f, a1 = 0.0f;
    };
    Group             g;
    bool              open = false;
    std::vector<Part> parts;

    auto flush = [&]()
    {
        if (!open || g.d.empty())
            return;
        open = false;
        Part         part;
        const double glen   = std::hypot(g.gx, g.gy);
        const double extent = std::hypot(g.max_x - g.min_x, g.max_y - g.min_y);
        part.d              = std::move(g.d);
        if (glen * extent < 0.004)
        {
            const double cx = 0.5 * (g.min_x + g.max_x);
            const double cy = 0.5 * (g.min_y + g.max_y);
            const auto   a  = static_cast<float>(g.c0 + g.gx * cx + g.gy * cy);
            part.alpha      = clamp01(a) * alpha_scale;
            parts.push_back(std::move(part));
            return;
        }
        // Gradient along the alpha slope, spanning the group's bounding box.
        const double dx = g.gx / glen;
        const double dy = g.gy / glen;
        double       t0 = 1e300;
        double       t1 = -1e300;
        for (double px : {g.min_x, g.max_x})
            for (double py : {g.min_y, g.max_y})
            {
                const double t = px * dx + py * dy;
                t0             = std::min(t0, t);
                t1             = std::max(t1, t);
            }
        const auto a0 = static_cast<float>(g.c0 + glen * t0);
        const auto a1 = static_cast<float>(g.c0 + glen * t1);
        part.flat     = false;
        part.x1       = dx * t0;
        part.y1       = dy * t0;
        part.x2       = dx * t1;
        part.y2       = dy * t1;
        part.a0       = clamp01(a0) * alpha_scale;
        part.a1       = clamp01(a1) * alpha_scale;
        parts.push_back(std::move(part));
    };

    for (size_t t = 0; t < tri_count; ++t)
    {
        double px[3], py[3], pa[3];
        bool   ok = true;
        for (size_t k = 0; k < 3; ++k)
        {
            const float* v = verts.data() + t * 9 + k * 3;
            if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]))
                ok = false;
            px[k] = m.map_x(x_offset + v[0]);
            py[k] = m.map_y(y_offset + v[1]);
            pa[k] = v[2];
        }
        if (!ok)
            continue;
        const double e1x = px[1] - px[0], e1y = py[1] - py[0];
        const double e2x = px[2] - px[0], e2y = py[2] - py[0];
        const double det = e1x * e2y - e1y * e2x;
        if (std::fabs(det) < 1e-9)
            continue;
        const double da1 = pa[1] - pa[0], da2 = pa[2] - pa[0];
        const double gx = (da1 * e2y - da2 * e1y) / det;
        const double gy = (e1x * da2 - e2x * da1) / det;
        const double c0 = pa[0] - gx * px[0] - gy * py[0];

        if (open)
        {
            bool same = true;
            for (int k = 0; k < 3 && same; ++k)
                same = std::fabs(g.c0 + g.gx * px[k] + g.gy * py[k] - pa[k]) < 0.004;
            if (!same)
                flush();
        }
        if (!open)
        {
            g    = Group{};
            g.gx = gx;
            g.gy = gy;
            g.c0 = c0;
            open = true;
        }
        // Consistent winding so overlapping triangles never cancel under nonzero fill.
        int order[3] = {0, 1, 2};
        if (det < 0.0)
            std::swap(order[1], order[2]);
        for (int k = 0; k < 3; ++k)
        {
            const int i = order[k];
            g.d += (k == 0) ? 'M' : 'L';
            put_num(g.d, px[i]);
            g.d += ' ';
            put_num(g.d, py[i]);
            g.min_x = std::min(g.min_x, px[i]);
            g.max_x = std::max(g.max_x, px[i]);
            g.min_y = std::min(g.min_y, py[i]);
            g.max_y = std::max(g.max_y, py[i]);
        }
        g.d += 'Z';
    }
    flush();
    if (parts.empty())
        return;
    // Separate semi-transparent paths sharing edges show anti-aliasing seams;
    // the outline stroke covers the outer edge, so render multi-part fills crisp.
    const bool crisp = parts.size() > 1;
    if (crisp)
    {
        VectorGroup cg;
        cg.indent            = 6;
        cg.style.crisp_edges = true;
        c.w.begin_group(cg);
    }
    for (const auto& part : parts)
    {
        VectorStyle s;
        s.cls = cls;
        if (part.flat)
        {
            s.fill         = VectorPaint::rgb(col);
            s.fill_opacity = part.alpha;
        }
        else
            s.fill = VectorPaint::gradient_ref(c.w.define_linear_gradient(part.x1,
                                                                          part.y1,
                                                                          part.x2,
                                                                          part.y2,
                                                                          col,
                                                                          part.a0,
                                                                          part.a1));
        c.w.path(6, part.d, s);
    }
    if (crisp)
        c.w.end_group();
}

// ─── 2D series ──────────────────────────────────────────────────────────────

// The renderer regenerates stat/shape geometry at upload time.  An export that
// runs before (or without) a render must not read stale geometry, so dirty
// series are exported from a rebuilt copy (ShapeSeries only builds lazily).
template <typename T>
const T* fresh_geometry(const T* s, std::unique_ptr<T>& holder, bool always = false)
{
    if (!s || !(always || s->is_dirty()))
        return s;
    holder = std::make_unique<T>(*s);
    holder->rebuild_geometry();
    return holder.get();
}

void emit_custom_series_2d(SceneContext& c, const CustomSeries& cs, const DataToSvg& m);
void emit_image_series(SceneContext& c, const ImageSeries& img, const DataToSvg& m, float alpha);
void emit_contour_series(SceneContext&        c,
                         const ContourSeries& ct,
                         const DataToSvg&     m,
                         const Color&         col,
                         float                alpha);

// True when the finite x values never decrease (NaN / inf gaps are skipped).
bool finite_x_is_sorted(std::span<const float> x)
{
    float prev = -std::numeric_limits<float>::infinity();
    for (const float v : x)
    {
        if (!std::isfinite(v))
            continue;
        if (v < prev)
            return false;
        prev = v;
    }
    return true;
}

// A LineSeries' line: through its points, or the step corners of a step
// draw style (data::expand_steps, as the renderer).  Density mode splits the
// path into short pieces drawn translucently (one path never overlaps itself
// in the output), so overlapping pieces build up like the renderer's segments.
void emit_line_path(SceneContext&     c,
                    const LineSeries& ls,
                    const DataToSvg&  m,
                    const Color&      col,
                    float             alpha)
{
    const size_t           n  = ls.point_count();
    std::span<const float> lx = ls.x_data().first(n);
    std::span<const float> ly = ls.y_data().first(n);
    std::vector<float>     sx;
    std::vector<float>     sy;
    if (data::is_step_style(ls.draw_style()))
    {
        data::expand_steps(lx, ly, ls.draw_style(), sx, sy);
        lx = sx;
        ly = sy;
    }
    const double    xoff  = ls.x_offset();
    const double    yoff  = ls.y_offset();
    const LineStyle style = ls.plot_style().line_style;

    float density = 1.0f;
    if (ls.dense_mode() == DenseLineMode::Density)
    {
        size_t visible = 0;
        for (size_t i = 0; i < n; ++i)
        {
            const double px = m.map_x(xoff + ls.x_data()[i]);
            visible += (px >= m.vp_x && px <= m.vp_x + m.vp_w) ? 1 : 0;
        }
        density = data::density_alpha(visible, static_cast<size_t>(std::ceil(m.vp_w)));
    }
    if (density >= 1.0f)
    {
        // Very long lines (a 2M-point log made a multi-megabyte SVG that
        // viewers choke on): keep the first, lowest, highest and last point of
        // every quarter-pixel column (M4, as the renderer does per pixel), so
        // the drawn line is the same even zoomed in 4x.  Only for x-sorted
        // data, where a column is one run of points.
        std::vector<float> kx;
        std::vector<float> ky;
        constexpr double   SUBCOLUMNS = 4.0;
        const auto columns = static_cast<size_t>(std::ceil(std::max(1.0f, m.vp_w)) * SUBCOLUMNS);
        if (data::should_m4_decimate(lx.size(), columns) && finite_x_is_sorted(lx))
        {
            std::vector<uint32_t> keep;
            data::m4_decimate(
                ly,
                0,
                lx.size(),
                columns,
                [&](size_t i) { return (m.map_x(xoff + lx[i]) - m.vp_x) * SUBCOLUMNS; },
                keep);
            kx.reserve(keep.size());
            ky.reserve(keep.size());
            for (const uint32_t i : keep)
            {
                kx.push_back(lx[i]);
                ky.push_back(ly[i]);
            }
            lx = kx;
            ly = ky;
        }
        emit_stroke_path(c,
                         polyline_path(lx, ly, m, xoff, yoff),
                         "line",
                         col,
                         alpha,
                         ls.width(),
                         style);
        return;
    }
    constexpr size_t PIECE_SEGMENTS = 8;
    for (size_t i = 0; i + 1 < lx.size(); i += PIECE_SEGMENTS)
    {
        const size_t len = std::min(PIECE_SEGMENTS + 1, lx.size() - i);
        emit_stroke_path(c,
                         polyline_path(lx.subspan(i, len), ly.subspan(i, len), m, xoff, yoff),
                         "line",
                         col,
                         alpha * density,
                         ls.width(),
                         style);
    }
}

void emit_series_2d(SceneContext& c, const Series& s, const DataToSvg& m)
{
    if (auto* cs = dynamic_cast<const CustomSeries*>(&s))
    {
        emit_custom_series_2d(c, *cs, m);
        return;
    }
    const SvgStyle& st    = c.style;
    const Color     col   = theme_series_color(s, st);
    const float     alpha = series_alpha(s);
    const double    xoff  = s.x_offset();
    const double    yoff  = s.y_offset();
    const auto&     style = s.plot_style();

    // Fill + outline series (render_2d.cpp: per-type fill alpha / outline width).
    auto fill_and_outline = [&](std::span<const float> fill,
                                std::span<const float> lx,
                                std::span<const float> ly,
                                float                  fill_alpha,
                                float                  outline_w,
                                const char*            cls)
    {
        emit_fill(c, fill, m, xoff, yoff, col, alpha * fill_alpha, cls);
        if (lx.size() > 1)
            emit_stroke_path(c, polyline_path(lx, ly, m, xoff, yoff), cls, col, alpha, outline_w);
    };

    // Flat stat fill + thin outline (render_2d.cpp: Renderer::draw_stat_fill).
    // Only the first `outline_points` outline points form the edge.
    const float bg_luma   = stat_relative_luminance(st.background);
    auto        stat_fill = [&](std::span<const float> fill,
                         std::span<const float> lx,
                         std::span<const float> ly,
                         size_t                 outline_points,
                         const StatFillStyle&   fs,
                         const char*            cls)
    {
        if (fs.fill_alpha > 0.0f)
            emit_fill(c, fill, m, xoff, yoff, col, alpha * fs.fill_alpha, cls);
        outline_points = std::min({outline_points, lx.size(), ly.size()});
        if (fs.edge_width > 0.0f && outline_points > 1)
        {
            const Color edge = stat_edge_color(fs, col, bg_luma);
            emit_stroke_path(
                c,
                polyline_path(lx.first(outline_points), ly.first(outline_points), m, xoff, yoff),
                cls,
                Color{edge.r, edge.g, edge.b, col.a},
                alpha * edge.a,
                fs.edge_width);
        }
    };

    if (auto* ls = dynamic_cast<const LineSeries*>(&s))
    {
        if (style.has_line() && ls->point_count() >= 2)
            emit_line_path(c, *ls, m, col, alpha);
        if (style.has_marker())
            emit_markers(c,
                         ls->x_data(),
                         ls->y_data(),
                         m,
                         xoff,
                         yoff,
                         style.marker_style,
                         style.marker_size,
                         col,
                         alpha);
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        std::vector<Color> per_point;
        if (sc->has_colormap())
        {
            const auto  vals  = sc->color_values_data();
            const float lo    = sc->colormap_min();
            const float range = sc->colormap_max() - lo;
            per_point.reserve(vals.size());
            for (float v : vals)
            {
                const float t = std::fabs(range) > 1e-20f ? (v - lo) / range : 0.5f;
                per_point.push_back(std::isfinite(v) ? scatter_colormap(sc->cmap(), t)
                                                     : Color{col.r, col.g, col.b, 1.0f});
            }
        }
        // Same marker as the renderer; the colormap is drawn when the
        // colour values cover the points (otherwise the series colour).
        const ScatterMarker mk = scatter_marker(style.marker_style, !per_point.empty(), st);
        emit_markers(c,
                     sc->x_data(),
                     sc->y_data(),
                     m,
                     xoff,
                     yoff,
                     mk.style,
                     sc->size(),
                     col,
                     alpha,
                     per_point,
                     mk.edge_mix);
    }
    else if (auto* bp_src = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        std::unique_ptr<BoxPlotSeries> bp_copy;
        const BoxPlotSeries*           bp = fresh_geometry(bp_src, bp_copy);
        const size_t med_at               = std::min(bp->median_first_point(), bp->point_count());
        stat_fill(bp->fill_verts(), bp->x_data(), bp->y_data(), med_at, bp->fill_style(), "box");
        if (bp->point_count() > med_at + 1)
        {
            const Color ink = stat_median_color(col, bp->fill_alpha(), st.background);
            emit_stroke_path(c,
                             polyline_path(bp->x_data().subspan(med_at),
                                           bp->y_data().subspan(med_at),
                                           m,
                                           xoff,
                                           yoff),
                             "box-median",
                             ink,
                             alpha,
                             stat_median_width(bp->edge_width()));
        }
        if (bp->outlier_count() > 0)
            // The outlier geometry may live in a rebuilt copy that dies here.
            emit_markers(c,
                         bp->outlier_x(),
                         bp->outlier_y(),
                         m,
                         xoff,
                         yoff,
                         MarkerStyle::Circle,
                         5.0f,
                         col,
                         alpha,
                         {},
                         0.0f,
                         /*borrow=*/false);
    }
    else if (auto* vn_src = dynamic_cast<const ViolinSeries*>(&s))
    {
        std::unique_ptr<ViolinSeries> vn_copy;
        const ViolinSeries*           vn = fresh_geometry(vn_src, vn_copy);
        stat_fill(vn->fill_verts(),
                  vn->x_data(),
                  vn->y_data(),
                  vn->point_count(),
                  vn->fill_style(),
                  "violin");
    }
    else if (auto* hs_src = dynamic_cast<const HistogramSeries*>(&s))
    {
        std::unique_ptr<HistogramSeries> hs_copy;
        const HistogramSeries*           hs = fresh_geometry(hs_src, hs_copy);
        stat_fill(hs->fill_verts(),
                  hs->x_data(),
                  hs->y_data(),
                  hs->point_count(),
                  hs->fill_style(),
                  "histogram");
    }
    else if (auto* bs_src = dynamic_cast<const BarSeries*>(&s))
    {
        std::unique_ptr<BarSeries> bs_copy;
        const BarSeries*           bs = fresh_geometry(bs_src, bs_copy);
        stat_fill(bs->fill_verts(),
                  bs->x_data(),
                  bs->y_data(),
                  bs->point_count(),
                  bs->fill_style(),
                  "bar");
    }
    else if (auto* band_src = dynamic_cast<const BandSeries*>(&s))
    {
        std::unique_ptr<BandSeries> band_copy;
        const BandSeries*           band = fresh_geometry(band_src, band_copy);
        emit_fill(c, band->fill_verts(), m, xoff, yoff, col, alpha * band->fill_opacity(), "band");
        if (band->show_edges() && band->edge_width() > 0.0f && band->point_count() > 1)
            emit_stroke_path(c,
                             polyline_path(band->x_data(), band->y_data(), m, xoff, yoff),
                             "band",
                             col,
                             alpha,
                             band->edge_width());
    }
    else if (auto* stem_src = dynamic_cast<const StemSeries*>(&s))
    {
        std::unique_ptr<StemSeries> stem_copy;
        const StemSeries*           stem = fresh_geometry(stem_src, stem_copy);
        if (stem->point_count() > 1)
        {
            emit_stroke_path(c,
                             polyline_path(stem->x_data(), stem->y_data(), m, xoff, yoff),
                             "stem",
                             col,
                             alpha,
                             stem->stem_width());
            if (stem->show_heads())
            {
                // Geometry is (x, baseline), (x, y), (NaN, NaN) per stem; heads sit on the tips.
                std::vector<float> hx, hy;
                const auto         sx = stem->x_data();
                const auto         sy = stem->y_data();
                for (size_t i = 1; i < sx.size() && i < sy.size(); i += 3)
                {
                    hx.push_back(sx[i]);
                    hy.push_back(sy[i]);
                }
                // The tips are a local vector that dies here.
                emit_markers(c,
                             hx,
                             hy,
                             m,
                             xoff,
                             yoff,
                             MarkerStyle::FilledCircle,
                             style.marker_size > 0.0f ? style.marker_size : 6.0f,
                             col,
                             alpha,
                             {},
                             0.0f,
                             /*borrow=*/false);
            }
        }
    }
    else if (auto* sh_src = dynamic_cast<const ShapeSeries*>(&s))
    {
        std::unique_ptr<ShapeSeries> sh_copy;
        const ShapeSeries*           sh = fresh_geometry(sh_src, sh_copy, true);
        fill_and_outline(sh->fill_verts(), sh->x_data(), sh->y_data(), 0.50f, 1.5f, "shape");
    }
    else if (auto* img = dynamic_cast<const ImageSeries*>(&s))
    {
        emit_image_series(c, *img, m, s.opacity());
    }
    else if (auto* ct = dynamic_cast<const ContourSeries*>(&s))
    {
        emit_contour_series(c, *ct, m, col, alpha);
    }
}

// ─── Plugin series ──────────────────────────────────────────────────────────

// Vector sink handed to a plugin's export callback: maps data coordinates (plus
// the series offset) through the axes and records the drawing, so a failing
// callback leaves nothing behind.
class RecordingCustomSink final : public CustomVectorSink
{
   public:
    RecordingCustomSink(const DataToSvg& m, double xoff, double yoff)
        : m_(m), xoff_(xoff), yoff_(yoff)
    {
    }

    void fill_polygon(const float* xy, size_t n, const float* rgba) override
    {
        if (n < 3 || !(rgba[3] > 0.0f))
            return;
        std::string d;
        if (!path_of(xy, n, d))
            return;
        ops_.push_back({Op::Path, d + "Z", fill_of(rgba), {}});
    }

    void stroke_polyline(const float* xy, size_t n, const float* rgba, float width_px) override
    {
        if (n < 2 || !(rgba[3] > 0.0f) || !(width_px > 0.0f))
            return;
        std::string d;
        if (!path_of(xy, n, d))
            return;
        const Color c{rgba[0], rgba[1], rgba[2], rgba[3]};
        VectorStyle s = stroke_style(c, width_px, c.a);
        s.fill        = VectorPaint::none();
        s.join        = VectorLineJoin::Round;
        s.cap         = VectorLineCap::Round;
        ops_.push_back({Op::Path, std::move(d), std::move(s), {}});
    }

    void fill_rect(float x0, float y0, float x1, float y1, const float* rgba) override
    {
        if (!(rgba[3] > 0.0f))
            return;
        const double ax = m_.map_x(xoff_ + x0), bx = m_.map_x(xoff_ + x1);
        const double ay = m_.map_y(yoff_ + y0), by = m_.map_y(yoff_ + y1);
        if (!std::isfinite(ax) || !std::isfinite(bx) || !std::isfinite(ay) || !std::isfinite(by))
            return;
        // crispEdges: adjacent cells (heatmaps) meet without anti-aliased seams.
        VectorStyle s = fill_of(rgba);
        s.crisp_edges = true;
        ops_.push_back(
            {Op::Rect,
             {},
             std::move(s),
             {std::min(ax, bx), std::min(ay, by), std::fabs(bx - ax), std::fabs(by - ay)}});
    }

    void replay(VectorWriter& w) const
    {
        for (const auto& op : ops_)
        {
            if (op.kind == Op::Path)
                w.path(6, op.d, op.style);
            else
                w.rect(6, op.rect[0], op.rect[1], op.rect[2], op.rect[3], 0.0, op.style);
        }
    }

   private:
    struct Op
    {
        enum Kind : uint8_t
        {
            Path,
            Rect
        };
        Kind                  kind;
        std::string           d;
        VectorStyle           style;
        std::array<double, 4> rect;
    };

    bool path_of(const float* xy, size_t n, std::string& d) const
    {
        for (size_t i = 0; i < n; ++i)
        {
            const double px = m_.map_x(xoff_ + xy[2 * i]);
            const double py = m_.map_y(yoff_ + xy[2 * i + 1]);
            if (!std::isfinite(px) || !std::isfinite(py))
                return false;
            d += i == 0 ? "M" : "L";
            put_num(d, px);
            d += ',';
            put_num(d, py);
        }
        return true;
    }

    static VectorStyle fill_of(const float* rgba)
    {
        const Color c{rgba[0], rgba[1], rgba[2], rgba[3]};
        return fill_style(c, c.a);
    }

    const DataToSvg& m_;
    double           xoff_, yoff_;
    std::vector<Op>  ops_;
};

// A plugin series that cannot be exported: a note in its place, and one
// warning per type and export instead of dropping it silently.
void note_custom_series_skipped(SceneContext& c, const CustomSeries& cs, const char* reason)
{
    c.w.note_skipped_series(cs.type_name(), cs.label(), reason);
    if (c.warned_types.insert(cs.type_name()).second)
        SPECTRA_LOG_WARN("svg",
                         "{} export: plugin series of type '{}' not exported: {}",
                         c.w.format_name(),
                         cs.type_name(),
                         reason);
}

void emit_custom_series_2d(SceneContext& c, const CustomSeries& cs, const DataToSvg& m)
{
    if (!c.host || !c.host->custom_series)
    {
        note_custom_series_skipped(c, cs, "no plugin series registry attached to this export");
        return;
    }
    const Color         col     = theme_series_color(cs, c.style);
    const float         rgba[4] = {col.r, col.g, col.b, series_alpha(cs)};
    RecordingCustomSink sink(m, cs.x_offset(), cs.y_offset());
    if (const char* reason = c.host->custom_series(cs, rgba, cs.plot_style().opacity, sink))
    {
        note_custom_series_skipped(c, cs, reason);
        return;
    }
    VectorGroup g = named_group(6, "plugin-series");
    g.data_type   = cs.type_name();
    c.w.begin_group(g);
    sink.replay(c.w);
    c.w.end_group();
}

// ─── Text ───────────────────────────────────────────────────────────────────

// Font weight / rotation of a label.
struct TextExtra
{
    bool   medium  = false;
    bool   rotated = false;
    double rot_x   = 0.0;
    double rot_y   = 0.0;
};

VectorAnchor anchor_of(std::string_view anchor)
{
    if (anchor == "middle")
        return VectorAnchor::Middle;
    if (anchor == "end")
        return VectorAnchor::End;
    return VectorAnchor::Start;
}

void emit_text(VectorWriter&    w,
               std::string_view text,
               double           x,
               double           y,
               float            font_px,
               const Color&     col,
               const char*      anchor,
               VAlign           valign,
               const TextExtra& extra = {})
{
    if (text.empty())
        return;
    VectorText t;
    t.text          = text;
    t.x             = x;
    t.y             = y + baseline_offset(valign, font_px);
    t.font_px       = font_px;
    t.color         = col;
    t.anchor        = anchor_of(anchor);
    t.medium_weight = extra.medium;
    if (extra.rotated)
    {
        t.rotated = true;
        t.rot_deg = -90.0;
        t.rot_x   = extra.rot_x;
        t.rot_y   = extra.rot_y;
    }
    w.text(t);
}

// ─── Image and contour series ───────────────────────────────────────────────

// RGBA8 pixels (top row first) of @p img drawn into a w x h rectangle whose
// left/top edges are the image's x0/y1 corners (flip_x / flip_y when the
// extent is reversed on screen).  CPU mirror of src/gpu/shaders/image2d.frag.
std::vector<uint8_t> rasterize_image(const ImageSeries& img,
                                     uint32_t           w,
                                     uint32_t           h,
                                     bool               flip_x,
                                     bool               flip_y)
{
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 0);
    const auto           cols = static_cast<int64_t>(img.cols());
    const auto           rows = static_cast<int64_t>(img.rows());
    const auto           data = img.data();
    const bool           rgba = img.is_rgba();
    const auto           lut =
        rgba ? std::vector<uint8_t>{} : image_colormap::build_lut(img.cmap(), img.levels());
    const size_t lut_n  = lut.size() / 4;
    const bool   banded = !img.levels().empty();
    const bool   nodes  = img.node_aligned();
    const bool   bilin  = img.interpolation() == ImageInterpolation::Bilinear;
    const float  vmin   = img.vmin();
    const float  vmax   = img.vmax();
    auto         sample = [&](int64_t cx, int64_t cy, int ch) -> double
    {
        const auto idx = static_cast<size_t>(cy * cols + cx);
        return rgba ? data[idx * 4 + static_cast<size_t>(ch)] : data[idx];
    };
    auto to8 = [](float f)
    { return static_cast<uint8_t>(std::lround(std::clamp(f, 0.0f, 1.0f) * 255.0f)); };
    for (uint32_t j = 0; j < h; ++j)
    {
        for (uint32_t i = 0; i < w; ++i)
        {
            double u = (static_cast<double>(i) + 0.5) / w;
            double v = 1.0 - (static_cast<double>(j) + 0.5) / h;   // 0 at y0
            if (flip_x)
                u = 1.0 - u;
            if (flip_y)
                v = 1.0 - v;
            if (img.origin() == ImageOrigin::Upper)
                v = 1.0 - v;
            const double px  = nodes ? u * static_cast<double>(cols - 1) : u * cols - 0.5;
            const double py  = nodes ? v * static_cast<double>(rows - 1) : v * rows - 0.5;
            const double pcx = std::clamp(px, 0.0, static_cast<double>(cols - 1));
            const double pcy = std::clamp(py, 0.0, static_cast<double>(rows - 1));
            const auto   nx =
                std::clamp(static_cast<int64_t>(std::floor(pcx + 0.5)), int64_t{0}, cols - 1);
            const auto ny =
                std::clamp(static_cast<int64_t>(std::floor(pcy + 0.5)), int64_t{0}, rows - 1);
            float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (int ch = 0; ch < (rgba ? 4 : 1); ++ch)
            {
                double val = sample(nx, ny, ch);
                if (bilin)
                {
                    const auto   x0 = static_cast<int64_t>(std::floor(pcx));
                    const auto   y0 = static_cast<int64_t>(std::floor(pcy));
                    const auto   x1 = std::min(x0 + 1, cols - 1);
                    const auto   y1 = std::min(y0 + 1, rows - 1);
                    const double fx = pcx - static_cast<double>(x0);
                    const double fy = pcy - static_cast<double>(y0);
                    const double a =
                        sample(x0, y0, ch) + (sample(x1, y0, ch) - sample(x0, y0, ch)) * fx;
                    const double b =
                        sample(x0, y1, ch) + (sample(x1, y1, ch) - sample(x0, y1, ch)) * fx;
                    const double bl = a + (b - a) * fy;
                    if (std::isfinite(bl))
                        val = bl;   // a NaN neighbour falls back to the nearest sample
                }
                s[ch] = static_cast<float>(val);
            }
            Color col;
            if (rgba)
            {
                col = {s[0], s[1], s[2], s[3]};
            }
            else
            {
                if (!std::isfinite(s[0]))
                    continue;
                const float t = image_colormap::normalized(s[0], vmin, vmax);
                if (banded
                    && (t < -image_colormap::BAND_EPS || t > 1.0f + image_colormap::BAND_EPS))
                    continue;
                col = image_colormap::lut_color(lut, image_colormap::lut_index(t, lut_n));
            }
            uint8_t* o = &out[(static_cast<size_t>(j) * w + i) * 4];
            o[0]       = to8(col.r);
            o[1]       = to8(col.g);
            o[2]       = to8(col.b);
            o[3]       = to8(col.a);
        }
    }
    return out;
}

// An ImageSeries as an embedded PNG <image>, plus heatmap value labels.
void emit_image_series(SceneContext& c, const ImageSeries& img, const DataToSvg& m, float alpha)
{
    if (img.empty())
        return;
    const double sx0 = m.map_x(img.x0());
    const double sx1 = m.map_x(img.x1());
    const double sy0 = m.map_y(img.y0());
    const double sy1 = m.map_y(img.y1());
    if (!std::isfinite(sx0) || !std::isfinite(sx1) || !std::isfinite(sy0) || !std::isfinite(sy1))
        return;
    const double left = std::min(sx0, sx1);
    const double top  = std::min(sy0, sy1);
    const double sw   = std::abs(sx1 - sx0);
    const double sh   = std::abs(sy1 - sy0);
    if (!(sw > 0.0) || !(sh > 0.0))
        return;

    // Flat cells: one PNG pixel per cell, scaled up without smoothing.
    // Interpolated or node-aligned grids: rasterised at about screen
    // resolution (capped) so the export matches the GPU sampling.
    const bool cell_pixels =
        img.interpolation() == ImageInterpolation::Nearest && !img.node_aligned();
    constexpr double MAX_RASTER = 2048.0;
    const auto       w      = static_cast<uint32_t>(cell_pixels ? static_cast<double>(img.cols())
                                                     : std::clamp(std::ceil(sw), 1.0, MAX_RASTER));
    const auto       h      = static_cast<uint32_t>(cell_pixels ? static_cast<double>(img.rows())
                                                     : std::clamp(std::ceil(sh), 1.0, MAX_RASTER));
    const auto       pixels = rasterize_image(img, w, h, (sx1 < sx0), (sy1 > sy0));
    c.w.image(6, left, top, sw, sh, pixels, w, h, cell_pixels, alpha, "image");

    // Heatmap cell values (render_geometry.cpp: same size gates and contrast rule).
    if (!img.show_values() || !img.has_colormap() || img.cols() * img.rows() > 40000)
        return;
    const double cell_w = sw / static_cast<double>(img.cols());
    const double cell_h = sh / static_cast<double>(img.rows());
    if (!(cell_w >= 12.0) || !(cell_h >= TICK_FONT_PX + 2.0))
        return;
    const auto lut  = image_colormap::build_lut(img.cmap(), img.levels());
    const auto vals = img.data();
    for (size_t r = 0; r < img.rows(); ++r)
    {
        for (size_t col = 0; col < img.cols(); ++col)
        {
            const float v = vals[r * img.cols() + col];
            if (!std::isfinite(v))
                continue;
            double cx = 0.0;
            double cy = 0.0;
            img.cell_center(col, r, cx, cy);
            const double px = m.map_x(cx);
            const double py = m.map_y(cy);
            if (px < m.vp_x || px > m.vp_x + m.vp_w || py < m.vp_y || py > m.vp_y + m.vp_h)
                continue;
            const std::string text = std::format("{:.{}f}", v, img.value_decimals());
            if (measure_text_width(text, TICK_FONT_PX) > cell_w - 2.0)
                continue;
            const float t = image_colormap::normalized(v, img.vmin(), img.vmax());
            const Color cc =
                image_colormap::lut_color(lut, image_colormap::lut_index(t, lut.size() / 4));
            const float lum = 0.2126f * cc.r + 0.7152f * cc.g + 0.0722f * cc.b;
            const Color tc =
                lum > 0.5f ? Color{0.102f, 0.102f, 0.102f, 1.0f} : Color{1.0f, 1.0f, 1.0f, 1.0f};
            emit_text(c.w, text, px, py, TICK_FONT_PX, tc, "middle", VAlign::Middle);
        }
    }
}

// ContourSeries: one path per level in its colormap colour (or all levels in
// the series colour).
void emit_contour_series(SceneContext&        c,
                         const ContourSeries& ct,
                         const DataToSvg&     m,
                         const Color&         col,
                         float                alpha)
{
    const auto& style = ct.plot_style();
    if (!style.has_line() || ct.point_count() < 2)
        return;
    if (!ct.uses_colormap())
    {
        emit_stroke_path(c,
                         polyline_path(ct.x_data(), ct.y_data(), m, 0.0, 0.0),
                         "contour",
                         col,
                         alpha,
                         ct.width(),
                         style.line_style);
        return;
    }
    for (const auto& r : ct.level_ranges())
    {
        const auto x = ct.x_data().subspan(r.first_point, r.point_count);
        const auto y = ct.y_data().subspan(r.first_point, r.point_count);
        emit_stroke_path(c,
                         polyline_path(x, y, m, 0.0, 0.0),
                         "contour",
                         ct.level_color(r.level),
                         alpha,
                         ct.width(),
                         style.line_style);
    }
}

// Emits a fitted plot label; a shortened one keeps its full text as a hover tooltip.
// `font_px` is the size of the fit's tier (AxisStyle size), before its shrink factor.
void emit_fitted_label(VectorWriter&      w,
                       const FittedLabel& fit,
                       float              font_px,
                       const std::string& full_text,
                       double             x,
                       double             y,
                       const Color&       col,
                       const char*        anchor,
                       VAlign             valign,
                       const TextExtra&   extra = {})
{
    if (fit.text.empty())
        return;
    if (fit.truncated)
    {
        VectorGroup g;
        g.indent  = 4;
        g.tooltip = full_text;
        w.begin_group(g);
    }
    emit_text(w, fit.text, x, y, font_px * fit.scale, col, anchor, valign, extra);
    if (fit.truncated)
        w.end_group();
}

// ─── Legend ─────────────────────────────────────────────────────────────────

enum class SwatchKind
{
    Line,
    Marker,
    Fill,
    Stem
};

struct LegendEntry
{
    std::string label;
    SwatchKind  kind;
    Color       color;
    float       alpha;
    float       fill_alpha  = 1.0f;
    LineStyle   line_style  = LineStyle::Solid;
    float       line_width  = 2.0f;
    MarkerStyle marker      = MarkerStyle::None;
    float       marker_size = 6.0f;
};

LegendEntry legend_entry_for(const Series& s, const SvgStyle& st)
{
    LegendEntry e{s.label(), SwatchKind::Fill, theme_series_color(s, st), series_alpha(s)};
    const auto& style = s.plot_style();
    if (auto* ls = dynamic_cast<const LineSeries*>(&s))
    {
        e.kind        = style.has_line() ? SwatchKind::Line : SwatchKind::Marker;
        e.line_style  = style.line_style;
        e.line_width  = ls->width();
        e.marker      = style.marker_style;
        e.marker_size = style.marker_size;
    }
    else if (auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
    {
        e.kind       = SwatchKind::Line;
        e.line_width = l3->width();
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        e.kind        = SwatchKind::Marker;
        e.marker      = legend_scatter_marker(style.marker_style, st);
        e.marker_size = sc->size();
        if (sc->has_colormap())
            e.color = scatter_colormap(sc->cmap(), 0.5f);
    }
    else if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        // Legend draws the 3D default dot without its edge tint: a plain disc.
        e.kind        = SwatchKind::Marker;
        e.marker      = scatter_marker(s3->marker_style(), false, st).style;
        e.marker_size = s3->size();
        if (s3->has_colormap())
            e.color = s3->cmap().sample(0.5f);
    }
    else if (dynamic_cast<const StemSeries*>(&s))
        e.kind = SwatchKind::Stem;
    else if (auto* band = dynamic_cast<const BandSeries*>(&s))
        e.fill_alpha = band->fill_opacity();
    else if (auto* surf = dynamic_cast<const SurfaceSeries*>(&s))
    {
        if (surf->colormap_type() != ColormapType::None)
            e.color = surf->cmap().sample(0.5f);
        if (surf->wireframe())
        {
            e.kind       = SwatchKind::Line;
            e.line_width = 1.5f;
        }
    }
    else if (auto* mesh = dynamic_cast<const MeshSeries*>(&s); mesh && mesh->wireframe())
    {
        e.kind       = SwatchKind::Line;
        e.line_width = 1.5f;
    }
    else if (auto* bar = dynamic_cast<const BarSeries*>(&s))
        e.fill_alpha = bar->fill_alpha();
    else if (auto* hist = dynamic_cast<const HistogramSeries*>(&s))
        e.fill_alpha = hist->fill_alpha();
    else if (auto* box = dynamic_cast<const BoxPlotSeries*>(&s))
        e.fill_alpha = box->fill_alpha();
    else if (auto* violin = dynamic_cast<const ViolinSeries*>(&s))
        e.fill_alpha = violin->fill_alpha();
    else if (dynamic_cast<const ShapeSeries*>(&s))
        e.fill_alpha = 0.50f;
    return e;
}

// Longest UTF-8 prefix of `text` (cut on codepoint boundaries, trailing
// spaces trimmed) that fits `max_w` together with an ellipsis; the text
// itself if it already fits, empty if not even the ellipsis does.
std::string fit_label(std::string_view text, float max_w, float font_px, bool& truncated)
{
    truncated = false;
    if (measure_text_width(text, font_px) <= max_w)
        return std::string(text);
    truncated                           = true;
    constexpr std::string_view ellipsis = "\xE2\x80\xA6";
    std::vector<size_t>        ends;   // byte length of each codepoint prefix
    for (size_t i = 0; i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) & 0xC0u) != 0x80u)
            ends.push_back(i);
    if (ends.empty())
        return {};
    const bool is_math   = mathtext::is_math_text(text);
    auto       candidate = [&](size_t k)
    {
        size_t len = ends[k];
        while (len > 0 && text[len - 1] == ' ')
            --len;
        std::string out(text.substr(0, len));
        if (is_math)
            mathtext::close_truncated(out);
        out.append(ellipsis);
        return out;
    };
    if (measure_text_width(candidate(0), font_px) > max_w)
        return {};
    size_t lo = 0, hi = ends.size() - 1;   // ends.back() + rest is the full text
    while (lo < hi)
    {
        const size_t mid = (lo + hi + 1) / 2;
        if (measure_text_width(candidate(mid), font_px) <= max_w)
            lo = mid;
        else
            hi = mid - 1;
    }
    return candidate(lo);
}

void emit_legend(SceneContext&       c,
                 const AxesBase&     axes,
                 const Rect&         vp,
                 const LegendConfig& requested)
{
    if (!requested.visible || requested.position == LegendPosition::None)
        return;
    // A Best legend the figure layout moved outside (legend_layout::auto_outside).
    LegendConfig cfg            = requested;
    cfg.position                = legend_layout::effective_position(axes, requested);
    const SvgStyle&          st = c.style;
    std::vector<LegendEntry> entries;
    // Hidden series are not drawn, so they get no legend entry either.  A
    // twinx() twin's series follow its host's (legend_layout::legend_entries).
    for (const Series* s : legend_layout::legend_entries(axes))
    {
        if (s->visible())
        {
            entries.push_back(legend_entry_for(*s, st));
            entries.back().label = legend_layout::entry_label(axes, *s);
        }
    }
    if (entries.empty())
        return;

    // Explicit sizes are honoured exactly (no shrink-to-fit); see the font
    // size rule at legend_layout::compute_static_grid.
    const float     font_px  = cfg.font_size > 0.0f ? cfg.font_size : 12.5f;
    const float     pad_x    = cfg.padding + 2.0f;
    const float     pad_y    = cfg.padding;
    const float     row_h    = font_px + 6.0f;
    constexpr float swatch_w = 22.0f;
    constexpr float gap      = 6.0f;
    constexpr float margin   = 12.0f;
    constexpr float col_gap  = 14.0f;

    float max_label_w = 0.0f;
    for (const auto& e : entries)
        max_label_w = std::max(max_label_w, measure_text_width(e.label, font_px));
    const int   n          = static_cast<int>(entries.size());
    const float overflow_w = measure_text_width(legend_layout::overflow_text(n), font_px);
    // A static export cannot scroll: the same legend_layout::compute_legend_grid
    // policy as the GPU/PNG legend (tighter rows, then a "+N more" cell, and an
    // inside legend capped to a share of the plot area), and
    // the box (and every label) stays inside the axes (audit S03/S04).
    // OutsideRight lays out in the strip reserved right of the axes.
    const bool  outside = cfg.position == LegendPosition::OutsideRight;
    const Rect  area    = outside ? legend_layout::legend_area(axes, cfg.position) : vp;
    const auto  grid    = legend_layout::compute_legend_grid(n,
                                                         swatch_w + gap + max_label_w,
                                                         row_h,
                                                         font_px + 2.0f,
                                                         overflow_w,
                                                         pad_x,
                                                         pad_y,
                                                         col_gap,
                                                         area,
                                                         cfg.position);
    const float w       = grid.width;
    const float h       = grid.height;
    const float col_w   = legend_layout::column_width(grid, pad_x, col_gap);
    if (grid.rows <= 0 || !legend_layout::fits(area, w, h, cfg.position))
        return;   // not even one row fits this (tiny) axes

    LegendPosition pos = cfg.position;
    if (pos == LegendPosition::Best)
    {
        if (auto* a2 = dynamic_cast<const Axes*>(&axes))
            pos = legend_layout::choose_best_corner(*a2, vp, w, h, margin, LegendPosition::None);
        else
            pos = legend_layout::resolve_position(axes, vp, w, h, LegendPosition::Best);
    }
    const Rect r = legend_layout::place(area, pos, w, h);

    // Same rule as LegendInteraction (LegendConfig::uses_bg_color / uses_border_color).
    const Color bg     = cfg.uses_bg_color() ? cfg.bg_color : st.legend_bg;
    const Color border = cfg.uses_border_color() ? cfg.border_color : st.legend_border;
    c.w.begin_group(named_group(4, "legend"));
    {
        VectorStyle box          = fill_style(bg, bg.a * 0.92f);
        box.stroke               = VectorPaint::rgb(border);
        box.stroke_opacity       = border.a;
        box.stroke_width         = 1.0f;
        box.opacity_before_width = true;
        c.w.rect(6, r.x, r.y, w, h, 6.0, box);
    }

    // Custom box fill: labels switch to a contrasting ink when theirs is unreadable.
    const Color label_ink  = cfg.uses_bg_color()
                                 ? legend_layout::label_ink(st.text_secondary,
                                                           Color{bg.r, bg.g, bg.b, bg.a * 0.92f},
                                                           st.background)
                                 : st.text_secondary;
    const float label_w    = col_w - swatch_w - gap + 0.5f;   // 0.5: float slack
    auto        swatch_use = [&](const LegendEntry& e, float lo, float hi, float x, float y)
    {
        VectorStyle s;
        s.color   = e.color;
        s.opacity = e.alpha;
        c.w.use_marker(6, c.marker_symbol(e.marker, std::clamp(e.marker_size, lo, hi)), x, y, s);
    };
    for (size_t i = 0; i < static_cast<size_t>(grid.shown); ++i)
    {
        const auto& e   = entries[i];
        const int   idx = static_cast<int>(i);
        const int   col = idx / grid.rows;
        const int   row = idx % grid.rows;
        const float ex  = r.x + pad_x + static_cast<float>(col) * (col_w + col_gap);
        const float ey  = r.y + pad_y + (static_cast<float>(row) + 0.5f) * grid.cell_h;
        const float cx  = ex + swatch_w * 0.5f;

        switch (e.kind)
        {
            case SwatchKind::Line:
            {
                const float lw = std::clamp(e.line_width, 1.0f, 4.0f);
                VectorStyle s  = stroke_style(e.color, lw, e.alpha);
                s.dash         = dash_array(e.line_style, std::min(lw, 1.5f));
                s.cap          = VectorLineCap::Round;
                c.w.line(6, ex, ey, ex + swatch_w, ey, s);
                if (e.marker != MarkerStyle::None)
                    swatch_use(e, 4.0f, 10.0f, cx, ey);
                break;
            }
            case SwatchKind::Marker:
                swatch_use(e, 5.0f, 10.0f, cx, ey);
                break;
            case SwatchKind::Stem:
                c.w.line(6, cx, ey + 6.0f, cx, ey - 3.0f, stroke_style(e.color, 1.5f, e.alpha));
                c.w.circle(6, cx, ey - 3.0f, 3.0, fill_style(e.color, e.alpha));
                break;
            case SwatchKind::Fill:
            {
                VectorStyle s    = fill_style(e.color, e.alpha * std::max(e.fill_alpha, 0.35f));
                s.cls            = "swatch-fill";
                s.stroke         = VectorPaint::rgb(e.color);
                s.stroke_width   = 1.0f;
                s.stroke_opacity = e.alpha;
                c.w.rect(6, ex + 3.0f, ey - 5.0f, swatch_w - 6.0f, 10.0, 2.0, s);
                break;
            }
        }
        bool              truncated = false;
        const std::string label     = fit_label(e.label, label_w, font_px, truncated);
        if (truncated)   // full text as a hover tooltip in SVG viewers
        {
            VectorGroup g;
            g.indent  = 6;
            g.tooltip = e.label;
            c.w.begin_group(g);
        }
        emit_text(c.w, label, ex + swatch_w + gap, ey, font_px, label_ink, "start", VAlign::Middle);
        if (truncated)
            c.w.end_group();
    }
    if (grid.overflow > 0)
    {
        // Every hidden entry's name (uncapped: a static file has no other
        // way to show them) as the cell's accessible name / hover tooltip in
        // SVG viewers; the visible cell keeps the plain "+N more" text.
        std::vector<std::string> labels;
        labels.reserve(entries.size());
        for (const auto& e : entries)
            labels.push_back(e.label);
        std::string tip;
        for (const auto& line :
             legend_layout::overflow_tooltip_lines(labels, grid.shown, static_cast<int>(n)))
            tip += (tip.empty() ? "" : "\n") + line;
        VectorGroup og = named_group(6, "legend-overflow");
        og.tooltip     = tip;
        c.w.begin_group(og);
        const int idx = grid.shown;
        emit_text(c.w,
                  legend_layout::overflow_text(grid.overflow),
                  r.x + pad_x + static_cast<float>(idx / grid.rows) * (col_w + col_gap),
                  r.y + pad_y + (static_cast<float>(idx % grid.rows) + 0.5f) * grid.cell_h,
                  font_px,
                  label_ink,
                  "start",
                  VAlign::Middle);
        c.w.end_group();
    }
    c.w.end_group();
}

// ─── 2D axes ────────────────────────────────────────────────────────────────

int clip_rect(SceneContext& c, const Rect& vp)
{
    return c.w.define_clip_rect(vp.x, vp.y, vp.w, vp.h);
}

// Minor grid / tick values (data space) of one axis; lo / hi are axis-space
// limits (render_geometry.cpp).
std::vector<double> minor_values(ScaleType sc, const std::vector<double>& t, double lo, double hi)
{
    return minor_tick_values(sc, t, from_axis_space(sc, lo), from_axis_space(sc, hi));
}

void emit_grid_2d(SceneContext& c, const Axes& axes, const DataToSvg& m)
{
    if (!axes.grid_enabled())
        return;
    const auto&  as      = axes.axis_style();
    const auto   x_ticks = axes.compute_x_ticks();
    const auto   y_ticks = axes.compute_y_ticks();
    const double top     = m.vp_y;
    const double bottom  = m.vp_y + m.vp_h;
    const double left    = m.vp_x;
    const double right   = m.vp_x + m.vp_w;

    auto emit_lines =
        [&](const std::vector<double>& xs, const std::vector<double>& ys, const Color& col, float w)
    {
        std::string d;
        for (double v : xs)
        {
            const double px = m.map_x(v);
            if (px < left - 0.5 || px > right + 0.5)
                continue;
            d += 'M';
            put_num(d, px);
            d += ' ';
            put_num(d, top);
            d += 'V';
            put_num(d, bottom);
        }
        for (double v : ys)
        {
            const double py = m.map_y(v);
            if (py < top - 0.5 || py > bottom + 0.5)
                continue;
            d += 'M';
            put_num(d, left);
            d += ' ';
            put_num(d, py);
            d += 'H';
            put_num(d, right);
        }
        if (d.empty())
            return;
        VectorStyle s = stroke_style(col, w, col.a);
        s.fill        = VectorPaint::none();
        c.w.path(6, d, s);
    };

    c.w.begin_group(named_group(4, "grid"));
    // Log axes: minor lines at 2..9 x 10^k / 1.25..1.75 x 2^k (render_geometry.cpp).
    if (axes.minor_grid_enabled())
        emit_lines(minor_values(m.xscale, x_ticks.positions, m.x_min, m.x_max),
                   minor_values(m.yscale, y_ticks.positions, m.y_min, m.y_max),
                   c.style.grid_minor,
                   std::max(1.0f, as.grid_width * 0.5f));
    emit_lines(x_ticks.positions,
               y_ticks.positions,
               as.grid_color.a > 0.0f ? as.grid_color : c.style.grid_major,
               as.grid_width);
    c.w.end_group();
}

// Axes::text / Axes::annotate annotations, clipped to the plot area.
void emit_annotations(SceneContext& c, const Axes& axes, const DataToSvg& m, int clip)
{
    if (axes.annotations().empty())
        return;

    VectorGroup ag = named_group(4, "annotations");
    ag.clip        = clip;
    c.w.begin_group(ag);
    for (const auto& ann : axes.annotations())
    {
        if (!ann || !ann->visible() || ann->text().empty())
            continue;
        const auto ax = static_cast<float>(m.map_x(ann->x()));
        const auto ay = static_cast<float>(m.map_y(ann->y()));
        if (!std::isfinite(ax) || !std::isfinite(ay))
            continue;

        // Unset colour follows the theme text colour, as in the renderer.
        const Color col = ann->color().value_or(c.style.text_primary);
        const float fs  = ann->font_size() > 0.0f ? ann->font_size() : LABEL_FONT_PX;
        const float w   = measure_text_width(ann->text(), fs);
        const float h   = 1.2f * fs;
        const auto  box = annotation_layout::text_box(ax, ay, w, h, ann->halign(), ann->valign());

        // Background box (rotated with the text), as in the renderer.
        if (ann->bbox())
        {
            const auto& bb = *ann->bbox();
            const auto  q  = annotation_layout::rotate_box(annotation_layout::padded(box, bb.pad),
                                                         ax,
                                                         ay,
                                                         ann->rotation());
            const VectorPoint quad[4] = {{q.x[0], q.y[0]},
                                         {q.x[1], q.y[1]},
                                         {q.x[2], q.y[2]},
                                         {q.x[3], q.y[3]}};
            const Color       fill    = bb.fill.value_or(c.style.background);
            VectorStyle       bs      = fill_style(fill, bb.fill ? fill.a : 0.9f);
            if (bb.edge_width > 0.0f)
            {
                const Color edge  = bb.edge.value_or(c.style.axis_line);
                bs.stroke         = VectorPaint::rgb(edge);
                bs.stroke_width   = bb.edge_width;
                bs.stroke_opacity = bb.edge ? edge.a : 0.5f;
            }
            c.w.polygon(6, quad, bs);
        }

        if (ann->has_arrow())
        {
            annotation_layout::Arrow g;
            const auto               tx = static_cast<float>(m.map_x(ann->arrow_x()));
            const auto               ty = static_cast<float>(m.map_y(ann->arrow_y()));
            if (std::isfinite(tx) && std::isfinite(ty)
                && annotation_layout::arrow_geometry(
                    annotation_layout::annotation_extent(*ann, ax, ay, w, h),
                    tx,
                    ty,
                    g))
            {
                VectorStyle ls          = stroke_style(col, 1.3f, col.a);
                ls.opacity_before_width = true;
                c.w.line(6, g.sx, g.sy, g.ex, g.ey, ls);
                const VectorPoint head[3] = {{g.tx, g.ty}, {g.lx, g.ly}, {g.rx, g.ry}};
                c.w.polygon(6, head, fill_style(col, col.a));
            }
        }

        // Baseline sits ~0.25 em above the bottom of the 1.2 em line box.
        VectorText t;
        t.indent  = 6;
        t.cls     = "annotation";
        t.text    = ann->text();
        t.x       = ax;
        t.y       = box.y1 - 0.25f * fs;
        t.font_px = fs;
        t.color   = col;
        t.anchor  = static_cast<VectorAnchor>(std::clamp(static_cast<int>(ann->halign()), 0, 2));
        if (ann->rotation() != 0.0f)
        {
            // SVG rotates clockwise; the annotation's rotation is counter-clockwise.
            t.rotated = true;
            t.rot_deg = -ann->rotation();
            t.rot_x   = ax;
            t.rot_y   = ay;
        }
        if (ann->halo() && ann->halo_width() > 0.0f)
        {
            t.halo       = true;
            t.halo_color = ann->halo_color().value_or(c.style.background);
            t.halo_width = ann->halo_width();
        }
        c.w.text(t);
    }
    c.w.end_group();
}

void emit_axes_2d(SceneContext& c, const Axes& axes, const LegendConfig& legend)
{
    const Rect vp = axes.viewport();
    // A twinx() twin: its series and its y axis on the right; the host draws
    // the x axis, grid, border and the shared legend.
    const bool right_y = axes.is_twin();
    if (!(vp.w >= 1.0f) || !(vp.h >= 1.0f))
        return;
    // Grouped / stacked bars: same layout as on screen (before the limits,
    // which may be fixed and then skip the data extent that also syncs it).
    axes.sync_bar_layout();
    const SvgStyle& st   = c.style;
    const auto      xlim = axis_space_limits(axes.xscale(), axes.x_limits());
    const auto      ylim = axis_space_limits(axes.yscale(), axes.y_limits());
    const DataToSvg m{vp.x,
                      vp.y,
                      vp.w,
                      vp.h,
                      xlim.min,
                      xlim.max,
                      ylim.min,
                      ylim.max,
                      axes.xscale(),
                      axes.yscale()};

    c.w.begin_group(named_group(2, "axes"));
    emit_grid_2d(c, axes, m);

    // Series data, clipped to the plot area.
    const int   clip = clip_rect(c, vp);
    VectorGroup sg   = named_group(4, "series");
    sg.clip          = clip;
    c.w.begin_group(sg);
    for (const auto& sp : axes.series())
    {
        // Match the renderer: hidden series are not drawn.
        if (sp && sp->visible())
            emit_series_2d(c, *sp, m);
    }
    c.w.end_group();

    // Text annotations (above the series, clipped to the plot area).
    emit_annotations(c, axes, m, clip);

    // Border and tick marks (axis_line colour, render_geometry.cpp).  Text
    // sizes / colours from the AxisStyle (unset → theme), as in the renderer.
    const auto&           as      = axes.axis_style();
    const AxisTextMetrics tm      = axis_text_metrics(axes);
    const float           tl      = tm.tick_length;
    const float           tick_px = tm.tick_px;
    const Color tick_col  = axis_color_is_set(as.tick_color) ? as.tick_color : st.tick_label;
    const Color label_col = axis_color_is_set(as.label_color) ? as.label_color : st.text_secondary;
    const auto  axes_label_width = [&tm](const std::string& t, LabelFont f)
    { return measure_text_width(t, tm.font_px(f)); };
    // The title is fitted at sizes no larger than its own (AxisTextMetrics::title_font_px).
    const auto title_width = [&tm](const std::string& t, LabelFont f)
    { return measure_text_width(t, tm.title_font_px(f)); };
    auto x_ticks = axes.compute_x_ticks();
    if (right_y)
        x_ticks = TickResult{};
    const auto y_ticks = axes.compute_y_ticks();
    // Inner axes of a shared column / row draw no tick labels (figure layout).
    const TickResult  no_ticks;
    const TickResult& x_tick_text = axes.x_tick_labels_visible() ? x_ticks : no_ticks;
    const TickResult& y_tick_text = axes.y_tick_labels_visible() ? y_ticks : no_ticks;
    {
        std::string d;
        if (right_y && axes.twin_host()->despined())
        {
            d += 'M';
            put_num(d, vp.x + vp.w);
            d += ' ';
            put_num(d, vp.y);
            d += 'V';
            put_num(d, vp.y + vp.h);
        }
        if (axes.border_enabled() && axes.despined())
        {
            // Left and bottom axis lines only.
            d += 'M';
            put_num(d, vp.x);
            d += ' ';
            put_num(d, vp.y);
            d += 'V';
            put_num(d, vp.y + vp.h);
            d += 'H';
            put_num(d, vp.x + vp.w);
        }
        else if (axes.border_enabled())
        {
            d += 'M';
            put_num(d, vp.x);
            d += ' ';
            put_num(d, vp.y);
            d += 'H';
            put_num(d, vp.x + vp.w);
            d += 'V';
            put_num(d, vp.y + vp.h);
            d += 'H';
            put_num(d, vp.x);
            d += 'Z';
        }
        // Tick marks point out of the plot area, or into it (TickDirection::In).
        const float dir = axes.tick_direction() == TickDirection::In ? -1.0f : 1.0f;
        auto        tick_marks =
            [&](const std::vector<double>& xs, const std::vector<double>& ys, float len)
        {
            for (double p : xs)
            {
                const double px = m.map_x(p);
                if (px < vp.x - 0.5 || px > vp.x + vp.w + 0.5)
                    continue;
                d += 'M';
                put_num(d, px);
                d += ' ';
                put_num(d, vp.y + vp.h);
                d += 'v';
                put_num(d, len * dir);
            }
            for (double p : ys)
            {
                const double py = m.map_y(p);
                if (py < vp.y - 0.5 || py > vp.y + vp.h + 0.5)
                    continue;
                d += 'M';
                put_num(d, right_y ? vp.x + vp.w : vp.x);
                d += ' ';
                put_num(d, py);
                d += 'h';
                put_num(d, (right_y ? len : -len) * dir);
            }
        };
        if (tl > 0.0f)
        {
            tick_marks(x_ticks.positions, y_ticks.positions, tl);
            if (axes.minor_ticks_enabled())
                tick_marks(minor_values(m.xscale, x_ticks.positions, m.x_min, m.x_max),
                           minor_values(m.yscale, y_ticks.positions, m.y_min, m.y_max),
                           tl * MINOR_TICK_LENGTH_RATIO);
        }
        if (!d.empty())
        {
            VectorStyle s = stroke_style(st.axis_line, 1.0f, st.axis_line.a);
            s.cls         = "axis";
            s.fill        = VectorPaint::none();
            c.w.path(4, d, s);
        }
    }

    // Tick labels, skipping ones that would overlap (as the renderer does).
    const float tick_padding     = tm.px(5.0f);
    float       max_y_tick_width = 0.0f;
    c.w.begin_group(named_group(4, "tick-labels"));
    {
        float last_right = -1e30f;
        for (size_t i = 0; i < x_tick_text.positions.size() && i < x_tick_text.labels.size(); ++i)
        {
            const auto  px = static_cast<float>(m.map_x(x_tick_text.positions[i]));
            const float w  = measure_text_width(x_tick_text.labels[i], tick_px);
            if (i > 0 && px - w * 0.5f < last_right + tm.px(6.0f))
                continue;
            emit_text(c.w,
                      x_tick_text.labels[i],
                      px,
                      vp.y + vp.h + tl + tick_padding,
                      tick_px,
                      tick_col,
                      "middle",
                      VAlign::Top);
            last_right = px + w * 0.5f;
        }
    }
    {
        float     last_bottom = -1e30f;
        const int n =
            static_cast<int>(std::min(y_tick_text.positions.size(), y_tick_text.labels.size()));
        for (int i = n - 1; i >= 0; --i)
        {
            const auto idx = static_cast<size_t>(i);
            const auto py  = static_cast<float>(m.map_y(y_tick_text.positions[idx]));
            if (py - tick_px * 0.5f < last_bottom + tm.px(4.0f) && i < n - 1)
                continue;
            emit_text(c.w,
                      y_tick_text.labels[idx],
                      right_y ? vp.x + vp.w + tl + tick_padding : vp.x - tl - tick_padding,
                      py,
                      tick_px,
                      tick_col,
                      right_y ? "start" : "end",
                      VAlign::Middle);
            last_bottom = py + tick_px * 0.5f;
            max_y_tick_width =
                std::max(max_y_tick_width, measure_text_width(y_tick_text.labels[idx], tick_px));
        }
    }
    // Shared offset / multiplier of the tick labels ("x10^-6", "+1.7x10^9"):
    // x below the right end of the tick labels, y above the top of the axis
    // (render_geometry.cpp).
    const float x_label_row = vp.y + vp.h + tl + tick_padding + tick_px + tm.px(4.0f);
    // The offsets share their rows with the X label / title: keep their width free.
    const float x_offset_reserve =
        x_tick_text.offset_label.empty()
            ? 0.0f
            : offset_annotation_reserve(measure_text_width(x_tick_text.offset_label, tick_px));
    const float y_offset_reserve =
        y_tick_text.offset_label.empty()
            ? 0.0f
            : offset_annotation_reserve(measure_text_width(y_tick_text.offset_label, tick_px));
    if (!x_tick_text.offset_label.empty())
        emit_text(c.w,
                  x_tick_text.offset_label,
                  vp.x + vp.w,
                  x_label_row,
                  tick_px,
                  tick_col,
                  "end",
                  VAlign::Top);
    if (!y_tick_text.offset_label.empty())
        emit_text(c.w,
                  y_tick_text.offset_label,
                  right_y ? vp.x + vp.w : vp.x,
                  vp.y - tm.px(4.0f),
                  tick_px,
                  tick_col,
                  right_y ? "end" : "start",
                  VAlign::Bottom);
    c.w.end_group();

    // Axis labels and title, fitted by the rules shared with the GPU/raster text path
    // (core/label_layout): the X label and title keep clear of the offsets on their rows,
    // the rotated Y label fits the axes height, and long labels are shortened instead of
    // running into neighbouring subplots or past the image edge.
    if (!axes.get_xlabel().empty())
    {
        const FittedLabel fit =
            fit_axes_xlabel(axes.get_xlabel(), vp.w, x_offset_reserve, axes_label_width);
        const CenteredLabelSlot slot = centered_label_slot(vp.x, vp.w, 0.0f, x_offset_reserve);
        const float cx = centered_label_x(vp.x, vp.w, slot, axes_label_width(fit.text, fit.font));
        emit_fitted_label(c.w,
                          fit,
                          tm.font_px(fit.font),
                          axes.get_xlabel(),
                          cx,
                          x_label_row,
                          label_col,
                          "middle",
                          VAlign::Top);
    }
    if (!axes.get_ylabel().empty())
    {
        const FittedLabel fit = fit_axes_ylabel(axes.get_ylabel(), vp.h, axes_label_width);
        const float       out =
            tl + tick_padding + max_y_tick_width + tm.px(6.0f) + tm.font_px(fit.font) * 0.5f;
        const float cx = right_y ? vp.x + vp.w + out : vp.x - out;
        const float cy = vp.y + vp.h * 0.5f;
        emit_fitted_label(c.w,
                          fit,
                          tm.font_px(fit.font),
                          axes.get_ylabel(),
                          cx,
                          cy,
                          label_col,
                          "middle",
                          VAlign::Middle,
                          TextExtra{false, true, cx, cy});
    }
    if (!axes.get_title().empty())
    {
        const FittedLabel fit =
            fit_axes_title(axes.get_title(), vp.w, y_offset_reserve, title_width);
        const CenteredLabelSlot slot = centered_label_slot(vp.x, vp.w, y_offset_reserve, 0.0f);
        const float             cx =
            centered_label_x(vp.x, vp.w, slot, title_width(fit.text, fit.font) * fit.scale);
        emit_fitted_label(
            c.w,
            fit,
            tm.title_font_px(fit.font),
            axes.get_title(),
            cx,
            std::max(2.0f, vp.y - tm.title_font_px(fit.font) * fit.scale - tick_padding),
            st.text_primary,
            "middle",
            VAlign::Top,
            TextExtra{true});
    }

    // ShapeSeries text annotations (data-space labels).
    static constexpr const char* anchors[] = {"start", "middle", "end"};
    static constexpr VAlign      valigns[] = {VAlign::Top, VAlign::Middle, VAlign::Bottom};
    for (const auto& sp : axes.series())
    {
        auto* shape_src = dynamic_cast<const ShapeSeries*>(sp.get());
        if (!shape_src || !shape_src->visible())
            continue;
        std::unique_ptr<ShapeSeries> shape_copy;
        const ShapeSeries*           shape = fresh_geometry(shape_src, shape_copy, true);
        const Color                  sc    = theme_series_color(*shape, st);
        for (const auto& ann : shape->text_annotations())
        {
            Color tc = ann.text_color.a > 0.01f ? ann.text_color : sc;
            tc.a *= shape->opacity();
            emit_text(c.w,
                      ann.content,
                      m.map_x(shape->x_offset() + ann.x),
                      m.map_y(shape->y_offset() + ann.y),
                      ann.font_size > 0.0f ? ann.font_size : LABEL_FONT_PX,
                      tc,
                      anchors[std::clamp(ann.align, 0, 2)],
                      valigns[std::clamp(ann.valign, 0, 2)]);
        }
    }

    if (const Axes* twin = axes.twin())
        emit_axes_2d(c, *twin, legend);
    if (!right_y)
        emit_legend(c, axes, vp, legend);
    c.w.end_group();
}

// ─── 3D axes ────────────────────────────────────────────────────────────────

// Screen-space primitive for painter's-algorithm sorting.
struct Prim3D
{
    enum Kind : uint8_t
    {
        Triangle,
        Segment,
        Marker
    };
    float    depth = 0.0f;   // NDC depth, larger = farther
    uint32_t group = 0;      // index into the style groups
    Kind     kind  = Segment;
    float    p[6]{};
    Color    color;   // triangle fill / per-segment stroke
    bool     has_color = false;
    // Per-primitive opacity (surface colormap alpha); it replaces the group's
    // opacity in SVG/PDF inheritance, so it already includes the series alpha.
    float opacity = 1.0f;
    int   symbol  = -1;   // Marker: own marker id (per-point size), -1 = the group's
};

// Style shared by consecutive primitives of one series.
struct Group3D
{
    VectorStyle style;
    int         symbol      = -1;      // marker id (markers)
    bool        seam_stroke = false;   // stroke triangles in their fill colour
};

// Style of a lit triangle group (surface / mesh / shape3d): opaque groups stroke
// each triangle in its own fill colour to hide anti-aliasing seams.
VectorStyle lit_group_style(std::string_view cls, float alpha, bool opaque)
{
    VectorStyle s;
    s.cls          = cls;
    s.fill_opacity = alpha;
    if (opaque)
    {
        s.stroke_width = 0.6f;
        s.join         = VectorLineJoin::Round;
    }
    return s;
}

// Style of a stroked 3D line group.
VectorStyle stroke_group_style(std::string_view cls, const Color& col, float width, float alpha)
{
    VectorStyle s = stroke_style(col, width, alpha);
    s.cls         = cls;
    s.fill        = VectorPaint::none();
    return s;
}

struct Projector3D
{
    mat4 mvp;
    mat4 model;
    Rect vp;

    // Data-space point -> screen pixel + NDC depth.  False if behind the camera.
    bool project(double x, double y, double z, float& sx, float& sy, float& depth) const
    {
        const auto  fx = static_cast<float>(x);
        const auto  fy = static_cast<float>(y);
        const auto  fz = static_cast<float>(z);
        const auto& m  = mvp.m;
        const float cx = m[0] * fx + m[4] * fy + m[8] * fz + m[12];
        const float cy = m[1] * fx + m[5] * fy + m[9] * fz + m[13];
        const float cz = m[2] * fx + m[6] * fy + m[10] * fz + m[14];
        const float cw = m[3] * fx + m[7] * fy + m[11] * fz + m[15];
        if (!(cw > 0.001f) || !std::isfinite(cx) || !std::isfinite(cy))
            return false;
        sx    = vp.x + (cx / cw + 1.0f) * 0.5f * vp.w;
        sy    = vp.y + (cy / cw + 1.0f) * 0.5f * vp.h;
        depth = cz / cw;
        return true;
    }

    // Data-space point -> normalized box ("world") space.
    [[nodiscard]] vec3 to_world(const vec3& p) const
    {
        const vec4 w = mat4_mul_vec4(model, vec4{p.x, p.y, p.z, 1.0});
        return {w.x, w.y, w.z};
    }

    [[nodiscard]] vec3 model_dir(const vec3& d) const
    {
        const auto& m = model.m;
        return vec3_normalize({m[0] * d.x + m[4] * d.y + m[8] * d.z,
                               m[1] * d.x + m[5] * d.y + m[9] * d.z,
                               m[2] * d.x + m[6] * d.y + m[10] * d.z});
    }
};

// Lit colour of one triangle, following surface3d.frag / mesh3d.frag (the
// SVG keeps its own copy of the model so it never depends on renderer state).
// The shader lights every fragment with the interpolated vertex normal; a
// triangle here gets the mean of that lighting at its three vertices and its
// centroid, so curved surfaces read smooth rather than faceted.
struct Lighting3D
{
    vec3  cam_pos;
    vec3  light;        // key light, normalized box space
    vec3  fill_light;   // soft fill light, normalized box space
    vec3  nm[3];        // columns of the normal matrix (inverse transpose of the model)
    float ambient   = 0.40f;
    float specular  = 0.12f;
    float shininess = 32.0f;
    bool  enabled   = true;   // Axes3D::lighting_enabled(): false draws the flat base colour

    // Data-space normal -> normalized box space (unit length), or zero.
    [[nodiscard]] vec3 world_normal(const vec3& n) const
    {
        const vec3 w = nm[0] * n.x + nm[1] * n.y + nm[2] * n.z;
        return vec3_length_sq(w) > 1e-24 ? vec3_normalize(w) : vec3{0, 0, 0};
    }

    // Shade `base` at world position `p` with unit normal `n`.
    [[nodiscard]] vec3 shade_point(const vec3& base, const vec3& p, vec3 n) const
    {
        if (!enabled)
            return base;
        const vec3 v = vec3_normalize(cam_pos - p);
        if (vec3_dot(n, v) < 0.0)
            n = n * -1.0;
        const double diffuse = std::max(vec3_dot(n, light), 0.0) * 0.55;
        const double fill    = std::max(vec3_dot(n, fill_light), 0.0) * 0.25;
        const double shade   = std::min(static_cast<double>(ambient) + diffuse + fill, 1.0);
        const vec3   h       = vec3_normalize(light + v);
        const double spec =
            std::pow(std::max(vec3_dot(n, h), 0.0), static_cast<double>(shininess)) * specular;
        const vec3 spec_col = (base * 0.65 + vec3{0.35, 0.35, 0.35}) * spec;
        const vec3 lit      = base * shade + spec_col;
        return {std::clamp(lit.x, 0.0, 1.0),
                std::clamp(lit.y, 0.0, 1.0),
                std::clamp(lit.z, 0.0, 1.0)};
    }

    // `w`: world positions, `n`: world unit normals (zero = use the face normal),
    // `base`: per-vertex base colours (rgb; alpha from base[0]).
    [[nodiscard]] Color shade(const std::array<Color, 3>& base,
                              const std::array<vec3, 3>&  w,
                              std::array<vec3, 3>         n) const
    {
        vec3 face = vec3_cross(w[1] - w[0], w[2] - w[0]);
        face      = vec3_length_sq(face) > 1e-24 ? vec3_normalize(face) : vec3{0, 0, 1};
        vec3 b[3];
        for (size_t k = 0; k < 3; ++k)
        {
            if (!(vec3_length_sq(n[k]) > 0.5))
                n[k] = face;
            b[k] = {base[k].r, base[k].g, base[k].b};
        }
        vec3 sum{0, 0, 0};
        for (size_t k = 0; k < 3; ++k)
            sum += shade_point(b[k], w[k], n[k]);
        // Centroid sample with the interpolated normal and colour.
        vec3 nc = n[0] + n[1] + n[2];
        nc      = vec3_length_sq(nc) > 1e-24 ? vec3_normalize(nc) : face;
        sum +=
            shade_point((b[0] + b[1] + b[2]) * (1.0 / 3.0), (w[0] + w[1] + w[2]) * (1.0 / 3.0), nc);
        sum = sum * 0.25;
        return Color{static_cast<float>(sum.x),
                     static_cast<float>(sum.y),
                     static_cast<float>(sum.z),
                     base[0].a};
    }
};

struct Box2
{
    float x0, y0, x1, y1;
};

bool overlaps_any(const Box2& r, const std::vector<Box2>& placed, float gap)
{
    for (const auto& o : placed)
        if (r.x0 < o.x1 + gap && r.x1 + gap > o.x0 && r.y0 < o.y1 + gap && r.y1 + gap > o.y0)
            return true;
    return false;
}

void emit_axes_3d(SceneContext& c, const Axes3D& axes, const LegendConfig& legend)
{
    const Rect vp = axes.viewport();
    if (!(vp.w >= 1.0f) || !(vp.h >= 1.0f))
        return;
    const SvgStyle& st = c.style;

    // Like the renderer, pick up orbit parameters assigned directly on the camera.
    Camera cam = axes.camera();
    cam.apply_orbit_changes();
    const float aspect = vp.w / std::max(vp.h, 1.0f);
    Projector3D pj;
    pj.model = axes.data_to_normalized_matrix();
    // Same widened projection as the raster renderer (Axes3D::projection_matrix).
    mat4        proj = cam.projection_matrix(aspect);
    const float fit  = axes.projection_fit_scale(vp);
    proj.m[0] /= fit;
    proj.m[5] /= fit;
    pj.mvp = mat4_mul(proj, mat4_mul(cam.view_matrix(), pj.model));
    pj.vp  = vp;
    // Back faces (grid planes, box edges) and tick edges, as in the renderer.
    const axes3d_box::BoxFaces faces =
        axes3d_box::compute_faces(cam, mat4_mul(proj, cam.view_matrix()));

    const auto   xlim  = axes.x_limits();
    const auto   ylim  = axes.y_limits();
    const auto   zlim  = axes.z_limits();
    const double lo[3] = {xlim.min, ylim.min, zlim.min};
    const double hi[3] = {xlim.max, ylim.max, zlim.max};

    c.w.begin_group(named_group(2, "axes axes3d"));
    {
        VectorGroup cg;
        cg.indent = 4;
        cg.clip   = clip_rect(c, vp);
        c.w.begin_group(cg);
    }

    // ── Grid planes on the back faces (behind the series) ──
    if (axes.grid_enabled())
    {
        const auto   gp      = static_cast<int>(axes.grid_planes());
        const auto   xt      = axes.compute_x_ticks().positions;
        const auto   yt      = axes.compute_y_ticks().positions;
        const auto   zt      = axes.compute_z_ticks().positions;
        const Color& g       = st.grid_major;
        const Color  blended = {g.r * 0.7f + 0.3f, g.g * 0.7f + 0.3f, g.b * 0.7f + 0.3f, 0.35f};
        std::string  d;
        auto         seg = [&](vec3 a, vec3 b)
        {
            float ax = 0, ay = 0, ad = 0, bx = 0, by = 0, bd = 0;
            if (!pj.project(a.x, a.y, a.z, ax, ay, ad) || !pj.project(b.x, b.y, b.z, bx, by, bd))
                return;
            d += 'M';
            put_num(d, ax);
            d += ' ';
            put_num(d, ay);
            d += 'L';
            put_num(d, bx);
            d += ' ';
            put_num(d, by);
        };
        const double bx = axes3d_box::back_plane(faces, 0, lo, hi);
        const double by = axes3d_box::back_plane(faces, 1, lo, hi);
        const double bz = axes3d_box::back_plane(faces, 2, lo, hi);
        if (gp & static_cast<int>(Axes3D::GridPlane::XY))
        {
            for (double x : xt)
                seg({x, lo[1], bz}, {x, hi[1], bz});
            for (double y : yt)
                seg({lo[0], y, bz}, {hi[0], y, bz});
        }
        if (gp & static_cast<int>(Axes3D::GridPlane::XZ))
        {
            for (double x : xt)
                seg({x, by, lo[2]}, {x, by, hi[2]});
            for (double z : zt)
                seg({lo[0], by, z}, {hi[0], by, z});
        }
        if (gp & static_cast<int>(Axes3D::GridPlane::YZ))
        {
            for (double y : yt)
                seg({bx, y, lo[2]}, {bx, y, hi[2]});
            for (double z : zt)
                seg({bx, lo[1], z}, {bx, hi[1], z});
        }
        if (!d.empty())
            c.w.path(6, d, stroke_group_style("grid", blended, 1.0f, blended.a));
    }

    // ── Painter-sorted primitives: bounding box edges + series ──
    std::vector<Prim3D>  prims;
    std::vector<Group3D> groups;

    auto add_segment = [&](uint32_t group, const vec3& a, const vec3& b, const Color* col)
    {
        Prim3D p;
        float  d0 = 0, d1 = 0;
        if (!pj.project(a.x, a.y, a.z, p.p[0], p.p[1], d0)
            || !pj.project(b.x, b.y, b.z, p.p[2], p.p[3], d1))
            return;
        p.depth = 0.5f * (d0 + d1);
        p.group = group;
        p.kind  = Prim3D::Segment;
        if (col)
        {
            p.color     = *col;
            p.has_color = true;
        }
        prims.push_back(p);
    };
    auto add_triangle = [&](uint32_t group, const std::array<vec3, 3>& v, const Color& col)
    {
        Prim3D p;
        float  dsum = 0;
        for (size_t k = 0; k < 3; ++k)
        {
            float d = 0;
            if (!pj.project(v[k].x, v[k].y, v[k].z, p.p[2 * k], p.p[2 * k + 1], d))
                return;
            dsum += d;
        }
        p.depth     = dsum / 3.0f;
        p.group     = group;
        p.kind      = Prim3D::Triangle;
        p.color     = col;
        p.has_color = true;
        prims.push_back(p);
    };

    if (const uint16_t edges = axes3d_box::edge_mask(axes.box_style(), faces); edges != 0)
    {
        const auto gi = static_cast<uint32_t>(groups.size());
        groups.push_back(
            {stroke_group_style("box", st.axis_line, 1.2f, st.axis_line.a), -1, false});
        for (int e = 0; e < axes3d_box::EDGE_COUNT; ++e)
        {
            if (!(edges & (1u << e)))
                continue;
            vec3 p0, p1;
            axes3d_box::edge_endpoints(e, lo, hi, p0, p1);
            add_segment(gi, p0, p1, nullptr);
        }
    }

    // Lighting (a zero light_dir selects the shader default), in normalized box space.
    vec3 ld = axes.lighting_enabled() ? axes.light_dir() : vec3{0, 0, 0};
    if (vec3_dot(ld, ld) < 0.001)
        ld = {0.5, 0.7, 1.0};
    Lighting3D base_light;
    base_light.cam_pos = cam.position;
    base_light.light   = pj.model_dir(ld);
    // Headlight (shader_light_dir): from the camera, already in box space.
    if (axes.lighting_enabled() && axes.light_mode() == LightMode::Headlight
        && vec3_length_sq(cam.position - cam.target) > 1e-12)
        base_light.light = vec3_normalize(cam.position - cam.target);
    base_light.fill_light = pj.model_dir({-0.3, -0.5, 0.4});
    base_light.enabled    = axes.lighting_enabled();
    {
        // Normal matrix = inverse transpose of the model's 3x3 part, whose
        // columns are the cross products of the model columns (over det).
        const auto&  m = pj.model.m;
        const vec3   c0{m[0], m[1], m[2]}, c1{m[4], m[5], m[6]}, c2{m[8], m[9], m[10]};
        const double det = vec3_dot(c0, vec3_cross(c1, c2));
        const double inv = std::fabs(det) > 1e-30 ? 1.0 / det : 1.0;
        base_light.nm[0] = vec3_cross(c1, c2) * inv;
        base_light.nm[1] = vec3_cross(c2, c0) * inv;
        base_light.nm[2] = vec3_cross(c0, c1) * inv;
    }
    // Material defaults as in surface3d.frag / mesh3d.frag.
    auto material = [&](float amb, float spec, float shin)
    {
        Lighting3D l = base_light;
        l.ambient    = amb > 0.001f ? amb : 0.40f;
        l.specular   = spec > 0.001f ? spec : 0.12f;
        l.shininess  = shin > 1.0f ? shin : 32.0f;
        return l;
    };

    // Depth cue (apply_depth_cue in the 3D shaders): fade towards the
    // background by strength (series depth shade, at least Axes3D::fog())
    // times the depth of the point within the box.
    const mat4 view_m   = cam.view_matrix();
    float      cue_near = 0.0f, cue_far = 0.0f;
    axes3d_box::depth_cue_range(view_m, cue_near, cue_far);
    auto cue = [&](const Color& base, const vec3& data_pos, float strength)
    {
        const float sv = std::max(strength, axes.fog());
        if (!(sv > 0.0f))
            return base;
        const float t =
            sv * axes3d_box::depth_cue_t(view_m, cue_near, cue_far, pj.to_world(data_pos));
        const Color& bg = st.background;
        return Color{base.r + (bg.r - base.r) * t,
                     base.g + (bg.g - base.g) * t,
                     base.b + (bg.b - base.b) * t,
                     base.a};
    };
    constexpr float DEPTH_SHADE = 0.55f;   // Renderer::DEPTH_SHADE_STRENGTH

    // surface3d.frag discards fragments outside the normalized box.
    constexpr double BOX        = Axes3D::box_half_size() + 1e-3;
    auto             inside_box = [&](const vec3& w)
    { return std::fabs(w.x) <= BOX && std::fabs(w.y) <= BOX && std::fabs(w.z) <= BOX; };
    auto finite3 = [](const vec3& v)
    { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };

    // Lit triangles of MeshSeries-style geometry ({x,y,z, nx,ny,nz} per vertex),
    // indices [first, first + count).  Like mesh3d.frag, geometry outside the
    // normalized box is dropped and zero normals fall back to the face normal.
    auto add_lit_triangles = [&](uint32_t                  group,
                                 std::span<const float>    v,
                                 std::span<const uint32_t> idx,
                                 size_t                    first,
                                 size_t                    count,
                                 const Color&              base,
                                 const Lighting3D&         lt)
    {
        const size_t nv   = v.size() / 6;
        const size_t last = std::min(idx.size(), first + count);
        for (size_t t = first; t + 2 < last; t += 3)
        {
            std::array<vec3, 3> dv, wv, nn;
            bool                ok = true;
            for (size_t k = 0; k < 3 && ok; ++k)
            {
                const size_t vi = idx[t + k];
                ok              = vi < nv;
                if (!ok)
                    break;
                dv[k] = {v[vi * 6], v[vi * 6 + 1], v[vi * 6 + 2]};
                wv[k] = pj.to_world(dv[k]);
                nn[k] = lt.world_normal({v[vi * 6 + 3], v[vi * 6 + 4], v[vi * 6 + 5]});
                ok    = finite3(dv[k]) && inside_box(wv[k]);
            }
            if (ok)
                add_triangle(group,
                             dv,
                             cue(lt.shade({base, base, base}, wv, nn),
                                 (dv[0] + dv[1] + dv[2]) * (1.0 / 3.0),
                                 0.0f));
        }
    };

    for (const auto& sp : axes.series())
    {
        if (!sp || !sp->visible())
            continue;
        const Series& s     = *sp;
        const Color   col   = theme_series_color(s, st);
        const float   alpha = series_alpha(s);
        const auto    gi    = static_cast<uint32_t>(groups.size());

        if (auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        {
            VectorStyle ls =
                stroke_group_style("line3d", col, l3->width() + LINE_AA_EXTRA_PX, alpha);
            ls.cap = VectorLineCap::Round;
            groups.push_back({std::move(ls), -1, false});
            const auto  x = l3->x_data(), y = l3->y_data(), z = l3->z_data();
            const float shade  = l3->depth_shade() ? DEPTH_SHADE : 0.0f;
            const bool  cueing = shade > 0.0f || axes.fog() > 0.0f;
            for (size_t i = 0; i + 1 < l3->point_count(); ++i)
            {
                const vec3 a{x[i], y[i], z[i]};
                const vec3 b{x[i + 1], y[i + 1], z[i + 1]};
                if (!finite3(a) || !finite3(b))
                    continue;
                const Color cc = cueing ? cue(col, (a + b) * 0.5, shade) : col;
                add_segment(gi, a, b, cueing ? &cc : nullptr);
            }
        }
        else if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
        {
            // Same marker as render_2d.cpp's Scatter3D draw (default dot when unset).
            const ScatterMarker mk = scatter_marker(s3->marker_style(), s3->has_colormap(), st);
            VectorStyle         ms;
            ms.cls            = "scatter3d";
            ms.color          = col;
            ms.fill_opacity   = alpha;
            ms.stroke_opacity = alpha;
            groups.push_back(
                {std::move(ms), c.marker_symbol(mk.style, s3->size(), mk.edge_mix), false});
            const auto x = s3->x_data(), y = s3->y_data(), z = s3->z_data();
            for (size_t i = 0; i < s3->point_count(); ++i)
            {
                Prim3D p;
                if (!finite3({x[i], y[i], z[i]})
                    || !pj.project(x[i], y[i], z[i], p.p[0], p.p[1], p.depth))
                    continue;
                p.group = gi;
                p.kind  = Prim3D::Marker;
                // Per-point colour (colormap) and size, as scatter3d.vert draws them.
                if (s3->has_colormap() && std::isfinite(s3->color_values_data()[i]))
                {
                    p.color     = s3->point_color(i);
                    p.has_color = true;
                }
                if (s3->has_sizes())
                {
                    const float sz = s3->point_size(i);
                    if (!(sz > 0.0f))
                        continue;
                    p.symbol = c.marker_symbol(mk.style, sz, mk.edge_mix);
                }
                const float shade = s3->depth_shade() ? DEPTH_SHADE : 0.0f;
                if (shade > 0.0f || axes.fog() > 0.0f)
                {
                    p.color     = cue(p.has_color ? p.color : col, {x[i], y[i], z[i]}, shade);
                    p.has_color = true;
                }
                prims.push_back(p);
            }
        }
        else if (auto* surf = dynamic_cast<const SurfaceSeries*>(&s))
        {
            const int  rows = surf->rows();
            const int  cols = surf->cols();
            const auto xg   = surf->x_grid();
            const auto yg   = surf->y_grid();
            const auto zv   = surf->z_values();
            const auto ur   = static_cast<size_t>(std::max(rows, 0));
            const auto uc   = static_cast<size_t>(std::max(cols, 0));
            if (ur < 2 || uc < 2 || xg.size() < uc || yg.size() < ur || zv.size() < ur * uc)
                continue;
            const Colormap&    cmap_def = surf->cmap();
            const ColormapType cm       = cmap_def.type();
            // Colormap t follows surface3d.frag: the data z over the series'
            // effective colormap range (0.5 for a flat range).
            const double c_lo    = surf->colormap_min();
            const double c_range = static_cast<double>(surf->colormap_max()) - c_lo;
            auto         cmap_t  = [&](double dz)
            {
                if (!(std::fabs(c_range) > 1e-30))
                    return 0.5f;
                return static_cast<float>(std::clamp((dz - c_lo) / c_range, 0.0, 1.0));
            };
            auto cmap = [&](double dz)
            {
                if (cm == ColormapType::None)
                    return col;
                return cmap_def.sample(cmap_t(dz));
            };
            // Colormap alpha (surface3d.frag): alpha_min..alpha_max over the range.
            const bool cmap_alpha = surf->colormap_alpha();
            auto       alpha_at   = [&](double dz)
            {
                const float t = cmap_t(dz);
                return surf->colormap_alpha_min()
                       + (surf->colormap_alpha_max() - surf->colormap_alpha_min()) * t;
            };
            auto vtx = [&](size_t i, size_t j) { return vec3{xg[j], yg[i], zv[i * uc + j]}; };
            if (surf->wireframe())
            {
                groups.push_back({stroke_group_style("surface-wire", col, 1.0f, alpha), -1, false});
                auto wire = [&](const vec3& a, const vec3& b)
                {
                    if (!finite3(a) || !finite3(b))
                        return;
                    const vec3 wa = pj.to_world(a);
                    const vec3 wb = pj.to_world(b);
                    if (!inside_box(wa) || !inside_box(wb))
                        return;
                    const double mz = 0.5 * (a.z + b.z);
                    const Color  cc = cmap(mz);
                    const size_t n0 = prims.size();
                    add_segment(gi, a, b, cm == ColormapType::None ? nullptr : &cc);
                    if (cmap_alpha && prims.size() > n0)
                        prims.back().opacity = alpha * alpha_at(mz);
                };
                for (size_t i = 0; i < ur; ++i)
                    for (size_t j = 0; j < uc; ++j)
                    {
                        if (j + 1 < uc)
                            wire(vtx(i, j), vtx(i, j + 1));
                        if (i + 1 < ur)
                            wire(vtx(i, j), vtx(i + 1, j));
                    }
            }
            else
            {
                const bool opaque = alpha >= 0.999f && !cmap_alpha;
                groups.push_back({lit_group_style("surface", alpha, opaque), -1, opaque});
                const Lighting3D lt =
                    material(surf->ambient(), surf->specular(), surf->shininess());
                // Smooth vertex normals exactly as SurfaceSeries::generate_mesh():
                // central differences inside, one-sided on the border.
                auto normal_at = [&](size_t i, size_t j)
                {
                    const size_t j0 = j > 0 ? j - 1 : j, j1 = j + 1 < uc ? j + 1 : j;
                    const size_t i0 = i > 0 ? i - 1 : i, i1 = i + 1 < ur ? i + 1 : i;
                    const float  span_x = xg[j1] - xg[j0];
                    const float  span_y = yg[i1] - yg[i0];
                    float        dzdx   = 0.0f;
                    float        dzdy   = 0.0f;
                    if (span_x != 0.0f)
                        dzdx = (zv[i * uc + j1] - zv[i * uc + j0]) / span_x;
                    if (span_y != 0.0f)
                        dzdy = (zv[i1 * uc + j] - zv[i0 * uc + j]) / span_y;
                    if (!std::isfinite(dzdx))
                        dzdx = 0.0f;
                    if (!std::isfinite(dzdy))
                        dzdy = 0.0f;
                    return lt.world_normal(
                        vec3_normalize(vec3_cross({1.0, 0.0, dzdx}, {0.0, 1.0, dzdy})));
                };
                static constexpr std::array<std::array<int, 3>, 2> tris = {{{0, 1, 2}, {0, 2, 3}}};
                static constexpr std::array<std::array<size_t, 2>, 4> quad = {
                    {{0, 0}, {0, 1}, {1, 1}, {1, 0}}};
                for (size_t i = 0; i + 1 < ur; ++i)
                    for (size_t j = 0; j + 1 < uc; ++j)
                    {
                        for (const auto& tri : tris)
                        {
                            std::array<vec3, 3>  dv, wv, nv;
                            std::array<Color, 3> base;
                            bool                 ok = true;
                            for (size_t k = 0; k < 3 && ok; ++k)
                            {
                                const auto& q = quad[static_cast<size_t>(tri[k])];
                                dv[k]         = vtx(i + q[0], j + q[1]);
                                wv[k]         = pj.to_world(dv[k]);
                                ok            = finite3(dv[k]) && inside_box(wv[k]);
                                if (ok)
                                {
                                    nv[k]   = normal_at(i + q[0], j + q[1]);
                                    base[k] = cmap(dv[k].z);
                                }
                            }
                            if (!ok)
                                continue;
                            const size_t n0 = prims.size();
                            add_triangle(gi,
                                         dv,
                                         cue(lt.shade(base, wv, nv),
                                             (dv[0] + dv[1] + dv[2]) * (1.0 / 3.0),
                                             0.0f));
                            if (cmap_alpha && prims.size() > n0)
                                prims.back().opacity =
                                    alpha * alpha_at((dv[0].z + dv[1].z + dv[2].z) / 3.0);
                        }
                    }
            }

            // Edge lines over the faces (surface3d.vert pulls them towards the
            // camera; here they sort just in front of the faces they lie on).
            if (surf->show_edges() && !surf->wireframe())
            {
                const Color& ec = surf->edge_color();
                const auto   eg = static_cast<uint32_t>(groups.size());
                groups.push_back({stroke_group_style("surface-edges",
                                                     Color{ec.r, ec.g, ec.b, 1.0f},
                                                     0.8f,
                                                     ec.a * alpha),
                                  -1,
                                  false});
                auto vtx = [&](size_t i, size_t j) { return vec3{xg[j], yg[i], zv[i * uc + j]}; };
                // Sort depth of an edge point moved 1% of the box towards the
                // camera, so the edge paints over the faces around it.
                const mat4 vp_world     = mat4_mul(proj, view_m);
                auto       pulled_depth = [&](const vec3& d)
                {
                    vec3       w   = pj.to_world(d);
                    const vec3 dir = cam.position - w;
                    if (vec3_length_sq(dir) > 1e-12)
                        w += vec3_normalize(dir) * (0.01 * 2.0 * Axes3D::box_half_size());
                    const vec4 cp = mat4_mul_vec4(vp_world, vec4{w, 1.0});
                    return std::fabs(cp.w) > 1e-12 ? static_cast<float>(cp.z / cp.w) : 1.0f;
                };
                auto edge = [&](const vec3& a, const vec3& b)
                {
                    if (!finite3(a) || !finite3(b))
                        return;
                    if (!inside_box(pj.to_world(a)) || !inside_box(pj.to_world(b)))
                        return;
                    const size_t n0 = prims.size();
                    const Color  cc = cue(Color{ec.r, ec.g, ec.b, 1.0f}, (a + b) * 0.5, 0.0f);
                    add_segment(eg, a, b, axes.fog() > 0.0f ? &cc : nullptr);
                    if (prims.size() > n0)
                        prims.back().depth = 0.5f * (pulled_depth(a) + pulled_depth(b));
                };
                for (size_t i = 0; i < ur; ++i)
                    for (size_t j = 0; j < uc; ++j)
                    {
                        if (j + 1 < uc)
                            edge(vtx(i, j), vtx(i, j + 1));
                        if (i + 1 < ur)
                            edge(vtx(i, j), vtx(i + 1, j));
                    }
            }

            // Contour projection on the box floor (the back z pane).
            if (surf->contour_projection())
            {
                const double    floor_z = axes3d_box::back_plane(faces, 2, lo, hi);
                const Colormap& cmd     = surf->cmap();
                const double    c_lo    = surf->colormap_min();
                const double    c_rng   = static_cast<double>(surf->colormap_max()) - c_lo;
                const auto      cg      = static_cast<uint32_t>(groups.size());
                groups.push_back(
                    {stroke_group_style("surface-contours", col, 1.0f, 1.0f), -1, false});
                const std::vector<float> segs = surf->contour_segments();
                for (size_t k = 0; k + 12 <= segs.size(); k += 12)
                {
                    const double level = segs[k + 2];
                    const vec3   a{segs[k], segs[k + 1], floor_z};
                    const vec3   b{segs[k + 6], segs[k + 7], floor_z};
                    float        t = 0.5f;
                    if (std::fabs(c_rng) > 1e-30)
                        t = static_cast<float>(std::clamp((level - c_lo) / c_rng, 0.0, 1.0));
                    Color lc = cmd.is_none() ? col : cmd.sample(t);
                    lc.a     = 1.0f;
                    lc       = cue(lc, (a + b) * 0.5, 0.0f);
                    add_segment(cg, a, b, &lc);
                }
            }
        }
        else if (auto* mesh = dynamic_cast<const MeshSeries*>(&s); mesh && mesh->wireframe())
        {
            // Unique triangle edges in the series colour, like the renderer's
            // wireframe lines (box-clipped, flat, faded by the axes fog).
            groups.push_back({stroke_group_style("mesh-wire", col, 1.0f, alpha), -1, false});
            const auto   v     = mesh->vertices();
            const auto   edges = mesh->edge_indices();
            const size_t nv    = v.size() / 6;
            for (size_t k = 0; k + 1 < edges.size(); k += 2)
            {
                const size_t ia = edges[k], ib = edges[k + 1];
                if (ia >= nv || ib >= nv)
                    continue;
                const vec3 a{v[ia * 6], v[ia * 6 + 1], v[ia * 6 + 2]};
                const vec3 b{v[ib * 6], v[ib * 6 + 1], v[ib * 6 + 2]};
                if (!finite3(a) || !finite3(b) || !inside_box(pj.to_world(a))
                    || !inside_box(pj.to_world(b)))
                    continue;
                const Color cc = cue(col, (a + b) * 0.5, 0.0f);
                add_segment(gi, a, b, axes.fog() > 0.0f ? &cc : nullptr);
            }
        }
        else if (auto* mesh = dynamic_cast<const MeshSeries*>(&s))
        {
            const bool opaque = alpha >= 0.999f;
            groups.push_back({lit_group_style("mesh", alpha, opaque), -1, opaque});
            add_lit_triangles(gi,
                              mesh->vertices(),
                              mesh->indices(),
                              0,
                              mesh->indices().size(),
                              col,
                              material(mesh->ambient(), mesh->specular(), mesh->shininess()));
        }
        else if (auto* sh3 = dynamic_cast<const ShapeSeries3D*>(&s))
        {
            // One group per colour range, like the renderer's per-range draws:
            // a zero-alpha range keeps the series colour, others their own.
            const Lighting3D lt = material(sh3->ambient(), sh3->specular(), sh3->shininess());
            for (const auto& r : sh3->draw_ranges())
            {
                const bool  inherit = r.inherits_series_color();
                const Color rc      = inherit ? col : Color{r.color.r, r.color.g, r.color.b, 1.0f};
                const float ra      = inherit ? alpha : clamp01(r.color.a * s.opacity());
                const bool  opaque  = ra >= 0.999f;
                const auto  rgi     = static_cast<uint32_t>(groups.size());
                groups.push_back({lit_group_style("shape3d", ra, opaque), -1, opaque});
                add_lit_triangles(rgi,
                                  sh3->vertices(),
                                  sh3->indices(),
                                  r.first_index,
                                  r.index_count,
                                  rc,
                                  lt);
            }
        }
        else if (auto* cs = dynamic_cast<const CustomSeries*>(&s))
        {
            // The vector export callback describes 2D geometry only.
            note_custom_series_skipped(c, *cs, "plugin series in 3D axes cannot be exported");
        }
    }

    // Far to near.
    std::stable_sort(prims.begin(),
                     prims.end(),
                     [](const Prim3D& a, const Prim3D& b) { return a.depth > b.depth; });

    uint32_t current = UINT32_MAX;
    for (const auto& p : prims)
    {
        const Group3D& g = groups[p.group];
        if (p.group != current)
        {
            if (current != UINT32_MAX)
                c.w.end_group();
            VectorGroup vg;
            vg.indent = 6;
            vg.style  = g.style;
            c.w.begin_group(vg);
            current = p.group;
        }
        switch (p.kind)
        {
            case Prim3D::Triangle:
            {
                std::string d = "M";
                put_num(d, p.p[0]);
                d += ' ';
                put_num(d, p.p[1]);
                d += 'L';
                put_num(d, p.p[2]);
                d += ' ';
                put_num(d, p.p[3]);
                d += 'L';
                put_num(d, p.p[4]);
                d += ' ';
                put_num(d, p.p[5]);
                d += 'Z';
                VectorStyle s;
                s.fill = VectorPaint::rgb(p.color);
                if (g.seam_stroke)
                    s.stroke = VectorPaint::rgb(p.color);
                if (p.opacity < 1.0f)
                    s.fill_opacity = p.opacity;
                c.w.path(8, d, s);
                break;
            }
            case Prim3D::Segment:
            {
                VectorStyle s;
                if (p.has_color)
                    s.stroke = VectorPaint::rgb(p.color);
                if (p.opacity < 1.0f)
                    s.stroke_opacity = p.opacity;
                c.w.line(8, p.p[0], p.p[1], p.p[2], p.p[3], s);
                break;
            }
            case Prim3D::Marker:
            {
                VectorStyle own;
                if (p.has_color)
                    own.color = p.color;
                c.w.use_marker(8, p.symbol >= 0 ? p.symbol : g.symbol, p.p[0], p.p[1], own);
                break;
            }
        }
    }
    if (current != UINT32_MAX)
        c.w.end_group();
    c.w.end_group();   // end clipped group

    // ── Labels: title first, then axis arrows, then tick labels without overlap ──
    // AxisStyle sizes / tick colour (unset → theme), as in the renderer.
    const AxisTextMetrics tm3               = axis_text_metrics(axes);
    const Color           tick_col3         = axis_color_is_set(axes.axis_style().tick_color)
                                                  ? axes.axis_style().tick_color
                                                  : st.tick_label;
    const auto            axes3_title_width = [&tm3](const std::string& t, LabelFont f)
    { return measure_text_width(t, tm3.title_font_px(f)); };
    std::vector<Box2> placed;
    if (!axes.get_title().empty())
    {
        const FittedLabel fit     = fit_axes3d_title(axes.get_title(), vp.w, axes3_title_width);
        const float       font_px = tm3.title_font_px(fit.font) * fit.scale;
        const float       tw      = axes3_title_width(fit.text, fit.font) * fit.scale;
        const float       cx      = vp.x + vp.w * 0.5f;
        // Above the viewport, in the cell's top margin (as in the raster export).
        const float ty = std::max(vp.y - font_px - tm3.px(5.0f), 2.0f);
        if (!fit.text.empty())
            placed.push_back({cx - tw * 0.5f, ty, cx + tw * 0.5f, ty + font_px});
        emit_fitted_label(c.w,
                          fit,
                          tm3.title_font_px(fit.font),
                          axes.get_title(),
                          cx,
                          ty,
                          st.text_primary,
                          "middle",
                          VAlign::Top,
                          TextExtra{true});
    }

    // Axis arrows (X red, Y green, Z blue) leaving the max corners (render_arrows).
    struct Arrow
    {
        vec3        a, b;
        Color       color;
        std::string label;
    };
    const double len[3] = {(hi[0] - lo[0]) * 0.18, (hi[1] - lo[1]) * 0.18, (hi[2] - lo[2]) * 0.18};
    const Arrow  arrows[3] = {
        {{hi[0], lo[1], lo[2]},
          {hi[0] + len[0], lo[1], lo[2]},
          {0.90f, 0.27f, 0.27f, 0.86f},
          axes3d_arrow_label(axes.get_xlabel(), "X", axes.compute_x_ticks().offset_label)},
        {{lo[0], hi[1], lo[2]},
          {lo[0], hi[1] + len[1], lo[2]},
          {0.27f, 0.78f, 0.27f, 0.86f},
          axes3d_arrow_label(axes.get_ylabel(), "Y", axes.compute_y_ticks().offset_label)},
        {{lo[0], lo[1], hi[2]},
          {lo[0], lo[1], hi[2] + len[2]},
          {0.31f, 0.51f, 1.00f, 0.86f},
          axes3d_arrow_label(axes.get_zlabel(), "Z", axes.compute_z_ticks().offset_label)},
    };
    for (const auto& a : arrows)
    {
        float ax = 0, ay = 0, ad = 0, bx = 0, by = 0, bd = 0;
        if (!pj.project(a.a.x, a.a.y, a.a.z, ax, ay, ad)
            || !pj.project(a.b.x, a.b.y, a.b.z, bx, by, bd))
            continue;
        const float dx = bx - ax;
        const float dy = by - ay;
        const float dl = std::sqrt(dx * dx + dy * dy);
        {
            VectorStyle s = stroke_style(a.color, 3.0f, a.color.a);
            s.cls         = "axis-arrow";
            s.cap         = VectorLineCap::Round;
            c.w.line(4, ax, ay, bx, by, s);
        }
        if (dl > 1.0f)
        {
            const float       ux      = dx / dl;
            const float       uy      = dy / dl;
            const float       hl      = std::min(9.0f, dl * 0.5f);
            const VectorPoint head[3] = {
                {bx + ux * hl * 0.6f, by + uy * hl * 0.6f},
                {bx - ux * hl * 0.4f - uy * hl * 0.45f, by - uy * hl * 0.4f + ux * hl * 0.45f},
                {bx - ux * hl * 0.4f + uy * hl * 0.45f, by - uy * hl * 0.4f - ux * hl * 0.45f}};
            c.w.polygon(4, head, fill_style(a.color, a.color.a));
        }
        const std::string& lbl = a.label;
        float              lx  = bx + (dl > 1.0f ? dx / dl * 8.0f : 8.0f);
        float              ly  = by + (dl > 1.0f ? dy / dl * 8.0f : 0.0f);
        const float        lw  = measure_text_width(lbl, tm3.label_px);
        const float        hh  = tm3.label_px * 0.5f;
        Box2               r{lx, ly - hh, lx + lw, ly + hh};
        if (overlaps_any(r, placed, 2.0f))
        {
            lx = bx + 8.0f;
            for (const auto& o : placed)
            {
                const Box2 mv{lx, ly - hh, lx + lw, ly + hh};
                if (mv.x0 < o.x1 && mv.x1 > o.x0 && mv.y0 < o.y1 && mv.y1 > o.y0)
                    ly += o.y1 - mv.y0 + 2.0f;
            }
            r = {lx, ly - hh, lx + lw, ly + hh};
        }
        placed.push_back(r);
        emit_text(c.w, lbl, lx, ly, tm3.label_px, a.color, "start", VAlign::Middle);
    }

    // Tick labels: same anchors as render_geometry.cpp (horizontal axes along
    // the bottom edge nearest the camera, the vertical axis on the leftmost edge).
    {
        const vec3   view_dir  = vec3_normalize(cam.target - cam.position);
        const int    up_idx    = faces.up_axis;
        const int    h_a       = 0;
        const int    h_b       = up_idx == 2 ? 1 : 2;
        const double view_c[3] = {view_dir.x, view_dir.y, view_dir.z};
        double       tick_off[3];
        for (int i = 0; i < 3; ++i)
            tick_off[i] = (hi[i] - lo[i]) * 0.04;
        // Near side of an axis (opposite its back face), pushed out by the offset.
        auto near_edge = [&](int axis)
        {
            return faces.back_hi[static_cast<size_t>(axis)] ? lo[axis] - tick_off[axis]
                                                            : hi[axis] + tick_off[axis];
        };
        double vert_corner[3] = {lo[0], lo[1], lo[2]};
        for (int i : {h_a, h_b})
            vert_corner[i] = faces.up_corner_hi[static_cast<size_t>(i)] ? hi[i] : lo[i];
        c.w.begin_group(named_group(4, "tick-labels"));
        for (int axis = 0; axis < 3; ++axis)
        {
            // Looking straight down an axis collapses its ticks onto a point.
            if (std::fabs(view_c[axis]) > 0.98)
                continue;
            const auto ticks    = axis == 0   ? axes.compute_x_ticks()
                                  : axis == 1 ? axes.compute_y_ticks()
                                              : axes.compute_z_ticks();
            const bool vertical = axis == up_idx;
            float      last_x = 0, last_y = 0;
            bool       has_last = false;
            // The second horizontal axis leaves the shared front corner to the
            // first (render_geometry.cpp), so the two end labels do not read as one.
            const double corner_v = faces.back_hi[static_cast<size_t>(axis)] ? lo[axis] : hi[axis];
            const double corner_tol = (hi[axis] - lo[axis]) * 0.1;
            for (size_t i = 0; i < ticks.positions.size() && i < ticks.labels.size(); ++i)
            {
                if (axis == h_b && std::fabs(ticks.positions[i] - corner_v) <= corner_tol)
                    continue;
                double p[3];
                p[axis] = ticks.positions[i];
                if (vertical)
                {
                    p[h_a] = vert_corner[h_a];
                    p[h_b] = vert_corner[h_b];
                }
                else
                {
                    const int other = 3 - axis - up_idx;
                    p[other]        = near_edge(other);
                    p[up_idx]       = lo[up_idx];
                }
                float sx = 0, sy = 0, d = 0;
                if (!pj.project(p[0], p[1], p[2], sx, sy, d))
                    continue;
                if (has_last && std::hypot(sx - last_x, sy - last_y) < 18.0f)
                    continue;
                last_x                 = sx;
                last_y                 = sy;
                has_last               = true;
                const std::string& t   = ticks.labels[i];
                const float        w   = measure_text_width(t, tm3.tick_px);
                const float        h   = tm3.tick_px * 0.5f;
                const float        pad = tm3.px(5.0f);
                const Box2         r   = vertical ? Box2{sx - pad - w, sy - h, sx - pad, sy + h}
                                                  : Box2{sx - w * 0.5f, sy, sx + w * 0.5f, sy + 2 * h};
                if (overlaps_any(r, placed, 2.0f))
                    continue;
                placed.push_back(r);
                if (vertical)
                    emit_text(c.w, t, sx - pad, sy, tm3.tick_px, tick_col3, "end", VAlign::Middle);
                else
                    emit_text(c.w, t, sx, sy, tm3.tick_px, tick_col3, "middle", VAlign::Top);
            }
        }
        c.w.end_group();
    }

    emit_legend(c, axes, vp, legend);
    c.w.end_group();
}

// Colorbar of an axes (AxesBase::show_colorbar): the same strip the renderer
// draws right of the plot area (render_annotations.cpp build_colorbar), from
// the shared colorbar_layout geometry.  The gradient is a 1-pixel-wide raster
// (bottom = vmin), so banded and continuous colormaps cost the same.
void emit_colorbar(SceneContext& c, const AxesBase& axes, bool is_3d)
{
    if (!colorbar_layout::wants_colorbar(axes))
        return;
    const auto source = colorbar_layout::find_source(axes);
    const Rect bar    = colorbar_layout::bar_rect(axes.viewport(), is_3d);
    if (!source || bar.h < 4.0f)
        return;
    const SvgStyle& st = c.style;

    c.w.begin_group(named_group(2, "colorbar"));

    constexpr uint32_t   ROWS = 256;
    std::vector<uint8_t> rgba(static_cast<size_t>(ROWS) * 4);
    for (uint32_t row = 0; row < ROWS; ++row)
    {
        // Row 0 is the top of the bar (vmax).
        const float t       = 1.0f - (static_cast<float>(row) + 0.5f) / static_cast<float>(ROWS);
        const Color cc      = colorbar_layout::sample_source(*source, t);
        auto        to_byte = [](float v)
        { return static_cast<uint8_t>(std::lround(clamp01(v) * 255.0f)); };
        rgba[row * 4 + 0] = to_byte(cc.r);
        rgba[row * 4 + 1] = to_byte(cc.g);
        rgba[row * 4 + 2] = to_byte(cc.b);
        rgba[row * 4 + 3] = 255;
    }
    c.w.image(4, bar.x, bar.y, bar.w, bar.h, rgba, 1, ROWS, true, 1.0f, "colorbar-gradient");

    VectorStyle outline = stroke_style(st.axis_line, 1.0f, st.axis_line.a);
    outline.fill        = VectorPaint::none();
    c.w.rect(4, bar.x, bar.y, bar.w, bar.h, 0.0, outline);

    const auto   ticks = colorbar_layout::compute_ticks(source->vmin, source->vmax);
    const double range = source->vmax - source->vmin;
    for (const auto& tick : ticks)
    {
        const double t = range != 0.0 ? (tick.value - source->vmin) / range : 0.5;
        const double y = bar.y + (1.0 - std::clamp(t, 0.0, 1.0)) * bar.h;
        const double x = bar.x + bar.w;
        c.w.line(4,
                 x,
                 y,
                 x + colorbar_layout::TICK_LENGTH,
                 y,
                 stroke_style(st.axis_line, 1.0f, st.axis_line.a));
        emit_text(c.w,
                  tick.label,
                  x + colorbar_layout::TICK_LENGTH + colorbar_layout::LABEL_GAP,
                  y,
                  TICK_FONT_PX,
                  st.tick_label,
                  "start",
                  VAlign::Middle);
    }
    c.w.end_group();
}

}   // anonymous namespace

// Chrome colours for an export without an explicit SvgStyle.  The defaults
// match the built-in light theme; a figure with FigureStyle::background_override
// keeps its own background, and a dark override switches the ink (text, axes,
// grid, legend) to the dark theme's values so labels stay legible — the same
// rule the app uses for the GPU path (luma > 0.5 = light surface).
SvgStyle default_svg_style_for(const Figure& figure)
{
    SvgStyle           s;
    const FigureStyle& fs = figure.style();
    if (!fs.background_override)
        return s;

    s.background   = fs.background;
    s.background.a = 1.0f;
    const float l  = 0.2126f * s.background.r + 0.7152f * s.background.g + 0.0722f * s.background.b;
    if (l > 0.5f)
        return s;

    // Dark surface: the built-in dark theme's plot ink.
    auto hexc = [](uint32_t v)
    {
        return Color{((v >> 16) & 0xFF) / 255.0f,
                     ((v >> 8) & 0xFF) / 255.0f,
                     (v & 0xFF) / 255.0f,
                     1.0f};
    };
    s.grid_major     = {0.70f, 0.78f, 0.84f, 0.12f};
    s.grid_minor     = {0.70f, 0.78f, 0.84f, 0.045f};
    s.axis_line      = {0.70f, 0.78f, 0.84f, 0.48f};
    s.tick_label     = hexc(0xC7D2DE);
    s.text_primary   = hexc(0xF1F5F9);
    s.text_secondary = hexc(0xCBD5E1);
    s.legend_bg      = hexc(0x35414A);
    s.legend_border  = {0.25f, 0.32f, 0.38f, 0.38f};
    return s;
}

void draw_vector_scene(const Figure&        figure,
                       const SvgStyle&      style,
                       const SvgExportHost& host,
                       VectorWriter&        writer)
{
    SceneContext c(style, writer);
    c.host = &host;

    // Figure suptitle, centred above the subplot grid (rect from the layout,
    // drawn like the renderer: Title tier at SUPTITLE_SCALE).
    if (!figure.suptitle().empty() && figure.suptitle_rect().w > 0.0f)
    {
        const Rect& r = figure.suptitle_rect();
        emit_text(c.w,
                  figure.suptitle(),
                  r.x + r.w * 0.5f,
                  r.y,
                  TITLE_FONT_PX * SUPTITLE_SCALE,
                  style.text_primary,
                  "middle",
                  VAlign::Top,
                  TextExtra{true});
    }

    // The caller computes the layout (Figure::compute_layout() is non-const);
    // each axes' viewport is used as-is.
    for (const auto& axes_ptr : figure.axes())
    {
        if (!axes_ptr)
            continue;
        emit_axes_2d(c, *axes_ptr, figure.legend());
        emit_colorbar(c, *axes_ptr, false);
    }
    for (const auto& base : figure.all_axes())
    {
        if (auto* a3 = dynamic_cast<const Axes3D*>(base.get()))
        {
            emit_axes_3d(c, *a3, figure.legend());
            emit_colorbar(c, *a3, true);
        }
    }
}

float svg_plot_label_width(const std::string& text, LabelFont font)
{
    return label_width(text, font);
}

float svg_plot_label_font_px(LabelFont font)
{
    return label_font_px(font);
}

}   // namespace spectra
