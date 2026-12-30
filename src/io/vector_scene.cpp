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
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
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
#include "core/data_origin.hpp"
#include "core/figure_layout.hpp"
#include "core/colorbar_layout.hpp"
#include "core/image_colormap.hpp"
#include "core/label_layout.hpp"
#include "draw/axes3d_frame.hpp"
#include "draw/axes3d_labels.hpp"
#include "draw/axes_frame.hpp"
#include "draw/axes_labels.hpp"
#include "draw/limit_draws.hpp"
#include "draw/data_map.hpp"
#include "draw/draw_list.hpp"
#include "draw/image_labels.hpp"
#include "draw/legend.hpp"
#include "draw/marked_ranges.hpp"
#include "draw/scatter_marker.hpp"
#include "draw/series3d_module.hpp"
#include "draw/series_module.hpp"
#include "draw/state_bands.hpp"
#include <limits>

#include "data/line_decimation.hpp"
#include "io/raster_sink.hpp"
#include "io/svg_label_metrics.hpp"
#include "core/text_metrics.hpp"
#include "core/legend_layout.hpp"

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

// Advance width of a UTF-8 string at the renderer's font size `font_px`,
// measured with the embedded Inter font's real metrics (the exporter's first
// font-family choice).  Drives every layout decision (legend box, label fitting, overlap).
float measure_text_width(std::string_view s, float font_px, bool bold = false)
{
    return inter_mathtext_width(s, inter_em_px(font_px), bold);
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

// From the anchor to the baseline of a line of text font_px high, which has
// 0.8 of its height above the baseline (Inter), as in the renderer.
float baseline_offset(VAlign v, float font_px)
{
    switch (v)
    {
        case VAlign::Top:
            return 0.80f * font_px;
        case VAlign::Middle:
            return 0.30f * font_px;
        case VAlign::Bottom:
        default:
            return -0.20f * font_px;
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
    std::map<std::tuple<int, int, int, int>, int> marker_ids;

    // Plugin series export (SvgExportHost::custom_series); null exports none.
    const SvgExportHost*  host = nullptr;
    std::set<std::string> warned_types;   // plugin types already warned about

    SceneContext(const SvgStyle& s, VectorWriter& writer) : style(s), w(writer) {}

    // `edge_mix` != 0 selects the renderer's default scatter dot: a filled
    // circle whose ~1 px rim is tinted towards white (> 0) or black (< 0).
    // `fill` is the inside of an outlined marker.
    int marker_symbol(MarkerStyle                 ms,
                      float                       size,
                      float                       edge_mix = 0.0f,
                      const std::optional<Color>& fill     = {});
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
        case MarkerStyle::HLine:
        case MarkerStyle::VLine:
        {
            const float a = size * 0.5f;
            MarkerPart  p;
            p.kind         = MarkerPart::Kind::Path;
            p.filled       = false;
            p.stroke_width = 1.5f;
            p.d            = ms == MarkerStyle::HLine ? "M" + num(-a) + " 0H" + num(a)
                                                      : "M0 " + num(-a) + "V" + num(a);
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

int SceneContext::marker_symbol(MarkerStyle                 ms,
                                float                       size,
                                float                       edge_mix,
                                const std::optional<Color>& fill)
{
    const bool filled = fill && is_outlined(ms);
    const auto level  = [](float v) { return static_cast<int>(std::lround(clamp01(v) * 255.0f)); };
    if (!(size > 0.0f) || !std::isfinite(size))
        size = 6.0f;
    const auto key =
        std::make_tuple(static_cast<int>(ms),
                        static_cast<int>(std::lround(size * 100.0f)),
                        static_cast<int>(std::lround(edge_mix * 1000.0f)),
                        filled ? level(fill->r) << 16 | level(fill->g) << 8 | level(fill->b) : -1);
    auto it = marker_ids.find(key);
    if (it != marker_ids.end())
        return it->second;
    const int               id    = static_cast<int>(marker_ids.size());
    std::vector<MarkerPart> parts = marker_parts(ms, size, edge_mix);
    if (filled)
    {
        MarkerPart inside = parts[0];
        inside.filled     = true;
        inside.color      = *fill;
        parts.insert(parts.begin(), std::move(inside));
    }
    w.define_marker(id, parts);
    marker_ids.emplace(key, id);
    return id;
}

// ─── Series with very many shapes ───────────────────────────────────────────

// Above this many shapes a series is embedded as a picture.
constexpr size_t PICTURE_SHAPES = 100000;
// Path data as long as one more shape.
constexpr size_t PATH_BYTES_PER_SHAPE = 100;
// Picture pixels for each pixel of the figure (288 dpi), and at most in all.
constexpr double PICTURE_SCALE      = 3.0;
constexpr double PICTURE_MAX_PIXELS = 16e6;

// Counts what a file would get.
class ShapeCounter final : public DrawSink
{
   public:
    size_t shapes  = 0;
    bool   picture = true;   // false: something a picture would lose

    int define_clip_rect(double, double, double, double) override { return clips_++; }
    int define_linear_gradient(double, double, double, double, const Color&, float, float) override
    {
        return gradients_++;
    }
    void define_marker(int, std::span<const MarkerPart>) override {}
    void begin_group(const VectorGroup&) override {}
    void end_group() override {}
    void path(int, std::string_view d, const VectorStyle&) override
    {
        shapes += 1 + d.size() / PATH_BYTES_PER_SHAPE;
    }
    void line(int, double, double, double, double, const VectorStyle&) override { ++shapes; }
    void polygon(int, std::span<const VectorPoint>, const VectorStyle&) override { ++shapes; }
    void circle(int, double, double, double, const VectorStyle&) override { ++shapes; }
    void rect(int, double, double, double, double, double, const VectorStyle&) override
    {
        ++shapes;
    }
    void use_marker(int, int, double, double, const VectorStyle&) override { ++shapes; }
    void image(int,
               double,
               double,
               double,
               double,
               std::span<const uint8_t>,
               uint32_t,
               uint32_t,
               bool,
               float,
               std::string_view) override
    {
    }
    void text(const VectorText&) override { picture = false; }
    void note_skipped_series(std::string_view, std::string_view, std::string_view) override
    {
        picture = false;
    }
    [[nodiscard]] const char* format_name() const override { return "count"; }

   private:
    int clips_     = 0;
    int gradients_ = 0;
};

// Writes what `draw` draws into the part `area` of the figure: as shapes, or as
// one picture when they are too many for a viewer.
template <typename Draw>
void emit_shapes_or_picture(SceneContext& c, const Rect& area, Draw&& draw)
{
    if (c.style.vectors_only)
    {
        draw(c);
        return;
    }
    DrawList         list;
    DrawListRecorder recorder(list, c.w.format_name());
    SceneContext     part(c.style, recorder);
    const auto       known = c.marker_ids;
    part.marker_ids        = std::move(c.marker_ids);
    part.host              = c.host;
    part.warned_types      = std::move(c.warned_types);
    draw(part);
    c.marker_ids   = std::move(part.marker_ids);
    c.warned_types = std::move(part.warned_types);

    ShapeCounter count;
    list.replay(count);
    if (count.shapes <= PICTURE_SHAPES || !count.picture)
    {
        list.replay(c.w);
        return;
    }
    const double pixels = std::max(1.0, static_cast<double>(area.w) * area.h);
    RasterSink   picture(area, std::min(PICTURE_SCALE, std::sqrt(PICTURE_MAX_PIXELS / pixels)));
    for (const auto& [key, id] : known)
        picture.define_marker(id,
                              marker_parts(static_cast<MarkerStyle>(std::get<0>(key)),
                                           static_cast<float>(std::get<1>(key)) / 100.0f,
                                           static_cast<float>(std::get<2>(key)) / 1000.0f));
    list.replay(picture);
    // The symbols of this series are not in the file: the next one defines its own.
    c.marker_ids = known;
    c.w.image(6,
              area.x,
              area.y,
              picture.width() / picture.scale(),
              picture.height() / picture.scale(),
              picture.pixels(),
              picture.width(),
              picture.height(),
              false,
              1.0f,
              "series-picture");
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
// A sample between two gaps goes to `dots` as a line of no length, which the
// round caps make a dot (as line.vert).
std::string polyline_path(std::span<const float> x,
                          std::span<const float> y,
                          const DataToSvg&       m,
                          double                 x_offset,
                          double                 y_offset,
                          std::string&           dots)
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
    bool         lone = false;   // and the first after a gap
    double       px = 0, py = 0;
    auto         put_pt = [](std::string& out, char cmd, double ux, double uy)
    {
        out += cmd;
        put_num(out, ux);
        out += ' ';
        put_num(out, uy);
    };
    auto put_dot = [&]()
    {
        if (!lone || px < rect[0] || px > rect[1] || py < rect[2] || py > rect[3])
            return;
        put_pt(dots, 'M', px, py);
        put_pt(dots, ' ', px, py);
    };
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]))
        {
            put_dot();
            pen  = false;
            have = false;
            lone = false;
            continue;
        }
        const double cx = m.map_x(x_offset + x[i]);
        const double cy = m.map_y(y_offset + y[i]);
        lone            = !have;
        if (have)
        {
            double t0 = 0, t1 = 1;
            if (clip_segment(px, py, cx, cy, rect, t0, t1))
            {
                if (!pen || t0 > 0.0)
                    put_pt(d, 'M', px + (cx - px) * t0, py + (cy - py) * t0);
                put_pt(d, ' ', px + (cx - px) * t1, py + (cy - py) * t1);
                pen = t1 >= 1.0;
            }
            else
                pen = false;
        }
        px   = cx;
        py   = cy;
        have = true;
    }
    if (n > 1)
        put_dot();
    return d;
}

// Dash array for a round-capped stroke matching get_dash_pattern() as
// line.frag draws it: pattern lengths are visual, the round caps (one width
// across) sit inside each dash, so every dash shrinks by one width and every
// gap grows by as much.  A dash no longer than the width becomes a dot.
std::vector<float> dash_array(const DashPattern& dp, float width)
{
    std::vector<float> out;
    for (int i = 0; i + 1 < dp.count && i < 8; i += 2)
    {
        // Not 0: some viewers (cairo) leave out the dots of a dash-dot line then.
        const float on = std::max(dp.segments[i] - width, 0.01f);
        out.push_back(on);
        out.push_back(dp.segments[i + 1] + (dp.segments[i] - on));
    }
    return out;
}

std::vector<float> dash_array(LineStyle ls, float width)
{
    return dash_array(get_dash_pattern(ls, width), width);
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

// The line through the points, see polyline_path().
void emit_polyline(SceneContext&          c,
                   std::span<const float> x,
                   std::span<const float> y,
                   const DataToSvg&       m,
                   double                 x_offset,
                   double                 y_offset,
                   const char*            cls,
                   const Color&           col,
                   float                  alpha,
                   float                  width,
                   LineStyle              ls)
{
    std::string dots;
    std::string d = polyline_path(x, y, m, x_offset, y_offset, dots);
    if (ls == LineStyle::Solid)
        d += dots;
    else   // the dashes are not for them
        emit_stroke_path(c, dots, cls, col, alpha, width);
    emit_stroke_path(c, d, cls, col, alpha, width, ls);
}

// Above this many points an export leaves out what cannot be seen.
constexpr size_t THIN_POINTS = 20000;

// The opaque markers that can be seen: of those within about a pixel of each
// other (a quarter of a larger filled marker) only the one on top.  A million
// points gave a file that no viewer opens.
std::vector<uint32_t> visible_markers(std::span<const float> x,
                                      std::span<const float> y,
                                      const DataToSvg&       m,
                                      double                 x_offset,
                                      double                 y_offset,
                                      MarkerStyle            style,
                                      float                  size,
                                      float                  margin)
{
    // Outlines hide little of what is under them.
    const bool filled =
        style == MarkerStyle::Point
        || (style >= MarkerStyle::FilledCircle && style <= MarkerStyle::FilledTriangleUp);
    const double          cell = filled ? std::max(1.0, 0.25 * static_cast<double>(size)) : 1.0;
    const double          left = m.vp_x - margin;
    const double          top  = m.vp_y - margin;
    const auto            cols = static_cast<size_t>((m.vp_w + 2.0 * margin) / cell) + 1;
    const auto            rows = static_cast<size_t>((m.vp_h + 2.0 * margin) / cell) + 1;
    std::vector<bool>     taken(cols * rows, false);
    std::vector<uint32_t> keep;
    for (size_t i = x.size(); i-- > 0;)   // the last one drawn is on top
    {
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]))
            continue;
        const double col = (m.map_x(x_offset + x[i]) - left) / cell;
        const double row = (m.map_y(y_offset + y[i]) - top) / cell;
        if (!(col >= 0.0 && row >= 0.0 && col < static_cast<double>(cols)
              && row < static_cast<double>(rows)))
            continue;
        const size_t at = static_cast<size_t>(row) * cols + static_cast<size_t>(col);
        if (taken[at])
            continue;
        taken[at] = true;
        keep.push_back(static_cast<uint32_t>(i));
    }
    std::reverse(keep.begin(), keep.end());
    return keep;
}

// The vertices of a line in any order of x (a path, a loop) without those less
// than a quarter pixel from the one before.  Ends and gaps (NaN) stay.
std::vector<uint32_t> distinct_vertices(std::span<const float> x,
                                        std::span<const float> y,
                                        const DataToSvg&       m,
                                        double                 x_offset,
                                        double                 y_offset)
{
    constexpr double      MIN_STEP = 0.25;
    std::vector<uint32_t> keep;
    const size_t          n    = std::min(x.size(), y.size());
    bool                  have = false;
    double                px   = 0.0;
    double                py   = 0.0;
    const auto gap = [&](size_t i) { return !std::isfinite(x[i]) || !std::isfinite(y[i]); };
    for (size_t i = 0; i < n; ++i)
    {
        if (gap(i))
        {
            keep.push_back(static_cast<uint32_t>(i));
            have = false;
            continue;
        }
        const double cx = m.map_x(x_offset + x[i]);
        const double cy = m.map_y(y_offset + y[i]);
        if (have && i + 1 < n && !gap(i + 1) && std::hypot(cx - px, cy - py) < MIN_STEP)
            continue;
        keep.push_back(static_cast<uint32_t>(i));
        px   = cx;
        py   = cy;
        have = true;
    }
    return keep;
}

// Instanced markers.  `colors`, when non-empty, gives a per-point colour.
// `borrow` false: x/y point at storage that dies before the list is replayed
// (rebuilt geometry, derived head tips), so the points are copied through
// use_marker() instead of borrowed by the series command.
void emit_markers(SceneContext&               c,
                  std::span<const float>      x,
                  std::span<const float>      y,
                  const DataToSvg&            m,
                  double                      x_offset,
                  double                      y_offset,
                  MarkerStyle                 ms,
                  float                       size,
                  const Color&                col,
                  float                       alpha,
                  const std::vector<Color>&   colors   = {},
                  float                       edge_mix = 0.0f,
                  bool                        borrow   = true,
                  const std::optional<Color>& fill     = {})
{
    const size_t n = std::min(x.size(), y.size());
    if (n == 0 || ms == MarkerStyle::None)
        return;
    const int   id         = c.marker_symbol(ms, size, edge_mix, fill);
    const float margin     = size + 2.0f;
    VectorGroup g          = named_group(6, "markers");
    g.style.color          = col;
    g.style.fill_opacity   = alpha;
    g.style.stroke_opacity = alpha;
    c.w.begin_group(g);
    VectorStyle plain;
    // Translucent markers add up: every one of them counts.
    const bool opaque =
        alpha >= 1.0f
        && std::all_of(colors.begin(), colors.end(), [](const Color& p) { return p.a >= 1.0f; });
    if (n > THIN_POINTS && opaque)
    {
        for (const uint32_t i :
             visible_markers(x.first(n), y.first(n), m, x_offset, y_offset, ms, size, margin))
        {
            VectorStyle own;
            if (i < colors.size())
            {
                own.color   = colors[i];
                own.opacity = 1.0f;
            }
            c.w.use_marker(8, id, m.map_x(x_offset + x[i]), m.map_y(y_offset + y[i]), own);
        }
    }
    else if (colors.empty() && borrow)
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

void emit_custom_series_2d(SceneContext& c, const CustomSeries& cs, const DataToSvg& m);
void emit_image_series(SceneContext& c, const ImageSeries& img, const DataToSvg& m, float alpha);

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

// The opacity of DenseLineMode::Density for the samples in view.
float density_of(std::span<const float> x, double xoff, const DataToSvg& m)
{
    size_t visible = 0;
    for (const float v : x)
    {
        const double px = m.map_x(xoff + v);
        visible += (px >= m.vp_x && px <= m.vp_x + m.vp_w) ? 1 : 0;
    }
    return data::density_alpha(visible, static_cast<size_t>(std::ceil(m.vp_w)));
}

// A polyline through all samples of a line (SeriesPrimitive::samples): their
// points, or the step corners of a step draw style (data::expand_steps, as the
// renderer).  Density mode splits the path into short pieces drawn translucently
// (one path never overlaps itself in the output), so overlapping pieces build up
// like the renderer's segments.
void emit_line_path(SceneContext&          c,
                    const SeriesPrimitive& p,
                    std::span<const float> lx,
                    std::span<const float> ly,
                    const DataToSvg&       m,
                    double                 xoff,
                    double                 yoff)
{
    const float        density = p.density ? density_of(lx, xoff, m) : 1.0f;
    std::vector<float> sx;
    std::vector<float> sy;
    if (data::is_step_style(p.steps))
    {
        data::expand_steps(lx, ly, p.steps, sx, sy);
        lx = sx;
        ly = sy;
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
        else if (lx.size() > THIN_POINTS)
        {
            for (const uint32_t i : distinct_vertices(lx, ly, m, xoff, yoff))
            {
                kx.push_back(lx[i]);
                ky.push_back(ly[i]);
            }
            lx = kx;
            ly = ky;
        }
        emit_polyline(c, lx, ly, m, xoff, yoff, p.name, p.color, p.color.a, p.size, p.line);
        return;
    }
    constexpr size_t PIECE_SEGMENTS = 8;
    for (size_t i = 0; i + 1 < lx.size(); i += PIECE_SEGMENTS)
    {
        const size_t len = std::min(PIECE_SEGMENTS + 1, lx.size() - i);
        emit_polyline(c,
                      lx.subspan(i, len),
                      ly.subspan(i, len),
                      m,
                      xoff,
                      yoff,
                      p.name,
                      p.color,
                      p.color.a * density,
                      p.size,
                      p.line);
    }
}

// The points' colours through the primitive's colormap, or none.
std::vector<Color> point_colors(const SeriesPrimitive& p, std::span<const float> values)
{
    std::vector<Color> out;
    if (!p.colormap || p.flat)
        return out;
    const float range = p.value_max - p.value_min;
    out.reserve(values.size());
    for (const float v : values)
    {
        const float t = std::fabs(range) > 1e-20f ? (v - p.value_min) / range : 0.5f;
        out.push_back(std::isfinite(v) ? scatter_colormap(*p.colormap, t)
                                       : Color{p.color.r, p.color.g, p.color.b, 1.0f});
    }
    return out;
}

// Samples as floats that resolve the view from @p lo to @p hi (relative to the
// series offset): the array they are in, or a copy in @p owned.  Doubles are given
// relative to a value near the view when floats need that; it is added to
// @p offset.
std::span<const float> floats_for_view(const data::SampleView& samples,
                                       double                  lo,
                                       double                  hi,
                                       std::vector<float>&     owned,
                                       double&                 offset)
{
    if (samples.contiguous())
        return samples.floats();
    const double view[] = {lo, hi};
    const double origin = samples.has_doubles() ? detail::choose_data_origin(view) : 0.0;
    owned.reserve(samples.size());
    samples.for_each_run(0,
                         samples.size(),
                         [&](auto run, size_t)
                         {
                             for (const double v : run)
                                 owned.push_back(static_cast<float>(v - origin));
                         });
    offset += origin;
    return owned;
}

const char* limit_class(LimitLevel level)
{
    switch (level)
    {
        case LimitLevel::Warning:
            return "beyond-warning";
        case LimitLevel::Alarm:
            return "beyond-alarm";
        case LimitLevel::Normal:
            break;
    }
    return "within-limits";
}

// A series drawn by its module (draw/series_module.hpp): the primitives the
// renderer draws, from the same geometry on the CPU.
void emit_module_series(SceneContext&       c,
                        const SeriesModule& module,
                        const Series&       s,
                        const DataToSvg&    m)
{
    const PixelScale px{
        .xscale   = m.xscale,
        .yscale   = m.yscale,
        .x_per_px = m.vp_w > 0.0f ? (m.x_max - m.x_min) / m.vp_w : 0.0,
        .y_per_px = m.vp_h > 0.0f ? (m.y_max - m.y_min) / m.vp_h : 0.0,
    };
    const std::unique_ptr<Series> copy = module.rebuilt_copy ? module.rebuilt_copy(s, px) : nullptr;
    const Series&                 src  = copy ? *copy : s;

    Color color            = theme_series_color(s, c.style);
    color.a                = series_alpha(s);
    const auto px_per_unit = [](ScaleType scale, float px, double range)
    { return is_nonlinear_scale(scale) || range == 0.0 ? 0.0 : px / std::abs(range); };
    SeriesDraws draws;
    module.build(SeriesView{.series     = src,
                            .color      = color,
                            .background = c.style.background,
                            .opacity    = s.opacity(),
                            .px_per_x   = px_per_unit(m.xscale, m.vp_w, m.x_max - m.x_min),
                            .px_per_y   = px_per_unit(m.yscale, m.vp_h, m.y_max - m.y_min)},
                 draws);
    split_at_limits(s, {.warning = c.style.warning, .alarm = c.style.alarm}, draws);

    const double         x0   = from_axis_space(m.xscale, m.x_min);
    const double         x1   = from_axis_space(m.xscale, m.x_max);
    const SeriesGeometry g    = geometry_in_view(module, src, std::min(x0, x1), std::max(x0, x1));
    double               xoff = g.x_origin(s);
    double               yoff = g.y_origin(s);
    // Only types without fills and outliers have points that move the offsets.
    std::vector<float> owned_x;
    std::vector<float> owned_y;
    const double       y0 = from_axis_space(m.yscale, m.y_min);
    const double       y1 = from_axis_space(m.yscale, m.y_max);
    auto               gx = floats_for_view(g.x, x0 - xoff, x1 - xoff, owned_x, xoff);
    auto               gy = floats_for_view(g.y, y0 - yoff, y1 - yoff, owned_y, yoff);
    // A line without ends goes from one side of the plot to the other.
    const auto* line  = dynamic_cast<const LineSeries*>(&src);
    const auto  along = line ? endless_axis(*line) : Endless::No;
    if (along != Endless::No)
    {
        const bool          x    = along == Endless::AlongX;
        std::vector<float>& ends = x ? owned_x : owned_y;
        (x ? xoff : yoff)        = x ? x0 : y0;
        ends                     = {0.0f, static_cast<float>(x ? x1 - x0 : y1 - y0)};
        (x ? gx : gy)            = ends;
    }
    const bool borrowed = !copy && g.owned[0].empty() && owned_x.empty() && owned_y.empty();
    // The values it has: a band without any would only make the file longer.
    double y_low  = std::numeric_limits<double>::infinity();
    double y_high = -y_low;
    if (!draws.items().empty() && draws.items().front().band)
        for (const float v : gy)
            if (std::isfinite(v))
            {
                y_low  = std::min(y_low, v + yoff);
                y_high = std::max(y_high, v + yoff);
            }
    for (const SeriesPrimitive& p : draws.items())
    {
        if (p.band)
        {
            const BandRows rows = band_rows(m, *p.band);
            if (rows.empty() || p.band->lo > y_high || p.band->hi < y_low)
                continue;
            VectorGroup part = named_group(6, limit_class(p.band->level));
            part.clip = c.w.define_clip_rect(m.vp_x, rows.top, m.vp_w, rows.bottom - rows.top);
            c.w.begin_group(part);
        }
        const bool outliers = p.points == SeriesPrimitive::Points::Outliers;
        const auto xs       = outliers ? g.outlier_x : gx;
        const auto ys       = outliers ? g.outlier_y : gy;
        // Samples of a line: the geometry may be a reduced copy of them.
        const size_t samples = p.samples ? std::min({size_t{p.count}, xs.size(), ys.size()}) : 0;
        switch (p.kind)
        {
            case SeriesPrimitive::Kind::Fill:
                emit_fill(c,
                          g.fill.subspan(size_t{p.first} * 3, size_t{p.count} * 3),
                          m,
                          xoff,
                          yoff,
                          p.color,
                          p.color.a,
                          p.name);
                break;
            case SeriesPrimitive::Kind::Polyline:
                if (p.samples)
                {
                    if (samples >= 2)
                        emit_line_path(c, p, xs.first(samples), ys.first(samples), m, xoff, yoff);
                    break;
                }
                emit_polyline(c,
                              xs.subspan(p.first, p.count),
                              ys.subspan(p.first, p.count),
                              m,
                              xoff,
                              yoff,
                              p.name,
                              p.color,
                              p.color.a,
                              p.size,
                              p.line);
                break;
            case SeriesPrimitive::Kind::Markers:
            {
                const std::vector<Color> colors = point_colors(p, g.values);
                const ScatterMarker      mk = scatter_marker(p.marker, !colors.empty(), c.style);
                const bool               every_point = p.stride == 1;
                std::vector<float>       px;
                std::vector<float>       py;
                if (!every_point)
                    for (size_t i = 0; i < p.count; ++i)
                    {
                        px.push_back(xs[p.first + i * p.stride]);
                        py.push_back(ys[p.first + i * p.stride]);
                    }
                const size_t count   = p.samples ? samples : p.count;
                const float  density = p.density ? density_of(xs.first(samples), xoff, m) : 1.0f;
                // Points picked here, in a rebuilt copy or owned by the geometry
                // die before the recorded list is replayed: not borrowed.
                emit_markers(c,
                             every_point ? xs.subspan(p.first, count) : px,
                             every_point ? ys.subspan(p.first, count) : py,
                             m,
                             xoff,
                             yoff,
                             mk.style,
                             p.size,
                             p.color,
                             p.color.a * density,
                             colors,
                             mk.edge_mix,
                             /*borrow=*/every_point && borrowed,
                             c.style.transparent_background ? std::nullopt : p.marker_fill);
                break;
            }
            case SeriesPrimitive::Kind::Image:
                emit_image_series(c, *p.image, m, p.color.a);
                break;
        }
        if (p.band)
            c.w.end_group();
    }
}

void emit_series_2d(SceneContext& c, const Series& s, const DataToSvg& m)
{
    if (auto* cs = dynamic_cast<const CustomSeries*>(&s))
    {
        emit_custom_series_2d(c, *cs, m);
        return;
    }
    if (const SeriesModule* module = find_series_module(s))
        emit_module_series(c, *module, s, m);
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
    bool   bold    = false;
};

VectorAnchor anchor_of(std::string_view anchor)
{
    if (anchor == "middle")
        return VectorAnchor::Middle;
    if (anchor == "end")
        return VectorAnchor::End;
    return VectorAnchor::Start;
}

const char* anchor_name(HAlign a)
{
    return a == HAlign::Left ? "start" : a == HAlign::Center ? "middle" : "end";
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
    t.bold          = extra.bold;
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

// The part of an image drawn along one axis and the pixels of its raster there.
struct ImageSpan
{
    double   from = 0.0;   // screen, left or top edge
    double   size = 0.0;
    uint32_t px   = 0;
    // Fraction of the extent (0 at x0 / y0) at a place in the raster, in pixels.
    std::function<double(double)> fraction = {};
    // The samples that the pixels cover, [lo, hi) in cells, where they lie unevenly
    // along a log or sqrt axis: several to a pixel at one end, so the pixel shows
    // their mean.
    std::vector<std::array<double, 2>> cells = {};
};

// What is in view along x when `horizontal`, else along y.  `cell_pixels`: one
// pixel per cell where the cells are even; else `scale` pixels per screen pixel.
ImageSpan image_span(const ImageSeries& img,
                     const DataToSvg&   m,
                     bool               horizontal,
                     bool               cell_pixels,
                     double             scale)
{
    const ScaleType axis  = horizontal ? m.xscale : m.yscale;
    const double    v0    = horizontal ? img.x0() : img.y0();
    const double    v1    = horizontal ? img.x1() : img.y1();
    const double    s0    = horizontal ? m.map_x(v0) : m.map_y(v0);
    const double    s1    = horizontal ? m.map_x(v1) : m.map_y(v1);
    const auto      cells = static_cast<double>(horizontal ? img.cols() : img.rows());

    ImageSpan out{.from = std::min(s0, s1), .size = std::abs(s1 - s0)};
    if (!std::isfinite(s0) || !std::isfinite(s1))
        out.size = 0.0;
    const double lo = horizontal ? m.vp_x : m.vp_y;
    const double hi = lo + (horizontal ? m.vp_w : m.vp_h);
    if (!is_nonlinear_scale(axis))
    {
        // Only what is in view, with a pixel to spare for smooth edges.
        double begin = std::clamp((lo - 1.0 - out.from) / out.size, 0.0, 1.0);
        double end   = std::clamp((hi + 1.0 - out.from) / out.size, 0.0, 1.0);
        if (!(end > begin))
        {
            out.size = 0.0;
            return out;
        }
        if (cell_pixels)
        {
            const double first = std::floor(begin * cells);
            const double last  = std::max(std::ceil(end * cells), first + 1.0);
            out.px             = static_cast<uint32_t>(last - first);
            begin              = first / cells;
            end                = last / cells;
        }
        else
        {
            out.px =
                static_cast<uint32_t>(std::max(std::ceil((end - begin) * out.size * scale), 1.0));
        }
        out.from += begin * out.size;
        out.size *= end - begin;
        out.fraction = [begin, step = (end - begin) / out.px, reversed = s1 < s0](double px)
        {
            const double at = begin + px * step;
            return reversed ? 1.0 - at : at;
        };
        return out;
    }
    // Resampled evenly along the axis, at twice the screen resolution, and only
    // what is in view: from 0 up a log axis has no end.
    const double a = std::clamp(out.from, lo, hi);
    out.size       = std::clamp(out.from + out.size, lo, hi) - a;
    out.from       = a;
    out.px         = static_cast<uint32_t>(
        std::max(std::ceil(out.size * std::min(2.0, PICTURE_SCALE * scale)), 1.0));
    out.fraction = [&m, horizontal, axis, v0, v1, lo, hi, a, step = out.size / out.px](double px)
    {
        const double t = (a + px * step - lo) / (hi - lo);
        const double at =
            horizontal ? m.x_min + (m.x_max - m.x_min) * t : m.y_max + (m.y_min - m.y_max) * t;
        return (from_axis_space(axis, at) - v0) / (v1 - v0);
    };
    const double per  = img.node_aligned() ? cells - 1.0 : cells;
    const double edge = img.node_aligned() ? 0.5 : 0.0;
    const bool   flip = !horizontal && img.origin() == ImageOrigin::Upper;
    const auto   cell = [&](double px)
    {
        const double f = out.fraction(px);
        return std::clamp((flip ? 1.0 - f : f) * per + edge, 0.0, cells);
    };
    out.cells.resize(out.px);
    for (uint32_t i = 0; i < out.px; ++i)
    {
        const double p = cell(i);
        const double q = cell(i + 1.0);
        out.cells[i]   = {std::min(p, q), std::max(p, q)};
    }
    return out;
}

// RGBA8 pixels (top row first) of @p img.  CPU mirror of
// src/gpu/shaders/image2d.frag.
std::vector<uint8_t> rasterize_image(const ImageSeries& img,
                                     const ImageSpan&   across,
                                     const ImageSpan&   down)
{
    const uint32_t       w = across.px;
    const uint32_t       h = down.px;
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
    // Mean of the samples in a pixel, each by its part of it (pixel_mean()).  False
    // when none has a value.
    auto mean = [&](std::array<double, 2> cx, std::array<double, 2> cy, float(&s)[4])
    {
        double     sum[4] = {};
        double     weight = 0.0;
        const auto last   = [](const std::array<double, 2>& c, int64_t n)
        { return std::min(static_cast<int64_t>(std::ceil(c[1])), n); };
        for (auto y = static_cast<int64_t>(cy[0]); y < last(cy, rows); ++y)
        {
            const double part = std::min(cy[1], y + 1.0) - std::max(cy[0], y + 0.0);
            for (auto x = static_cast<int64_t>(cx[0]); x < last(cx, cols); ++x)
            {
                const double k = part * (std::min(cx[1], x + 1.0) - std::max(cx[0], x + 0.0));
                const double a = rgba ? sample(x, y, 3) : 1.0;
                if (!rgba && !std::isfinite(sample(x, y, 0)))
                    continue;
                for (int ch = 0; ch < (rgba ? 3 : 1); ++ch)
                    sum[ch] += sample(x, y, ch) * a * k;
                sum[3] += a * k;
                weight += k;
            }
        }
        if (!(weight > 0.0) || !(sum[3] > 0.0))
            return false;
        for (int ch = 0; ch < 3; ++ch)
            s[ch] = static_cast<float>(sum[ch] / sum[3]);
        s[3] = static_cast<float>(sum[3] / weight);
        return true;
    };
    for (uint32_t j = 0; j < h; ++j)
    {
        const double v_down = down.fraction(static_cast<double>(j) + 0.5);
        for (uint32_t i = 0; i < w; ++i)
        {
            const double u = across.fraction(static_cast<double>(i) + 0.5);
            double       v = v_down;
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
            // Colours are mixed premultiplied: what an invisible cell holds must not show.
            const auto weighted = [&](int64_t cx, int64_t cy, int ch)
            { return sample(cx, cy, ch) * (rgba && bilin && ch < 3 ? sample(cx, cy, 3) : 1.0); };
            for (int ch = 0; ch < (rgba ? 4 : 1); ++ch)
            {
                double val = weighted(nx, ny, ch);
                if (bilin)
                {
                    const auto   x0 = static_cast<int64_t>(std::floor(pcx));
                    const auto   y0 = static_cast<int64_t>(std::floor(pcy));
                    const auto   x1 = std::min(x0 + 1, cols - 1);
                    const auto   y1 = std::min(y0 + 1, rows - 1);
                    const double fx = pcx - static_cast<double>(x0);
                    const double fy = pcy - static_cast<double>(y0);
                    const double a  = std::lerp(weighted(x0, y0, ch), weighted(x1, y0, ch), fx);
                    const double b  = std::lerp(weighted(x0, y1, ch), weighted(x1, y1, ch), fx);
                    const double bl = a + (b - a) * fy;
                    if (std::isfinite(bl))
                        val = bl;   // a NaN neighbour falls back to the nearest sample
                }
                s[ch] = static_cast<float>(val);
            }
            for (int ch = 0; ch < 3 && rgba && bilin && s[3] > 0.0f; ++ch)
                s[ch] /= s[3];
            if (!across.cells.empty() || !down.cells.empty())
            {
                const std::array<double, 2> cx =
                    across.cells.empty() ? std::array{nx + 0.0, nx + 1.0} : across.cells[i];
                const std::array<double, 2> cy =
                    down.cells.empty() ? std::array{ny + 0.0, ny + 1.0} : down.cells[j];
                if (cx[1] - cx[0] > 1.01 || cy[1] - cy[0] > 1.01)
                    mean(cx, cy, s);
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
    // Flat cells: one PNG pixel per cell, scaled up without smoothing.
    // Interpolated or node-aligned grids: rasterised so that the export matches the
    // GPU sampling, finer than the screen where colours change at sharp edges.
    const bool cell_pixels =
        img.interpolation() == ImageInterpolation::Nearest && !img.node_aligned();
    const bool smooth = img.interpolation() == ImageInterpolation::Bilinear && img.levels().empty();
    const double scale =
        std::min(smooth ? 1.0 : PICTURE_SCALE,
                 std::sqrt(PICTURE_MAX_PIXELS / std::max((m.vp_w + 2.0) * (m.vp_h + 2.0), 1.0)));
    const ImageSpan across = image_span(img, m, true, cell_pixels, scale);
    const ImageSpan down   = image_span(img, m, false, cell_pixels, scale);
    if (!(across.size > 0.0) || !(down.size > 0.0))
        return;
    const auto pixels = rasterize_image(img, across, down);
    c.w.image(6,
              across.from,
              down.from,
              across.size,
              down.size,
              pixels,
              across.px,
              down.px,
              cell_pixels,
              alpha,
              "image");

    // Heatmap cell values (render_geometry.cpp: same contrast rule).
    const TextMeasure font{[](const std::string& t)
                           { return static_cast<float>(measure_text_width(t, TICK_FONT_PX)); },
                           static_cast<float>(TICK_FONT_PX)};
    if (!image_cell_labels_fit(
            img,
            image_cell_px(img.x0(), img.x1(), img.cols(), [&](double v) { return m.map_x(v); }),
            image_cell_px(img.y0(), img.y1(), img.rows(), [&](double v) { return m.map_y(v); }),
            font))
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
            const float       t    = image_colormap::normalized(v, img.vmin(), img.vmax());
            const Color       cc =
                image_colormap::lut_color(lut, image_colormap::lut_index(t, lut.size() / 4));
            const float lum = 0.2126f * cc.r + 0.7152f * cc.g + 0.0722f * cc.b;
            const Color tc =
                lum > 0.5f ? Color{0.102f, 0.102f, 0.102f, 1.0f} : Color{1.0f, 1.0f, 1.0f, 1.0f};
            emit_text(c.w, text, px, py, TICK_FONT_PX, tc, "middle", VAlign::Middle);
        }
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

// ─── Strips of states ───────────────────────────────────────────────────────

void emit_state_strips(SceneContext& c, const Axes& axes, const DataToSvg& m)
{
    const float font_px = axis_text_metrics(axes).tick_px;
    for (const StateStrip& strip : state_strips(axes))
    {
        const StateSeries& s     = *strip.series;
        const auto         bands = state_bands(strip, m, false);
        VectorGroup        g     = named_group(4, "states");
        g.tooltip                = s.label();
        c.w.begin_group(g);
        for (const StateBand& band : bands)
        {
            const Color fill =
                state_fill(s.state_color(static_cast<size_t>(band.state)), c.style.background);
            VectorStyle box = fill_style(fill, series_alpha(s));
            box.crisp_edges = true;   // no seams between two bands
            c.w.rect(6, band.box.x, band.box.y, band.box.w, band.box.h, 0.0, box);
            const std::string& name = s.state_names()[static_cast<size_t>(band.state)];
            if (!state_name_fits(band, measure_text_width(name, font_px), font_px))
                continue;
            emit_text(c.w,
                      name,
                      band.box.x + band.box.w * 0.5f,
                      band.box.y + band.box.h * 0.5f,
                      font_px,
                      state_ink(fill, c.style.text_primary),
                      "middle",
                      VAlign::Middle);
        }
        c.w.end_group();
    }
}

// ─── Legend ─────────────────────────────────────────────────────────────────

struct LegendEntry
{
    std::string        label;
    LegendSwatch       swatch;
    Color              color;
    float              alpha;
    std::vector<Color> bands;   // of SwatchKind::States
};

LegendEntry legend_entry_for(const AxesBase& axes, const Series& s, const SvgStyle& st)
{
    const auto* states = dynamic_cast<const StateSeries*>(&s);
    return {legend_text(axes, s),
            legend_swatch(s),
            legend_layout::swatch_colormap_color(s).value_or(theme_series_color(s, st)),
            series_alpha(s),
            states ? state_sample(*states, st.background) : std::vector<Color>{}};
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

void emit_legend(SceneContext& c, const AxesBase& axes, const LegendConfig& cfg)
{
    if (!cfg.visible || cfg.position == LegendPosition::None)
        return;
    const SvgStyle& st = c.style;
    // Hidden series are not drawn, so they get no legend entry either (the
    // renderer's legend dims them: a click there shows them again).
    std::vector<LegendEntry> entries;
    std::vector<std::string> labels;
    for (const Series* s : legend_layout::legend_entries(axes))
    {
        if (!s->visible())
            continue;
        entries.push_back(legend_entry_for(axes, *s, st));
        labels.push_back(entries.back().label);
    }

    // The renderer's sizes: the smaller one only where it shows more entries.
    std::vector<float> sizes{cfg.font_size};
    if (!(cfg.font_size > 0.0f))
        sizes = {LABEL_FONT_PX, TICK_FONT_PX};
    std::vector<TextMeasure> fonts;
    for (const float px : sizes)
        fonts.push_back({[px](const std::string& t) { return measure_text_width(t, px); }, px});
    const auto legend = layout_static_legend(axes, cfg, labels, fonts, LegendPosition::None);
    if (!legend)
        return;
    const float font_px    = sizes[legend->font];
    const Rect& r          = legend->box;
    const auto& grid       = legend->grid;
    const bool  cut_middle = legend_layout::labels_start_alike(labels);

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
        c.w.rect(6, r.x, r.y, r.w, r.h, 4.0, box);
    }

    // Custom box fill: labels switch to a contrasting ink when theirs is unreadable.
    const Color label_ink = cfg.uses_bg_color()
                                ? legend_layout::label_ink(st.text_secondary,
                                                           Color{bg.r, bg.g, bg.b, bg.a * 0.92f},
                                                           st.background)
                                : st.text_secondary;
    using namespace legend_swatch_size;
    for (int i = 0; i < grid.shown; ++i)
    {
        const LegendEntry&  e      = entries[static_cast<size_t>(i)];
        const LegendSwatch& swatch = e.swatch;
        const auto [ex, ey]        = legend->cell(i);
        const float cx             = ex + WIDTH * 0.5f;
        auto        marker         = [&](MarkerStyle style, float y, float size)
        {
            VectorStyle s;
            s.color   = e.color;
            s.opacity = e.alpha;
            // Clear of the line, as in the plot.
            const auto inside =
                swatch.kind == SwatchKind::Line ? std::optional<Color>(bg) : std::nullopt;
            c.w.use_marker(6, c.marker_symbol(style, size, 0.0f, inside), cx, y, s);
        };

        switch (swatch.kind)
        {
            case SwatchKind::Line:
            {
                const float lw = legend_line_width(swatch);
                VectorStyle s  = stroke_style(e.color, lw + LINE_AA_EXTRA_PX, e.alpha);
                s.dash         = dash_array(legend_dash_pattern(swatch.line_style, WIDTH), lw);
                s.cap          = VectorLineCap::Round;
                c.w.line(6, ex, ey, ex + WIDTH, ey, s);
                if (swatch.marker != MarkerStyle::None)
                    marker(swatch.marker, ey, std::clamp(swatch.marker_size, 4.0f, 10.0f));
                break;
            }
            case SwatchKind::Marker:
                marker(swatch.marker, ey, std::clamp(swatch.marker_size, 5.0f, 10.0f));
                break;
            case SwatchKind::Stem:
                c.w.line(6,
                         cx,
                         ey + STEM_BELOW,
                         cx,
                         ey - STEM_ABOVE,
                         stroke_style(e.color, STEM_WIDTH + LINE_AA_EXTRA_PX, e.alpha));
                if (swatch.marker != MarkerStyle::None)
                    marker(swatch.marker, ey - STEM_ABOVE, STEM_HEAD);
                break;
            case SwatchKind::Fill:
            {
                VectorStyle s = fill_style(e.color, e.alpha);
                s.cls         = "swatch-fill";
                c.w.rect(6, cx - FILL * 0.5f, ey - FILL * 0.5f, FILL, FILL, FILL_RADIUS, s);
                break;
            }
            case SwatchKind::States:
            {
                const float w    = STATES_WIDTH / static_cast<float>(e.bands.size());
                float       left = cx - STATES_WIDTH * 0.5f;
                for (const Color& band : e.bands)
                {
                    c.w.rect(6, left, ey - FILL * 0.5f, w, FILL, 0.0, fill_style(band, e.alpha));
                    left += w;
                }
                break;
            }
        }
        bool        truncated = false;
        std::string label;
        if (cut_middle && !mathtext::is_math_text(e.label))
        {
            const FittedLabel fitted = fit_label_middle(
                e.label,
                legend->label_width,
                LabelFont::Label,
                [font_px](const std::string& t, LabelFont)
                { return measure_text_width(t, font_px); },
                "\xE2\x80\xA6");
            label     = fitted.text;
            truncated = fitted.truncated;
        }
        else
        {
            label = fit_label(e.label, legend->label_width, font_px, truncated);
        }
        if (truncated)   // full text as a hover tooltip in SVG viewers
        {
            VectorGroup g;
            g.indent  = 6;
            g.tooltip = e.label;
            c.w.begin_group(g);
        }
        emit_text(c.w, label, ex + WIDTH + GAP, ey, font_px, label_ink, "start", VAlign::Middle);
        if (truncated)
            c.w.end_group();
    }
    if (grid.overflow > 0)
    {
        // Every hidden entry's name (uncapped: a static file has no other
        // way to show them) as the cell's accessible name / hover tooltip in
        // SVG viewers; the visible cell keeps the plain "+N more" text.
        std::string tip;
        for (const auto& line :
             legend_layout::overflow_tooltip_lines(std::span<const std::string>(labels),
                                                   grid.shown,
                                                   static_cast<int>(labels.size())))
            tip += (tip.empty() ? "" : "\n") + line;
        VectorGroup og = named_group(6, "legend-overflow");
        og.tooltip     = tip;
        c.w.begin_group(og);
        const auto [ox, oy] = legend->cell(grid.shown);
        emit_text(c.w,
                  legend_layout::overflow_text(grid.overflow),
                  ox,
                  oy,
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

void append_command(std::string& d, char command, std::initializer_list<double> values)
{
    d += command;
    for (const double* v = values.begin(); v != values.end(); ++v)
    {
        if (v != values.begin())
            d += ' ';
        put_num(d, *v);
    }
}

// Horizontal and vertical lines as path data.
void append_lines(std::string& d, const std::vector<FrameLine>& lines)
{
    for (const FrameLine& l : lines)
    {
        append_command(d, 'M', {l.x0, l.y0});
        if (l.x0 == l.x1)
            append_command(d, 'V', {l.y1});
        else
            append_command(d, 'H', {l.x1});
    }
}

void emit_grid_2d(SceneContext& c, const Axes& axes, const DataToSvg& m, const AxesTicks& ticks)
{
    const auto&     as   = axes.axis_style();
    const GridLines grid = grid_lines(axes, m, ticks);
    if (grid.major.empty() && grid.minor.empty())
        return;
    auto emit_lines = [&](const std::vector<FrameLine>& lines, const Color& col, float w)
    {
        if (lines.empty())
            return;
        std::string d;
        append_lines(d, lines);
        VectorStyle s = stroke_style(col, w, col.a);
        s.fill        = VectorPaint::none();
        c.w.path(6, d, s);
    };

    c.w.begin_group(named_group(4, "grid"));
    emit_lines(grid.minor, c.style.grid_minor, std::max(1.0f, as.grid_width * 0.5f));
    emit_lines(grid.major,
               as.grid_color.a > 0.0f ? as.grid_color : c.style.grid_major,
               as.grid_width);
    c.w.end_group();
}

// The bands of the marked ranges, below the grid and the data.
void emit_marked_bands(SceneContext& c, const Axes& axes, const std::vector<MarkedBand>& bands)
{
    if (bands.empty())
        return;
    const Rect  vp     = axes.viewport();
    const float bottom = vp.y + vp.h;
    c.w.begin_group(named_group(4, "marked-ranges"));
    for (const MarkedBand& band : bands)
    {
        const VectorPoint area[4] = {{band.x0, vp.y},
                                     {band.x1, vp.y},
                                     {band.x1, bottom},
                                     {band.x0, bottom}};
        if (band.x1 > band.x0)
            c.w.polygon(6, area, fill_style(band.color, band.color.a * MarkedBand::FILL_OPACITY));
        const VectorStyle edge =
            stroke_style(band.color, 1.0f, band.color.a * MarkedBand::EDGE_OPACITY);
        if (band.starts)
            c.w.line(6, band.x0, vp.y, band.x0, bottom, edge);
        if (band.ends && band.x1 > band.x0)
            c.w.line(6, band.x1, vp.y, band.x1, bottom, edge);
    }
    c.w.end_group();
}

// Their names, above the data.
void emit_marked_names(SceneContext& c, const std::vector<MarkedBand>& bands, float font_px)
{
    if (std::ranges::all_of(bands, [](const MarkedBand& b) { return b.name.text.empty(); }))
        return;
    c.w.begin_group(named_group(4, "marked-range-names"));
    for (const MarkedBand& band : bands)
    {
        if (band.name.text.empty())
            continue;
        VectorText t;
        t.indent     = 6;
        t.text       = band.name.text;
        t.x          = band.name.x;
        t.y          = band.name.y + baseline_offset(VAlign::Top, font_px);
        t.font_px    = font_px;
        t.color      = c.style.text_primary;
        t.halo       = true;
        t.halo_color = c.style.background;
        t.halo_width = 2.0f;
        c.w.text(t);
    }
    c.w.end_group();
}

// Axes::text / Axes::annotate annotations, clipped to the plot area unless
// TextAnnotation::clip() is off.
void emit_annotations(SceneContext& c, const Axes& axes, const DataToSvg& m, int clip)
{
    if (axes.annotations().empty())
        return;

    // Another group begins where the clipping changes: they stay in their order.
    const auto begin_group = [&c, clip](bool clipped)
    {
        VectorGroup ag = named_group(4, "annotations");
        ag.clip        = clipped ? clip : -1;
        c.w.begin_group(ag);
    };
    const auto& first   = axes.annotations().front();
    bool        clipped = !first || first->clip();
    begin_group(clipped);
    for (const auto& ann : axes.annotations())
    {
        if (!ann || !ann->visible() || ann->text().empty())
            continue;
        if (ann->clip() != clipped)
        {
            clipped = ann->clip();
            c.w.end_group();
            begin_group(clipped);
        }
        const auto ax = static_cast<float>(m.map_x(ann->x()));
        const auto ay = static_cast<float>(m.map_y(ann->y()));
        if (!std::isfinite(ax) || !std::isfinite(ay))
            continue;

        // Unset colour follows the theme text colour, as in the renderer.
        const Color col = ann->color().value_or(c.style.text_primary);
        const float fs  = ann->font_size() > 0.0f ? ann->font_size() : LABEL_FONT_PX;
        const float w   = measure_text_width(ann->text(), fs, ann->bold());
        const auto  box = annotation_layout::text_box(ax, ay, w, fs, ann->halign(), ann->valign());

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
                    annotation_layout::annotation_extent(*ann, ax, ay, w, fs),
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

        VectorText t;
        t.indent  = 6;
        t.cls     = "annotation";
        t.bold    = ann->bold();
        t.text    = ann->text();
        t.x       = ax;
        t.y       = box.y1 + baseline_offset(VAlign::Bottom, fs);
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

// The texts of ShapeSeries (data-space labels), clipped to the plot area.
void emit_shape_texts(SceneContext& c, const Axes& axes, const DataToSvg& m, int clip)
{
    static constexpr const char* anchors[] = {"start", "middle", "end"};
    static constexpr VAlign      valigns[] = {VAlign::Top, VAlign::Middle, VAlign::Bottom};
    for (const auto& sp : axes.series())
    {
        auto* shape_src = dynamic_cast<const ShapeSeries*>(sp.get());
        if (!shape_src || !shape_src->visible())
            continue;
        ShapeSeries shape = *shape_src;   // its text is generated with the geometry
        shape.rebuild_geometry();
        if (shape.text_annotations().empty())
            continue;
        VectorGroup g = named_group(4, "shape-texts");
        g.clip        = clip;
        c.w.begin_group(g);
        const Color sc = theme_series_color(shape, c.style);
        for (const auto& ann : shape.text_annotations())
        {
            const auto x = m.map_x(shape.x_offset() + ann.x);
            const auto y = m.map_y(shape.y_offset() + ann.y);
            if (!std::isfinite(x) || !std::isfinite(y))
                continue;
            Color tc = ann.text_color.a > 0.01f ? ann.text_color : sc;
            tc.a *= shape.opacity();
            emit_text(c.w,
                      ann.content,
                      x,
                      y,
                      ann.font_size > 0.0f ? ann.font_size : LABEL_FONT_PX,
                      tc,
                      anchors[std::clamp(ann.align, 0, 2)],
                      valigns[std::clamp(ann.valign, 0, 2)]);
        }
        c.w.end_group();
    }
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
    const SvgStyle& st = c.style;
    const DataToSvg m  = axes_data_map(axes);

    c.w.begin_group(named_group(2, "axes"));
    const AxesTicks ticks    = axes_ticks(axes);
    const float     names_px = axis_text_metrics(axes).tick_px;
    const auto      bands    = marked_bands(
        axes,
        m,
        st.marked_range,
        {[names_px](const std::string& t) { return measure_text_width(t, names_px); }, names_px});
    emit_marked_bands(c, axes, bands);
    emit_grid_2d(c, axes, m, ticks);
    emit_state_strips(c, axes, m);

    // Series data, clipped to the plot area.
    const int   clip = clip_rect(c, vp);
    VectorGroup sg   = named_group(4, "series");
    sg.clip          = clip;
    c.w.begin_group(sg);
    for (const auto& sp : axes.series())
    {
        // Match the renderer: hidden series are not drawn.
        if (sp && sp->visible())
            emit_shapes_or_picture(c,
                                   vp,
                                   [&](SceneContext& part) { emit_series_2d(part, *sp, m); });
    }
    c.w.end_group();

    // Text annotations (above the series, clipped to the plot area).
    emit_marked_names(c, bands, names_px);
    emit_annotations(c, axes, m, clip);
    emit_shape_texts(c, axes, m, clip);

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
    const auto title_width = [&tm, &as](const std::string& t, LabelFont f)
    { return measure_text_width(t, tm.title_font_px(f), as.title_bold); };
    {
        const AxesFrame frame = axes_frame(axes, m, ticks);
        std::string     d;
        const double    left = vp.x, right = vp.x + vp.w, top = vp.y, bottom = vp.y + vp.h;
        if (frame.right_edge)
            append_lines(d, {{right, top, right, bottom}});
        if (frame.border == BorderKind::LeftBottom)
        {
            append_command(d, 'M', {left, top});
            append_command(d, 'V', {bottom});
            append_command(d, 'H', {right});
        }
        else if (frame.border == BorderKind::Box)
        {
            append_command(d, 'M', {left, top});
            append_command(d, 'H', {right});
            append_command(d, 'V', {bottom});
            append_command(d, 'H', {left});
            d += 'Z';
        }
        for (const FrameLine& tick : frame.ticks)
        {
            append_command(d, 'M', {tick.x0, tick.y0});
            if (tick.x0 == tick.x1)
                append_command(d, 'v', {tick.y1 - tick.y0});
            else
                append_command(d, 'h', {tick.x1 - tick.x0});
        }
        if (!d.empty())
        {
            VectorStyle s = stroke_style(st.axis_line, 1.0f, st.axis_line.a);
            s.cls         = "axis";
            s.fill        = VectorPaint::none();
            c.w.path(4, d, s);
        }
    }

    // Tick labels and their shared offsets.
    const float      tick_padding = tm.px(5.0f);
    const TickLabels tick_text    = tick_labels(
        axes,
        m,
        ticks,
        {[tick_px](const std::string& t) { return measure_text_width(t, tick_px); }, tick_px});
    c.w.begin_group(named_group(4, "tick-labels"));
    for (const PlacedText& t : tick_text.texts)
        emit_text(c.w, t.text, t.x, t.y, tick_px, tick_col, anchor_name(t.halign), t.valign);
    c.w.end_group();

    // Axis labels and title, fitted by the rules shared with the GPU/raster text path
    // (core/label_layout): the X label and title keep clear of the offsets on their rows,
    // the rotated Y label fits the axes height, and long labels are shortened instead of
    // running into neighbouring subplots or past the image edge.
    if (axes_shown(axes) && !axes.get_xlabel().empty())
    {
        const FittedLabel fit =
            fit_axes_xlabel(axes.get_xlabel(), vp.w, tick_text.x_offset_reserve, axes_label_width);
        const CenteredLabelSlot slot =
            centered_label_slot(vp.x, vp.w, 0.0f, tick_text.x_offset_reserve);
        const float cx = centered_label_x(vp.x, vp.w, slot, axes_label_width(fit.text, fit.font));
        emit_fitted_label(c.w,
                          fit,
                          tm.font_px(fit.font),
                          axes.get_xlabel(),
                          cx,
                          tick_text.x_label_row,
                          label_col,
                          "middle",
                          VAlign::Top);
    }
    if (axes_shown(axes) && !axes.get_ylabel().empty())
    {
        const FittedLabel fit = fit_axes_ylabel(axes.get_ylabel(), vp.h, axes_label_width);
        const float       out = tl + tick_padding + tick_text.y_labels_width + tm.px(6.0f)
                          + tm.font_px(fit.font) * 0.5f;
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
            fit_axes_title(axes.get_title(), vp.w, tick_text.y_offset_reserve, title_width);
        const CenteredLabelSlot slot =
            centered_label_slot(vp.x, vp.w, tick_text.y_offset_reserve, 0.0f);
        const float cx =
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
            TextExtra{.medium = true, .bold = as.title_bold});
    }

    if (const Axes* twin = axes.twin())
        emit_axes_2d(c, *twin, legend);
    if (!right_y)
        emit_legend(c, axes, legend);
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

void emit_axes_3d(SceneContext& c, const Axes3D& axes, const Figure& figure)
{
    const Rect vp = axes.viewport();
    if (!(vp.w >= 1.0f) || !(vp.h >= 1.0f))
        return;
    const SvgStyle& st = c.style;

    const Axes3DView  view  = axes3d_view(axes);
    const Axes3DTicks ticks = axes3d_ticks(axes);
    const Rect        cell  = axes3d_cell_rect(vp,
                                       figure.style(),
                                       static_cast<float>(figure.width()),
                                       static_cast<float>(figure.height()),
                                       axes.text_scale());

    c.w.begin_group(named_group(2, "axes axes3d"));
    {
        VectorGroup cg;
        cg.indent = 4;
        cg.clip   = clip_rect(c, cell);
        c.w.begin_group(cg);
    }

    // ── Grid on the back faces (behind everything) ──
    {
        std::string d;
        for (const Line3D& l : grid_lines(axes, view, ticks))
        {
            const auto a = view.project(l.from);
            const auto b = view.project(l.to);
            if (!a || !b)
                continue;
            append_command(d, 'M', {a->x, a->y});
            append_command(d, 'L', {b->x, b->y});
        }
        const Color& g   = st.grid_major;
        const Color& own = axes.axis_style().grid_color;
        const Color  blended =
            axis_color_is_set(own)
                 ? own
                 : Color{g.r * 0.7f + 0.3f, g.g * 0.7f + 0.3f, g.b * 0.7f + 0.3f, 0.35f};
        if (!d.empty())
            c.w.path(6, d, stroke_group_style("grid", blended, 1.0f, blended.a));
    }

    // ── Painter-sorted primitives: box, tick marks, arrows and series ──
    std::vector<Prim3D>  prims;
    std::vector<Group3D> groups;

    auto add_segment = [&](uint32_t group, const vec3& a, const vec3& b, const Color* col)
    {
        const auto pa = view.project(a);
        const auto pb = view.project(b);
        if (!pa || !pb)
            return;
        Prim3D p;
        p.p[0]  = pa->x;
        p.p[1]  = pa->y;
        p.p[2]  = pb->x;
        p.p[3]  = pb->y;
        p.depth = 0.5f * (pa->depth + pb->depth);
        p.group = group;
        p.kind  = Prim3D::Segment;
        if (col)
        {
            p.color     = *col;
            p.has_color = true;
        }
        prims.push_back(p);
    };
    auto add_triangle =
        [&](uint32_t group, const std::array<vec3, 3>& v, const Color& col, float opacity)
    {
        Prim3D p;
        float  dsum = 0;
        for (size_t k = 0; k < 3; ++k)
        {
            const auto at = view.project(v[k]);
            if (!at)
                return;
            p.p[2 * k]     = at->x;
            p.p[2 * k + 1] = at->y;
            dsum += at->depth;
        }
        p.depth     = dsum / 3.0f;
        p.group     = group;
        p.kind      = Prim3D::Triangle;
        p.color     = col;
        p.has_color = true;
        p.opacity   = opacity;
        prims.push_back(p);
    };

    auto add_lines = [&](std::string_view cls, const std::vector<Line3D>& lines, const Color& color)
    {
        const auto gi = static_cast<uint32_t>(groups.size());
        groups.push_back({stroke_group_style(cls, color, 1.2f, color.a), -1, false});
        for (const Line3D& l : lines)
            add_segment(gi, l.from, l.to, nullptr);
    };
    add_lines("box", box_lines(axes, view), st.axis_line);
    const Color& g = st.grid_major;
    add_lines("tick-marks",
              tick_marks(view, ticks),
              Color{g.r * 0.8f, g.g * 0.8f, g.b * 0.8f, g.a});

    // The axis arrows: a flat shaft and head for the renderer's solid ones.
    for (const AxisArrow& a : axis_arrows(axes, view, cell))
    {
        const auto from = view.project(a.line.from);
        const auto tip  = view.project(a.line.to);
        if (!from || !tip)
            continue;
        const auto  shaft_group = static_cast<uint32_t>(groups.size());
        VectorStyle shaft       = stroke_group_style("axis-arrow", a.color, 3.0f, a.color.a);
        shaft.cap               = VectorLineCap::Round;
        groups.push_back({std::move(shaft), -1, false});
        add_segment(shaft_group, a.line.from, a.line.to, nullptr);

        const float dx = tip->x - from->x;
        const float dy = tip->y - from->y;
        const float dl = std::sqrt(dx * dx + dy * dy);
        if (!(dl > 1.0f))
            continue;
        VectorStyle head = fill_style(a.color, a.color.a);
        head.cls         = "axis-arrow-head";
        Prim3D p;
        p.group = static_cast<uint32_t>(groups.size());
        groups.push_back({std::move(head), -1, false});
        const float ux = dx / dl;
        const float uy = dy / dl;
        const float hl = std::min(9.0f, dl * 0.5f);
        p.kind         = Prim3D::Triangle;
        p.depth        = tip->depth;
        p.p[0]         = tip->x + ux * hl * 0.6f;
        p.p[1]         = tip->y + uy * hl * 0.6f;
        p.p[2]         = tip->x - ux * hl * 0.4f - uy * hl * 0.45f;
        p.p[3]         = tip->y - uy * hl * 0.4f + ux * hl * 0.45f;
        p.p[4]         = tip->x - ux * hl * 0.4f + uy * hl * 0.45f;
        p.p[5]         = tip->y - uy * hl * 0.4f - ux * hl * 0.45f;
        prims.push_back(p);
    }

    // Lighting (a zero light_dir selects the shader default), in normalized box space.
    const Camera& cam       = view.camera;
    auto          to_world  = [&](const vec3& p) { return view.to_box(p); };
    auto          model_dir = [&](const vec3& d)
    {
        const auto& m = view.model.m;   // as in the shaders: scaled, not mirrored
        return vec3_normalize(vec3{d.x * std::fabs(static_cast<double>(m[0])),
                                   d.y * std::fabs(static_cast<double>(m[5])),
                                   d.z * std::fabs(static_cast<double>(m[10]))});
    };
    vec3 ld = axes.lighting_enabled() ? axes.light_dir() : vec3{0, 0, 0};
    if (vec3_dot(ld, ld) < 0.001)
        ld = {0.5, 0.7, 1.0};
    Lighting3D base_light;
    base_light.cam_pos = cam.position;
    base_light.light   = model_dir(ld);
    // Headlight (shader_light_dir): from the camera, already in box space.
    if (axes.lighting_enabled() && axes.light_mode() == LightMode::Headlight
        && vec3_length_sq(cam.position - cam.target) > 1e-12)
        base_light.light = vec3_normalize(cam.position - cam.target);
    base_light.fill_light = model_dir({-0.3, -0.5, 0.4});
    base_light.enabled    = axes.lighting_enabled();
    {
        // Normal matrix = inverse transpose of the model's 3x3 part, whose
        // columns are the cross products of the model columns (over det).
        const auto&  m = view.model.m;
        const vec3   c0{m[0], m[1], m[2]}, c1{m[4], m[5], m[6]}, c2{m[8], m[9], m[10]};
        const double det = vec3_dot(c0, vec3_cross(c1, c2));
        const double inv = std::fabs(det) > 1e-30 ? 1.0 / det : 1.0;
        base_light.nm[0] = vec3_cross(c1, c2) * inv;
        base_light.nm[1] = vec3_cross(c2, c0) * inv;
        base_light.nm[2] = vec3_cross(c0, c1) * inv;
    }
    // Material defaults as in surface3d.frag / mesh3d.frag.
    auto material = [&](const Material3D& m)
    {
        Lighting3D l = base_light;
        l.ambient    = m.ambient > 0.001f ? m.ambient : 0.40f;
        l.specular   = m.specular > 0.001f ? m.specular : 0.12f;
        l.shininess  = m.shininess > 1.0f ? m.shininess : 32.0f;
        return l;
    };

    // Depth cue (apply_depth_cue in the 3D shaders): fade towards the
    // background by strength (series depth shade, at least Axes3D::fog())
    // times the depth of the point within the box.
    float cue_near = 0.0f, cue_far = 0.0f;
    axes3d_box::depth_cue_range(view.view, cue_near, cue_far);
    auto cue = [&](const Color& base, const vec3& data_pos, float strength)
    {
        const float sv = std::max(strength, axes.fog());
        if (!(sv > 0.0f))
            return base;
        const float t =
            sv * axes3d_box::depth_cue_t(view.view, cue_near, cue_far, to_world(data_pos));
        const Color& bg = st.background;
        return Color{base.r + (bg.r - base.r) * t,
                     base.g + (bg.g - base.g) * t,
                     base.b + (bg.b - base.b) * t,
                     base.a};
    };
    // The shaders discard what is outside the normalized box: clip to it.
    constexpr double BOX = Axes3D::box_half_size() + 1e-3;
    struct Corner
    {
        vec3 data, world;
        vec3 normal{0, 0, 0};
    };
    auto corner  = [&](const vec3& data) { return Corner{data, to_world(data)}; };
    auto between = [](const Corner& a, const Corner& b, double t)
    {
        return Corner{a.data + (b.data - a.data) * t,
                      a.world + (b.world - a.world) * t,
                      vec3_normalize(a.normal + (b.normal - a.normal) * t)};
    };
    // Distances inside the six faces of the box, negative outside.
    auto inside = [](const Corner& p, int face)
    {
        const double v = face / 2 == 0 ? p.world.x : face / 2 == 1 ? p.world.y : p.world.z;
        return face % 2 == 0 ? BOX - v : BOX + v;
    };
    auto finite3 = [](const vec3& v)
    { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
    auto clip_segment = [&](Corner& a, Corner& b)
    {
        for (int face = 0; face < 6; ++face)
        {
            const double da = inside(a, face);
            const double db = inside(b, face);
            if (da < 0.0 && db < 0.0)
                return false;
            if (da < 0.0)
                a = between(a, b, da / (da - db));
            else if (db < 0.0)
                b = between(b, a, db / (db - da));
        }
        return true;
    };
    std::vector<Corner> polygon, clipped;
    auto                clip_polygon = [&]   // true: something was cut off
    {
        bool cut = false;
        for (int face = 0; face < 6; ++face)
        {
            if (std::none_of(polygon.begin(),
                             polygon.end(),
                             [&](const Corner& p) { return inside(p, face) < 0.0; }))
                continue;
            cut = true;
            clipped.clear();
            for (size_t i = 0; i < polygon.size(); ++i)
            {
                const Corner& a  = polygon[i];
                const Corner& b  = polygon[(i + 1) % polygon.size()];
                const double  da = inside(a, face);
                const double  db = inside(b, face);
                if (da >= 0.0)
                    clipped.push_back(a);
                if ((da < 0.0) != (db < 0.0))
                    clipped.push_back(between(a, b, da / (da - db)));
            }
            polygon.swap(clipped);
        }
        return cut;
    };

    // Sort depth of an edge point moved 1% of the box towards the camera
    // (surface3d.vert pulls edges too), so it paints over the faces around it.
    const mat4 clip_from_world = mat4_mul(view.projection, view.view);
    auto       pulled_depth    = [&](vec3 w)
    {
        const vec3 dir = cam.position - w;
        if (vec3_length_sq(dir) > 1e-12)
            w += vec3_normalize(dir) * (0.01 * 2.0 * Axes3D::box_half_size());
        const vec4 cp = mat4_mul_vec4(clip_from_world, vec4{w, 1.0});
        return std::fabs(cp.w) > 1e-12 ? static_cast<float>(cp.z / cp.w) : 1.0f;
    };

    std::vector<Series3DPrimitive> draws;
    for (const auto& sp : axes.series())
    {
        if (!sp || !sp->visible())
            continue;
        const Series3DModule* module = find_series3d_module(*sp);
        if (!module)
        {
            // The vector export callback describes 2D geometry only.
            if (auto* cs = dynamic_cast<const CustomSeries*>(sp.get()))
                note_custom_series_skipped(c, *cs, "plugin series in 3D axes cannot be exported");
            continue;
        }
        const std::unique_ptr<Series> copy =
            module->prepared_copy ? module->prepared_copy(*sp) : nullptr;
        const Series& s   = copy ? *copy : *sp;
        Color         col = theme_series_color(s, st);
        col.a             = series_alpha(s);
        draws.clear();
        module->build(SeriesView{.series     = s,
                                 .color      = col,
                                 .background = st.background,
                                 .opacity    = s.opacity()},
                      draws);
        const Series3DGeometry geo = module->geometry(s, view.origin);
        const size_t           nv  = geo.vertices.size() / 6;

        auto point  = [&](size_t i) { return view.origin + vec3{geo.x[i], geo.y[i], geo.z[i]}; };
        auto vertex = [&](std::span<const float> v, size_t i)
        { return view.origin + vec3{v[i * 6], v[i * 6 + 1], v[i * 6 + 2]}; };
        auto normal = [&](size_t i)
        { return vec3{geo.vertices[i * 6 + 3], geo.vertices[i * 6 + 4], geo.vertices[i * 6 + 5]}; };

        for (const Series3DPrimitive& p : draws)
        {
            using Kind             = Series3DPrimitive::Kind;
            const auto       gi    = static_cast<uint32_t>(groups.size());
            const float      alpha = clamp01(p.color.a);
            const Lighting3D lt    = material(p.material);
            // Colour and alpha differ along a primitive that is coloured by value.
            const bool by_value = p.value_alpha || (p.colormap && !p.colormap->is_none());
            const bool fades    = p.depth_shade > 0.0f || axes.fog() > 0.0f;
            const bool own      = by_value || fades || p.lit;
            // Prim3D::opacity: 1 leaves the group's.
            auto own_opacity = [&](float a) { return std::fabs(a - alpha) > 1e-4f ? a : 1.0f; };
            switch (p.kind)
            {
                case Kind::Polyline:
                {
                    VectorStyle ls =
                        stroke_group_style(p.name, p.color, p.size + LINE_AA_EXTRA_PX, alpha);
                    ls.cap = VectorLineCap::Round;
                    groups.push_back({std::move(ls), -1, false});
                    constexpr double END_PX    = 8.0;
                    const float      lift      = p.size + 2.0f * LINE_AA_EXTRA_PX + p.lift;
                    auto             add_piece = [&](const vec3& from, const vec3& to)
                    {
                        const Color cc =
                            fades ? cue(p.color, (from + to) * 0.5, p.depth_shade) : p.color;
                        const size_t n0 = prims.size();
                        add_segment(gi, from, to, fades ? &cc : nullptr);
                        if (prims.size() > n0)
                            prims.back().depth =
                                0.5f
                                * (view.lifted_depth(from, lift) + view.lifted_depth(to, lift));
                    };
                    const DashPattern        dashes = get_dash_pattern(p.line, p.size);
                    const std::vector<float> phase =
                        dashes.count > 0 ? view.dash_phases(geo.x, geo.y, geo.z, dashes.total)
                                         : std::vector<float>{};
                    const size_t end    = size_t{p.first} + p.count;
                    const auto   clip_w = [&](const vec3& at)
                    { return mat4_mul_vec4(view.data_to_clip, vec4{at - view.origin, 1.0}).w; };
                    const auto sample = [&](size_t i)
                    { return i >= p.first && i < end && finite3(point(i)); };
                    for (size_t i = p.first; i < end; ++i)
                    {
                        if (!sample(i))
                            continue;
                        Corner     a    = corner(point(i));
                        const bool lone = !sample(i + 1);
                        if (lone && sample(i - 1))
                            continue;
                        Corner b = lone ? a : corner(point(i + 1));
                        if (!clip_segment(a, b))
                            continue;
                        const auto pa = view.project(a.data);
                        const auto pb = view.project(b.data);
                        if (!pa || !pb)
                            continue;
                        const double len = std::hypot(pb->x - pa->x, pb->y - pa->y);
                        if (lone || !(len > 0.0))
                        {
                            add_piece(a.data, b.data);   // a dot
                            continue;
                        }
                        // From one place on the screen to another, in pixels from a.
                        const double wa   = clip_w(a.data);
                        const double wb   = clip_w(b.data);
                        const auto   draw = [&](double from, double to)
                        {
                            const auto at = [&](double px)
                            {
                                const double t = px / len;
                                return px <= 0.0 ? a.data
                                       : px >= len
                                           ? b.data
                                           : between(a, b, t * wa / (wb + t * (wa - wb))).data;
                            };
                            add_piece(at(from), at(to));
                        };
                        if (dashes.count == 0)
                        {
                            // Painted in the order of their middles, a long segment that
                            // comes nearer would cover the marker at its far end: the
                            // ends are pieces of their own.
                            const double cut = len > 3.0 * END_PX && alpha >= 0.99f ? END_PX : 0.0;
                            if (cut > 0.0)
                                draw(0.0, cut);
                            draw(cut, len - cut);
                            if (cut > 0.0)
                                draw(len - cut, len);
                            continue;
                        }
                        // The dashes as pieces with round ends (dash_core_dist in
                        // line3d.frag), those that can be in the plot.
                        const auto   start = view.project(point(i));
                        const double at_a =
                            phase[i]
                            + (start ? std::hypot(pa->x - start->x, pa->y - start->y) : 0.0);
                        const Rect&  vp    = view.viewport;
                        const double reach = std::hypot(vp.w, vp.h);
                        const double mid   = ((vp.x + vp.w / 2 - pa->x) * (pb->x - pa->x)
                                            + (vp.y + vp.h / 2 - pa->y) * (pb->y - pa->y))
                                           / len;
                        const double lo = std::max(0.0, mid - reach);
                        const double hi = std::min(len, mid + reach);
                        for (double base =
                                 std::floor((at_a + lo) / dashes.total) * dashes.total - at_a;
                             base < hi;
                             base += dashes.total)
                        {
                            double acc = base;
                            for (int k = 0; k + 1 < dashes.count; k += 2)
                            {
                                const double on   = dashes.segments[k];
                                const double cap  = std::min(on, double{p.size}) / 2;
                                const double from = std::max(acc + cap, lo);
                                const double to   = std::min(acc + on - cap, hi);
                                if (from <= to)
                                    draw(from, to);
                                acc += on + dashes.segments[k + 1];
                            }
                        }
                    }
                    break;
                }
                case Kind::Markers:
                {
                    const ScatterMarker mk = scatter_marker(p.marker, p.colormap != nullptr, st);
                    VectorStyle         ms;
                    ms.cls            = p.name;
                    ms.color          = p.color;
                    ms.fill_opacity   = alpha;
                    ms.stroke_opacity = alpha;
                    groups.push_back(
                        {std::move(ms), c.marker_symbol(mk.style, p.size, mk.edge_mix), false});
                    for (size_t i = p.first; i < size_t{p.first} + p.count; ++i)
                    {
                        const vec3 data = point(i);
                        if (!finite3(data))
                            continue;
                        Corner at = corner(data);
                        bool   in = true;
                        for (int face = 0; face < 6; ++face)
                            in = in && inside(at, face) >= 0.0;
                        const auto screen = in ? view.project(data) : std::nullopt;
                        if (!screen)
                            continue;
                        Prim3D m;
                        m.p[0]  = screen->x;
                        m.p[1]  = screen->y;
                        m.depth = view.lifted_depth(
                            data,
                            (geo.point_size.empty() ? p.size : geo.point_size[i]) + p.lift);
                        m.group = gi;
                        m.kind  = Prim3D::Marker;
                        m.color = p.color;
                        if (!geo.point_color.empty() && geo.point_color[i].a >= 0.0f)
                        {
                            m.color     = geo.point_color[i];
                            m.has_color = true;
                            m.opacity   = own_opacity(alpha * m.color.a);
                        }
                        if (!geo.point_size.empty())
                        {
                            if (!(geo.point_size[i] > 0.0f))
                                continue;
                            m.symbol = c.marker_symbol(mk.style, geo.point_size[i], mk.edge_mix);
                        }
                        if (fades)
                        {
                            m.color     = cue(m.color, data, p.depth_shade);
                            m.has_color = true;
                        }
                        prims.push_back(m);
                    }
                    break;
                }
                case Kind::Triangles:
                {
                    const bool opaque = !p.translucent();
                    groups.push_back({lit_group_style(p.name, alpha, opaque), -1, opaque});
                    const auto   idx  = geo.triangles;
                    const size_t last = std::min(idx.size(), size_t{p.first} + p.count);
                    for (size_t t = p.first; t + 2 < last; t += 3)
                    {
                        if (idx[t] >= nv || idx[t + 1] >= nv || idx[t + 2] >= nv)
                            continue;
                        polygon.clear();
                        for (size_t k = 0; k < 3; ++k)
                        {
                            polygon.push_back(corner(vertex(geo.vertices, idx[t + k])));
                            polygon.back().normal = lt.world_normal(normal(idx[t + k]));
                        }
                        if (!std::all_of(polygon.begin(),
                                         polygon.end(),
                                         [&](const Corner& v) { return finite3(v.data); }))
                            continue;
                        const bool cut = clip_polygon();
                        for (size_t k = 1; k + 1 < polygon.size(); ++k)
                        {
                            const std::array<const Corner*, 3> v{&polygon[0],
                                                                 &polygon[k],
                                                                 &polygon[k + 1]};
                            std::array<vec3, 3>                at, w, n;
                            std::array<Color, 3>               base;
                            vec3                               mean{0, 0, 0};
                            for (size_t q = 0; q < 3; ++q)
                            {
                                at[q] = v[q]->data;
                                w[q]  = v[q]->world;
                                n[q]  = v[q]->normal;
                                mean += at[q] * (1.0 / 3.0);
                                base[q] = by_value ? p.color_at(at[q].z) : p.color;
                            }
                            // Cutting through a corner leaves slivers without an area.
                            if (cut && vec3_length_sq(vec3_cross(w[1] - w[0], w[2] - w[0])) < 1e-18)
                                continue;
                            add_triangle(gi,
                                         at,
                                         cue(lt.shade(base, w, n), mean, p.depth_shade),
                                         by_value ? own_opacity(p.color_at(mean.z).a) : 1.0f);
                        }
                    }
                    break;
                }
                case Kind::Edges:
                case Kind::FloorLines:
                {
                    const bool on_floor = p.kind == Kind::FloorLines;
                    groups.push_back(
                        {stroke_group_style(p.name, p.color, p.over_faces ? 0.8f : 1.0f, alpha),
                         -1,
                         false});
                    const std::vector<float> floor =
                        on_floor ? module->floor_lines(s, view.origin) : std::vector<float>{};
                    const std::span<const float> verts =
                        on_floor ? std::span<const float>(floor) : geo.vertices;
                    const double floor_z = axes3d_box::back_plane(view.faces, 2, view.lo, view.hi);
                    const size_t end     = on_floor
                                               ? verts.size() / 6
                                               : std::min(geo.edges.size(), size_t{p.first} + p.count);
                    for (size_t k = p.first; k + 1 < end; k += 2)
                    {
                        const size_t ia = on_floor ? k : geo.edges[k];
                        const size_t ib = on_floor ? k + 1 : geo.edges[k + 1];
                        if (!on_floor && (ia >= nv || ib >= nv))
                            continue;
                        vec3         da    = vertex(verts, ia);
                        vec3         db    = vertex(verts, ib);
                        const double level = da.z;
                        if (on_floor)
                            da.z = db.z = floor_z;
                        if (!finite3(da) || !finite3(db))
                            continue;
                        Corner a = corner(da);
                        Corner b = corner(db);
                        if (!clip_segment(a, b))
                            continue;
                        const vec3  mid = (a.data + b.data) * 0.5;
                        Color       cc  = by_value ? p.color_at(on_floor ? level : mid.z) : p.color;
                        const float opacity = by_value ? own_opacity(cc.a) : 1.0f;
                        if (p.lit)
                        {
                            const vec3 rgb =
                                lt.shade_point({cc.r, cc.g, cc.b},
                                               (a.world + b.world) * 0.5,
                                               vec3_normalize(lt.world_normal(normal(ia))
                                                              + lt.world_normal(normal(ib))));
                            cc = Color{static_cast<float>(rgb.x),
                                       static_cast<float>(rgb.y),
                                       static_cast<float>(rgb.z),
                                       cc.a};
                        }
                        cc              = cue(cc, mid, p.depth_shade);
                        const size_t n0 = prims.size();
                        add_segment(gi, a.data, b.data, own ? &cc : nullptr);
                        if (prims.size() == n0)
                            continue;
                        prims.back().opacity = opacity;
                        if (p.over_faces)
                            prims.back().depth =
                                0.5f * (pulled_depth(a.world) + pulled_depth(b.world));
                    }
                    break;
                }
            }
        }
    }

    // Far to near.
    std::stable_sort(prims.begin(),
                     prims.end(),
                     [](const Prim3D& a, const Prim3D& b) { return a.depth > b.depth; });

    emit_shapes_or_picture(c,
                           cell,
                           [&](SceneContext& part)
                           {
                               uint32_t current = UINT32_MAX;
                               for (const auto& p : prims)
                               {
                                   const Group3D& g = groups[p.group];
                                   if (p.group != current)
                                   {
                                       if (current != UINT32_MAX)
                                           part.w.end_group();
                                       VectorGroup vg;
                                       vg.indent = 6;
                                       vg.style  = g.style;
                                       part.w.begin_group(vg);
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
                                           if (p.has_color)
                                               s.fill = VectorPaint::rgb(p.color);
                                           if (g.seam_stroke)
                                               s.stroke = VectorPaint::rgb(p.color);
                                           if (p.opacity < 1.0f)
                                               s.fill_opacity = p.opacity;
                                           part.w.path(8, d, s);
                                           break;
                                       }
                                       case Prim3D::Segment:
                                       {
                                           VectorStyle s;
                                           if (p.has_color)
                                               s.stroke = VectorPaint::rgb(p.color);
                                           if (p.opacity < 1.0f)
                                               s.stroke_opacity = p.opacity;
                                           part.w.line(8, p.p[0], p.p[1], p.p[2], p.p[3], s);
                                           break;
                                       }
                                       case Prim3D::Marker:
                                       {
                                           VectorStyle own;
                                           if (p.has_color)
                                               own.color = p.color;
                                           if (p.opacity < 1.0f)
                                               own.fill_opacity = own.stroke_opacity = p.opacity;
                                           part.w.use_marker(8,
                                                             p.symbol >= 0 ? p.symbol : g.symbol,
                                                             p.p[0],
                                                             p.p[1],
                                                             own);
                                           break;
                                       }
                                   }
                               }
                               if (current != UINT32_MAX)
                                   part.w.end_group();
                           });
    c.w.end_group();   // end clipped group

    // ── Labels, on top of everything ──
    // AxisStyle sizes / tick colour (unset → theme), as in the renderer.
    const AxisTextMetrics tm       = axis_text_metrics(axes);
    const Color           tick_col = axis_color_is_set(axes.axis_style().tick_color)
                                         ? axes.axis_style().tick_color
                                         : st.tick_label;
    auto measure = [](const std::string& t, float font_px, bool bold = false) -> TextSize
    { return {measure_text_width(t, font_px, bold), font_px}; };
    const Axes3DLabels text =
        axes3d_labels(axes,
                      view,
                      ticks,
                      cell,
                      {[&](const std::string& t) { return measure(t, tm.tick_px); },
                       [&](const std::string& t) { return measure(t, tm.label_px); },
                       [&](const std::string& t, LabelFont f)
                       { return measure(t, tm.title_font_px(f), axes.axis_style().title_bold); }});
    emit_fitted_label(c.w,
                      text.title,
                      tm.title_font_px(text.title.font),
                      axes.get_title(),
                      text.title_rect.x + text.title_rect.w * 0.5f,
                      text.title_rect.y,
                      st.text_primary,
                      "middle",
                      VAlign::Top,
                      TextExtra{.medium = true, .bold = axes.axis_style().title_bold});
    for (const auto& t : text.arrows)
        emit_text(c.w, t.text, t.x, t.y, tm.label_px, t.color, anchor_name(t.halign), t.valign);
    c.w.begin_group(named_group(4, "tick-labels"));
    for (const auto& t : text.ticks)
        emit_text(c.w,
                  t.text,
                  t.x,
                  t.y,
                  tm.tick_px,
                  t.color.value_or(tick_col),
                  anchor_name(t.halign),
                  t.valign);
    c.w.end_group();

    emit_legend(c, axes, figure.legend());
    c.w.end_group();
}

// Colorbar of an axes (AxesBase::show_colorbar): the same strip the renderer
// draws right of the plot area (render_annotations.cpp build_colorbar), from
// the shared colorbar_layout geometry.  The gradient is a 1-pixel-wide raster
// (bottom = vmin), so banded and continuous colormaps cost the same.
void emit_colorbar(SceneContext& c, const AxesBase& axes)
{
    const auto colorbar = colorbar_layout::layout(axes);
    if (!colorbar)
        return;
    const Rect&     bar = colorbar->bar;
    const SvgStyle& st  = c.style;
    const float     ts  = axes.text_scale();

    c.w.begin_group(named_group(2, "colorbar"));

    constexpr uint32_t   ROWS = 256;
    std::vector<uint8_t> rgba(static_cast<size_t>(ROWS) * 4);
    for (uint32_t row = 0; row < ROWS; ++row)
    {
        // Row 0 is the top of the bar (vmax).
        const float t       = 1.0f - (static_cast<float>(row) + 0.5f) / static_cast<float>(ROWS);
        const Color cc      = colorbar_layout::sample_source(colorbar->source, t);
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

    const double x = bar.x + bar.w;
    for (const auto& tick : colorbar->ticks)
    {
        const double y = tick.y;
        c.w.line(4,
                 x,
                 y,
                 x + colorbar_layout::TICK_LENGTH * ts,
                 y,
                 stroke_style(st.axis_line, 1.0f, st.axis_line.a));
        emit_text(c.w,
                  tick.label,
                  x + (colorbar_layout::TICK_LENGTH + colorbar_layout::LABEL_GAP) * ts,
                  y,
                  TICK_FONT_PX * ts,
                  st.tick_label,
                  "start",
                  VAlign::Middle);
    }
    float cx = 0.0f;
    float cy = 0.0f;
    colorbar_layout::label_center(bar, cx, cy, ts);
    if (!colorbar->shared_label.empty())
        emit_text(c.w,
                  colorbar->shared_label,
                  bar.x,
                  bar.y - colorbar_layout::LABEL_GAP * ts,
                  TICK_FONT_PX * ts,
                  st.tick_label,
                  "start",
                  VAlign::Bottom);
    emit_text(c.w,
              axes.colorbar_label(),
              cx,
              cy,
              LABEL_FONT_PX * ts,
              st.text_primary,
              "middle",
              VAlign::Middle,
              TextExtra{false, true, cx, cy});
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
    s.warning        = hexc(0xD7A439);
    s.alarm          = hexc(0xFF8A8A);
    s.marked_range   = hexc(0x9FD3E6);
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
    if (!host.only && !figure.suptitle().empty() && figure.suptitle_rect().w > 0.0f)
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
        if (!axes_ptr || (host.only && host.only != axes_ptr.get()))
            continue;
        emit_axes_2d(c, *axes_ptr, figure.legend());
        emit_colorbar(c, *axes_ptr);
    }
    for (const auto& base : figure.all_axes())
    {
        if (host.only && host.only != base.get())
            continue;
        if (auto* a3 = dynamic_cast<const Axes3D*>(base.get()))
        {
            emit_axes_3d(c, *a3, figure);
            emit_colorbar(c, *a3);
        }
    }
}

std::vector<MarkerPart> vector_marker_parts(MarkerStyle style, float size, float edge_mix)
{
    return marker_parts(style, size, edge_mix);
}

std::vector<float> vector_dash_array(LineStyle style, float width)
{
    return dash_array(style, width);
}

std::vector<float> vector_dash_array(const DashPattern& pattern, float width)
{
    return dash_array(pattern, width);
}

Color vector_series_color(const Series& series, const SvgStyle& style)
{
    return theme_series_color(series, style);
}

float vector_scatter_edge(MarkerStyle marker, bool has_colormap, const SvgStyle& style)
{
    return scatter_marker(marker, has_colormap, style).edge_mix;
}

float svg_plot_label_width(const std::string& text, LabelFont font)
{
    return label_width(text, font);
}

float svg_plot_label_font_px(LabelFont font)
{
    return inter_em_px(label_font_px(font));
}

}   // namespace spectra
