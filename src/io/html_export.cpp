// html_export.cpp: a figure as one HTML file with its data and a viewer.
//
// The page holds the figure as JSON (axes, ticks settings, texts, colours, and the
// primitives of every series) and the numbers as base64 columns.  The viewer,
// html_viewer.js, lays the plots out, makes the ticks and draws.  No text of the
// figure reaches the page as markup: all of it is inside the JSON, where <, > and &
// are written as escapes, and the viewer only draws it or sets it as textContent.

#include "io/html_export.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/axis_scale.hpp"
#include "core/axis_text_style.hpp"
#include "core/axis_ticks.hpp"
#include "core/colorbar_layout.hpp"
#include "core/data_origin.hpp"
#include "core/image_colormap.hpp"
#include "core/legend_layout.hpp"
#include "core/mathtext.hpp"
#include "core/series_columns.hpp"
#include "core/state_strips.hpp"
#include "core/stored_samples.hpp"
#include "core/text_metrics.hpp"
#include "core/time_zone.hpp"
#include "core/utf8.hpp"
#include "draw/legend.hpp"
#include "draw/limit_draws.hpp"
#include "draw/marked_ranges.hpp"
#include "draw/scatter_marker.hpp"
#include "draw/series_module.hpp"
#include "draw/state_bands.hpp"
#include "html_viewer_embedded.hpp"
#include "io/font_subset.hpp"
#include "io/vector_scene.hpp"
#include "io/write_file.hpp"

namespace spectra
{

namespace
{

// ─── JSON ───────────────────────────────────────────────────────────────────

// Appends JSON that can stand inside a <script> element: no <, > or & in it.
class Json
{
   public:
    Json& open(char bracket)
    {
        comma();
        out_ += bracket;
        first_ = true;
        return *this;
    }
    Json& close(char bracket)
    {
        out_ += bracket;
        first_ = false;
        return *this;
    }
    Json& key(std::string_view name)
    {
        comma();
        out_ += '"';
        out_ += name;
        out_ += "\":";
        first_ = true;   // no comma before the value
        return *this;
    }
    Json& value(std::string_view text)
    {
        comma();
        out_ += '"';
        escape(text);
        out_ += '"';
        return *this;
    }
    Json& value(const std::string& text) { return value(std::string_view(text)); }
    Json& value(const char* text) { return value(std::string_view(text)); }
    // null when it is not finite.
    Json& value(double v)
    {
        comma();
        out_ += std::isfinite(v) ? std::format("{}", v) : std::string("null");
        return *this;
    }
    Json& value(float v)
    {
        comma();
        out_ += std::isfinite(v) ? std::format("{}", v) : std::string("null");
        return *this;
    }
    // Any size of integer: std::size_t is another type on each platform.
    template <std::integral T>
        requires(!std::same_as<T, bool> && !std::same_as<T, char>)
    Json& value(T v)
    {
        comma();
        out_ += std::to_string(v);
        return *this;
    }
    Json& value(bool v)
    {
        comma();
        out_ += v ? '1' : '0';
        return *this;
    }
    // Base64 needs no escapes.
    Json& raw_string(const std::string& text)
    {
        comma();
        out_ += '"';
        out_ += text;
        out_ += '"';
        return *this;
    }
    template <typename T>
    Json& field(std::string_view name, const T& v)
    {
        key(name);
        return value(v);
    }
    // Only when it is set: the viewer takes a missing one as 0.
    Json& flag(std::string_view name, bool on) { return on ? field(name, true) : *this; }

    const std::string& text() const { return out_; }

   private:
    void comma()
    {
        if (!first_)
            out_ += ',';
        first_ = false;
    }

    void escape(std::string_view text)
    {
        for (const uint32_t cp : utf8_codepoints(text))
        {
            // Malformed bytes and halves of surrogate pairs have no UTF-8.
            const uint32_t c = cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000) ? 0xFFFD : cp;
            if (c == '"' || c == '\\')
            {
                out_ += '\\';
                out_ += static_cast<char>(c);
            }
            else if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == '&' || c == '\''
                     || c == 0x2028 || c == 0x2029)
                out_ += std::format("\\u{:04x}", c);
            else
                append_utf8(out_, c);
        }
    }

    static void append_utf8(std::string& out, uint32_t c)
    {
        if (c < 0x80)
        {
            out += static_cast<char>(c);
            return;
        }
        if (c < 0x800)
            out += static_cast<char>(0xC0 | (c >> 6));
        else
        {
            if (c < 0x10000)
                out += static_cast<char>(0xE0 | (c >> 12));
            else
            {
                out += static_cast<char>(0xF0 | (c >> 18));
                out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            }
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        }
        out += static_cast<char>(0x80 | (c & 0x3F));
    }

    std::string out_;
    bool        first_ = true;
};

std::string css_color(const Color& c)
{
    const auto level = [](float v)
    { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    if (c.a >= 1.0f)
        return std::format("#{:02x}{:02x}{:02x}", level(c.r), level(c.g), level(c.b));
    return std::format("rgba({},{},{},{:.3f})",
                       level(c.r),
                       level(c.g),
                       level(c.b),
                       std::clamp(c.a, 0.0f, 1.0f));
}

// A SHA-256 as CMake writes it (hex), as a Content-Security-Policy wants it.
std::string csp_hash(std::string_view hex)
{
    const auto           digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        bytes.push_back(static_cast<uint8_t>(digit(hex[i]) * 16 + digit(hex[i + 1])));
    return base64_encode(bytes);
}

// ─── The page ───────────────────────────────────────────────────────────────

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
// The renderer's lines are one pixel wider than asked for (io/vector_scene.cpp).
constexpr float LINE_EXTRA_PX = 1.0f;

bool is_gap(double x, double y)
{
    return !std::isfinite(x) || !std::isfinite(y);
}

// Collects the geometry of a plugin series, in data coordinates.
class CustomShapes final : public CustomVectorSink
{
   public:
    struct Shape
    {
        std::vector<float> x, y;
        Color              color;
        float              width = 0.0f;   // of a line; 0: a filled polygon
    };
    std::vector<Shape> shapes;

    void fill_polygon(const float* xy, size_t n, const float* rgba) override
    {
        if (n >= 3 && rgba[3] > 0.0f)
            add(xy, n, rgba, 0.0f);
    }
    void stroke_polyline(const float* xy, size_t n, const float* rgba, float width_px) override
    {
        if (n >= 2 && rgba[3] > 0.0f && width_px > 0.0f)
            add(xy, n, rgba, width_px);
    }

   private:
    // Shapes of one look that follow each other are one, with a gap between them.
    void add(const float* xy, size_t n, const float* rgba, float width)
    {
        const Color c{rgba[0], rgba[1], rgba[2], rgba[3]};
        Shape*      s = shapes.empty() ? nullptr : &shapes.back();
        if (!s || s->width != width || s->color.r != c.r || s->color.g != c.g || s->color.b != c.b
            || s->color.a != c.a)
        {
            s        = &shapes.emplace_back();
            s->color = c;
            s->width = width;
        }
        else
        {
            s->x.push_back(static_cast<float>(NaN));
            s->y.push_back(static_cast<float>(NaN));
        }
        for (size_t i = 0; i < n; ++i)
        {
            s->x.push_back(xy[2 * i]);
            s->y.push_back(xy[2 * i + 1]);
        }
    }
};

// Bands of a strip of states, some of them in one.
struct PageRun
{
    double      begin = 0.0;
    double      end   = 0.0;
    int         state = StateSeries::NO_STATE;   // that held longest
    std::size_t count = 0;
};

// At most about @p limit bands: the longest ones, and the longest gaps between them,
// stay as they are.  Those between them are put together, a few that follow each other
// in one.
std::vector<PageRun> page_runs(std::span<const StateRun> runs, std::size_t limit)
{
    std::vector<PageRun> out;
    if (runs.size() <= limit)
    {
        for (const StateRun& r : runs)
            out.push_back({r.begin, r.end, r.state, 1});
        return out;
    }
    std::vector<StateRun> all;   // with the gaps
    for (const StateRun& r : runs)
    {
        if (!all.empty() && r.begin > all.back().end)
            all.push_back({all.back().end, r.begin, StateSeries::NO_STATE});
        all.push_back(r);
    }
    const std::size_t   part = std::max<std::size_t>(1, limit / 3);
    std::vector<double> lengths;
    for (const StateRun& r : all)
        lengths.push_back(r.end - r.begin);
    std::ranges::nth_element(lengths,
                             lengths.begin() + static_cast<std::ptrdiff_t>(part),
                             std::ranges::greater{});
    const double      longest = lengths[part];   // of those that are put together
    const std::size_t most    = (all.size() + part - 1) / part;

    PageRun     now;
    std::size_t taken = 0;   // in `now`, with the gaps
    double      held  = 0.0;
    const auto  flush = [&]
    {
        if (now.count > 0)
            out.push_back(now);
        now   = {};
        taken = 0;
    };
    for (const StateRun& r : all)
    {
        const double length = r.end - r.begin;
        if (length > longest || taken == most)
            flush();
        if (r.state != StateSeries::NO_STATE)
        {
            if (now.count++ == 0)
                now.begin = r.begin;
            if (now.count == 1 || length > held)
            {
                now.state = r.state;
                held      = length;
            }
            now.end = r.end;
        }
        ++taken;
        if (length > longest)
            flush();
    }
    flush();
    return out;
}

// What the values of a curve say about whole-number ticks (core/whole_values.hpp).
struct WholeValuesOf
{
    bool counts = true;    // on the axis at all
    bool all    = false;   // they are all whole numbers
    bool any    = false;   // it has a value
};

WholeValuesOf whole_values_of(const Series& s)
{
    WholeValuesOf out;
    if (s.excluded_from_autoscale() || s.is_reference_line()
        || dynamic_cast<const StateSeries*>(&s))
    {
        out.counts = false;
        return out;
    }
    const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s);
    const auto  whole   = [](double v) { return v == std::nearbyint(v); };
    if ((!chunked && !dynamic_cast<const LineSeries*>(&s)
         && !dynamic_cast<const ScatterSeries*>(&s))
        || !whole(s.y_offset()))
        return out;
    const data::SampleView y = chunked ? detail::StoredSamples::y(*chunked) : detail::stored_y(s);
    out.all                  = true;
    y.for_each_run(0,
                   y.size(),
                   [&](auto run, std::size_t)
                   {
                       for (const auto stored : run)
                       {
                           const auto v = static_cast<double>(stored);
                           if (!out.all || !std::isfinite(v))
                               continue;
                           out.any = true;
                           out.all = whole(v);
                       }
                   });
    return out;
}

// The one value that all finite samples have, or NaN.
double constant_value(std::span<const float> v)
{
    double value = std::numeric_limits<double>::quiet_NaN();
    for (const float f : v)
    {
        if (!std::isfinite(f) || f == value)
            continue;
        if (!std::isnan(value))
            return std::numeric_limits<double>::quiet_NaN();
        value = f;
    }
    return value;
}

class PageWriter
{
   public:
    PageWriter(const Figure&        figure,
               const SvgStyle&      style,
               const SvgExportHost& host,
               const HtmlExtras&    extras)
        : figure_(figure), style_(style), host_(host), extras_(extras)
    {
        // What the viewer itself writes: readouts, ticks, months, exponents.
        for (uint32_t c = 0x20; c < 0x7F; ++c)
            used_.insert(c);
        for (const uint32_t c : utf8_codepoints("…−–×⁰¹²³⁴⁵⁶⁷⁸⁹⁻·"))
            used_.insert(c);
    }

    std::string page();

   private:
    // A text: a string, or its runs [text, size, raise, kind] when it has math.
    void text(std::string_view name, std::string_view s, bool bold = false)
    {
        j_.key(name);
        text(s, bold);
    }
    void text(std::string_view s, bool bold = false)
    {
        if (!mathtext::has_markup(s))
        {
            use(s, bold);
            j_.value(s);
            return;
        }
        const std::vector<mathtext::Run> runs = mathtext::parse(s);
        j_.open('[');
        for (const mathtext::Run& r : runs)
        {
            use(r.text, bold);
            j_.open('[').value(r.text).value(r.scale).value(r.shift);
            j_.value(static_cast<int>(r.kind)).close(']');
        }
        j_.close(']');
    }
    void use(std::string_view s, bool bold = false)
    {
        for (const uint32_t c : utf8_codepoints(s))
            (bold ? used_bold_ : used_).insert(c);
        if (bold && !s.empty())
            used_bold_.insert(0x2026);   // where the viewer cuts a title off
    }
    void font(std::string_view name, const std::set<uint32_t>& used, bool bold)
    {
        const std::vector<uint32_t> codepoints(used.begin(), used.end());
        if (const std::vector<uint8_t> f = inter_font_subset(codepoints, bold);
            !codepoints.empty() && !f.empty())
            j_.field(name, blob(f));
    }

    void color(std::string_view name, const Color& c) { j_.field(name, css_color(c)); }

    // ── Columns of numbers ──

    std::size_t blob(std::span<const uint8_t> bytes)
    {
        std::string text  = base64_encode(bytes);
        const auto  hash  = std::hash<std::string>{}(text);
        const auto  range = blob_of_.equal_range(hash);
        for (auto it = range.first; it != range.second; ++it)
            if (blobs_[it->second] == text)
                return it->second;
        blobs_.push_back(std::move(text));
        blob_of_.emplace(hash, blobs_.size() - 1);
        return blobs_.size() - 1;
    }

    template <typename T>
    std::size_t blob_of(std::span<const T> values)
    {
        return blob({reinterpret_cast<const uint8_t*>(values.data()), values.size_bytes()});
    }

    // Values as [blob, type, origin]: 4 for floats that count from the origin, 8
    // for doubles, 1 for bytes.
    void column(std::string_view name, std::span<const float> v, double origin = 0.0)
    {
        j_.key(name).open('[').value(blob_of(v)).value(4).value(origin).close(']');
    }
    void column(std::string_view name, const std::vector<double>& v)
    {
        double origin = 0.0;
        if (!fits_floats(v, origin))
        {
            origin = detail::choose_data_origin(v);
            if (!fits_floats(v, origin))
            {
                j_.key(name).open('[').value(blob_of(std::span<const double>(v)));
                j_.value(8).value(0).close(']');
                return;
            }
        }
        std::vector<float> f(v.size());
        for (size_t i = 0; i < v.size(); ++i)
            f[i] = static_cast<float>(v[i] - origin);
        column(name, f, origin);
    }
    static bool fits_floats(const std::vector<double>& v, double origin)
    {
        return std::ranges::all_of(
            v,
            [origin](double d) {
                return !std::isfinite(d)
                       || static_cast<double>(static_cast<float>(d - origin)) + origin == d;
            });
    }

    // Points of a series, and which of them the page has.
    struct Points
    {
        data::SampleView    x, y;
        double              x0 = 0.0, y0 = 0.0;   // what x and y count from
        bool                reduced = false;
        std::vector<size_t> kept{};

        size_t size() const { return std::min(x.size(), y.size()); }
    };
    void point_columns(const char* xn, const char* yn, const Points& p)
    {
        const auto one = [&](const char* name, const data::SampleView& v, double origin)
        {
            if (v.contiguous() && !p.reduced)
            {
                column(name, v.floats().first(p.size()), origin);
                return;
            }
            const size_t n = p.reduced ? p.kept.size() : p.size();
            if (!v.has_doubles())
            {
                std::vector<float> f(n);
                for (size_t i = 0; i < n; ++i)
                    f[i] = static_cast<float>(v[p.reduced ? p.kept[i] : i]);
                column(name, f, origin);
                return;
            }
            std::vector<double> d(n);
            for (size_t i = 0; i < n; ++i)
                d[i] = v[p.reduced ? p.kept[i] : i] + origin;
            column(name, d);
        };
        one(xn, p.x, p.x0);
        one(yn, p.y, p.y0);
    }

    Points reduced_points(data::SampleView x, data::SampleView y, double x0, double y0) const
    {
        Points       p{x, y, x0, y0};
        const size_t n = p.size();
        if (n <= HTML_MAX_POINTS)
            return p;
        std::vector<double> xs(n);
        std::vector<double> ys(n);
        for (size_t i = 0; i < n; ++i)
        {
            xs[i] = x[i];
            ys[i] = y[i];
        }
        p.kept    = html_kept_points(xs, ys, HTML_MAX_POINTS);
        p.reduced = true;
        return p;
    }

    // ── Parts of the figure ──

    void theme();
    void axes(const Axes& a, size_t index);
    void side(const Axes& a, bool right);
    void axis(const Axes& a, bool x_axis);
    void series(const Axes& a, const Series& s);
    void module_series(const SeriesModule& module, const Series& s, const Color& color);
    void band(const BandSeries& s, const Color& color);
    void strip(const StateSeries& s);
    void fitting(const Axes& a, const Series& s);
    void ranges(const Axes& a);
    void zone();
    void image(const ImageSeries& img, float alpha);
    void custom(const CustomSeries& s, const Color& color);
    void shape_parts(const ShapeSeries& s, const Color& color);
    void hover(const Series& s, const Points& points, std::span<const float> values);
    void categories(const Series& s);
    void marker(MarkerStyle style, float size, float edge_mix, const std::optional<Color>& inside);
    void lut(const Colormap& cm, float lo, float hi, std::span<const float> levels = {});
    void line_look(float width, LineStyle style);
    void fill_part(std::span<const float> verts,
                   const Color&           color,
                   double                 x0,
                   double                 y0,
                   const BarSeries*       bars);
    void round_corners(const BarSeries& bars);
    void legend(const AxesBase& a);
    void colorbar(const AxesBase& a);
    void annotations(const Axes& a);
    void notes(size_t index);
    void picture(const AxesBase& a);
    static double       strip_room(const Axes& a);
    std::vector<size_t> x_groups() const;
    std::vector<size_t> y_groups() const;

    // The name of a series in a sentence.
    std::string called(const Series& s) const
    {
        const std::string name = mathtext::to_plain_text(s.label());
        return name.empty() ? std::string("A series without a name") : "\"" + name + "\"";
    }

    const Figure&                               figure_;
    const SvgStyle&                             style_;
    const SvgExportHost&                        host_;
    const HtmlExtras&                           extras_;
    Json                                        j_;
    std::vector<std::string>                    blobs_;
    std::unordered_multimap<size_t, size_t>     blob_of_;
    std::set<uint32_t>                          used_;
    std::set<uint32_t>                          used_bold_;
    std::vector<std::string>                    remarks_;   // shown under the figure
    std::map<const Series*, std::array<int, 2>> place_;     // side and index of a written series
};

void PageWriter::theme()
{
    j_.key("theme").open('{');
    color("bg", style_.background);
    color("grid", style_.grid_major);
    color("minor", style_.grid_minor);
    color("axis", style_.axis_line);
    color("tick", style_.tick_label);
    color("text", style_.text_primary);
    color("text2", style_.text_secondary);
    color("box", style_.legend_bg);
    color("edge", style_.legend_border);
    j_.close('}');
}

// ─── Series ─────────────────────────────────────────────────────────────────

void PageWriter::marker(MarkerStyle                 style,
                        float                       size,
                        float                       edge_mix,
                        const std::optional<Color>& inside)
{
    if (!(size > 0.0f) || !std::isfinite(size))
        size = 6.0f;
    j_.key("mk").open('{').field("s", size);
    if (inside && is_outlined(style))
        color("in", *inside);
    // Those that hide what is under them.
    j_.flag("solid",
            style == MarkerStyle::None || style == MarkerStyle::Point
                || (style >= MarkerStyle::FilledCircle && style <= MarkerStyle::FilledTriangleUp));
    j_.key("p").open('[');
    for (const MarkerPart& p : vector_marker_parts(style, size, edge_mix))
    {
        j_.open('{');
        if (!p.filled)
            j_.field("w", p.stroke_width);
        if (p.rim)
            color("c",
                  p.rim_white ? Color{1.0f, 1.0f, 1.0f, p.rim_opacity}
                              : Color{0.0f, 0.0f, 0.0f, p.rim_opacity});
        else if (p.color)
            color("c", *p.color);
        switch (p.kind)
        {
            case MarkerPart::Kind::Circle:
                j_.field("r", p.radius);
                break;
            case MarkerPart::Kind::Polygon:
                j_.key("g").open('[');
                for (const VectorPoint& q : p.points)
                    j_.value(static_cast<float>(q.x)).value(static_cast<float>(q.y));
                j_.close(']');
                break;
            case MarkerPart::Kind::Path:
                j_.field("d", p.d);
                break;
        }
        j_.close('}');
    }
    j_.close(']').close('}');
}

void PageWriter::lut(const Colormap& cm, float lo, float hi, std::span<const float> levels)
{
    const std::vector<uint8_t> table = image_colormap::build_lut(cm, levels);
    j_.key("lut").open('{').field("b", blob(table)).field("lo", lo).field("hi", hi);
    j_.flag("bands", !levels.empty()).close('}');
}

void PageWriter::line_look(float width, LineStyle style)
{
    j_.field("w", width + LINE_EXTRA_PX);
    const std::vector<float> dash = vector_dash_array(style, width);
    if (dash.empty())
        return;
    j_.key("dash").open('[');
    for (const float d : dash)
        j_.value(d);
    j_.close(']');
}

// The corners of `bars` that the page rounds.
void PageWriter::round_corners(const BarSeries& bars)
{
    if (!(bars.corner_radius() > 0.0f))
        return;
    std::string which;
    for (size_t i = 0; i < std::min(bars.bar_positions().size(), bars.bar_heights().size()); ++i)
        which += static_cast<char>('0' + static_cast<int>(bars.rounded(i)));
    j_.key("round").open('{').field("r", bars.corner_radius()).field("at", which);
    j_.flag("up", bars.orientation() == BarOrientation::Vertical).close('}');
}

// Triangles of x, y, alpha vertices.
void PageWriter::fill_part(std::span<const float> verts,
                           const Color&           color,
                           double                 x0,
                           double                 y0,
                           const BarSeries*       bars)
{
    const size_t       n = verts.size() / 9 * 3;
    std::vector<float> x(n);
    std::vector<float> y(n);
    std::vector<float> a(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = verts[3 * i];
        y[i] = verts[3 * i + 1];
        a[i] = verts[3 * i + 2];
    }
    Color      c    = color;
    const bool even = std::ranges::all_of(a, [&](float v) { return v == a.front(); });
    if (even && n > 0)
        c.a *= a.front();
    j_.open('{').field("k", "fill");
    this->color("c", c);
    column("x", x, x0);
    column("y", y, y0);
    if (!even)
        column("a", a);
    if (bars)
        round_corners(*bars);
    j_.close('}');
}

void PageWriter::categories(const Series& s)
{
    // As the ticks of Axes: whole positions of bars, boxes and violins get a tick
    // each, and names stand at theirs.
    struct Side
    {
        bool                                        any = false;
        std::vector<double>                         at{};
        std::vector<std::pair<double, std::string>> names{};
    };
    std::array<Side, 2> sides;
    if (const auto* box = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        sides[0].any = true;
        for (const float p : box->positions())
            sides[0].at.push_back(p + s.x_offset());
    }
    else if (const auto* violin = dynamic_cast<const ViolinSeries*>(&s))
    {
        sides[0].any = true;
        for (const auto& v : violin->violins())
            sides[0].at.push_back(v.x_position + s.x_offset());
    }
    else if (const auto* bar = dynamic_cast<const BarSeries*>(&s))
    {
        const bool   upright = bar->orientation() == BarOrientation::Vertical;
        Side&        side    = sides[upright ? 0 : 1];
        const double offset  = upright ? s.x_offset() : s.y_offset();
        side.any             = true;
        for (size_t i = 0; i < bar->bar_positions().size(); ++i)
        {
            side.at.push_back(bar->bar_positions()[i] + offset);
            if (i < bar->categories().size())
                side.names.emplace_back(side.at.back(), bar->categories()[i]);
        }
    }
    else if (const auto* img = dynamic_cast<const ImageSeries*>(&s))
    {
        double cx = 0.0;
        double cy = 0.0;
        for (size_t i = 0; i < img->x_categories().size() && i < img->cols(); ++i)
        {
            img->cell_center(i, 0, cx, cy);
            sides[0].names.emplace_back(cx, img->x_categories()[i]);
        }
        for (size_t i = 0; i < img->y_categories().size() && i < img->rows(); ++i)
        {
            img->cell_center(0, i, cx, cy);
            sides[1].names.emplace_back(cy, img->y_categories()[i]);
        }
    }
    for (size_t i = 0; i < 2; ++i)
    {
        const Side& side = sides[i];
        if (!side.any && side.names.empty())
            continue;
        j_.key(i == 0 ? "catx" : "caty").open('{');
        if (side.any)
        {
            j_.key("at").open('[');
            for (const double v : side.at)
                j_.value(v);
            j_.close(']');
        }
        if (!side.names.empty())
        {
            j_.key("names").open('[');
            for (const auto& [at, name] : side.names)
            {
                j_.open('[').value(at);
                text(name);
                j_.close(']');
            }
            j_.close(']');
        }
        j_.close('}');
    }
}

void PageWriter::band(const BandSeries& s, const Color& c)
{
    // The values themselves, not the triangles between them.
    const size_t n = s.sample_count();
    if (n == 0)
        return;
    std::vector<size_t> kept;
    if (n > HTML_MAX_POINTS)
    {
        const std::vector<double> x(s.x_values().begin(), s.x_values().end());
        const std::vector<double> lo(s.lower_values().begin(), s.lower_values().end());
        const std::vector<double> hi(s.upper_values().begin(), s.upper_values().end());
        kept                    = html_kept_points(x, lo, HTML_MAX_POINTS / 2);
        std::vector<size_t> top = html_kept_points(x, hi, HTML_MAX_POINTS / 2);
        std::vector<size_t> both;
        std::ranges::set_union(kept, top, std::back_inserter(both));
        kept = std::move(both);
        remarks_.push_back(std::format("{} has {} samples. This file has {} of them: the lowest "
                                       "and the highest of every stretch.",
                                       called(s),
                                       n,
                                       kept.size()));
    }
    const auto pick = [&](std::span<const float> v)
    {
        std::vector<float> out;
        if (kept.empty())
            out.assign(v.begin(), v.end());
        else
            for (const size_t i : kept)
                out.push_back(v[i]);
        return out;
    };
    Color fill = c;
    fill.a *= s.fill_opacity();
    j_.open('{').field("k", "band");
    color("c", fill);
    column("x", pick(s.x_values()), s.x_offset());
    column("lo", pick(s.lower_values()), s.y_offset());
    column("hi", pick(s.upper_values()), s.y_offset());
    if (s.show_edges() && s.edge_width() > 0.0f && n > 1)
    {
        color("ec", c);
        j_.field("ew", s.edge_width() + LINE_EXTRA_PX);
    }
    j_.close('}');
}

void PageWriter::strip(const StateSeries& s)
{
    const std::vector<PageRun> runs   = page_runs(s.runs(), HTML_MAX_POINTS);
    const bool                 joined = runs.size() < s.runs().size();
    std::vector<double>        begin, end, state, count;
    for (const PageRun& r : runs)
    {
        begin.push_back(r.begin + s.x_offset());
        end.push_back(r.end + s.x_offset());
        state.push_back(r.state);
        count.push_back(static_cast<double>(r.count));
    }
    j_.key("strip").open('{');
    text("row", s.label());
    j_.field("op", std::clamp(s.color().a * s.opacity(), 0.0f, 1.0f));
    column("x", begin);
    column("e", end);
    if (s.state_names().size() <= 256)
    {
        const std::vector<uint8_t> bytes(state.begin(), state.end());
        j_.key("s").open('[').value(blob(bytes)).value(1).value(0).close(']');
    }
    else
        column("s", state);
    if (joined)
    {
        column("n", count);
        remarks_.push_back(
            std::format("{} has {} bands. This file has {} of them: where they are "
                        "shortest, one stands for several and has the colour of the state that "
                        "held longest.",
                        called(s),
                        s.runs().size(),
                        runs.size()));
    }
    // Name, colours of the band, of the name on it and of the state.
    j_.key("states").open('[');
    for (size_t i = 0; i < s.state_names().size(); ++i)
    {
        const Color fill = state_fill(s.state_color(i), style_.background);
        j_.open('[');
        text(s.state_names()[i]);
        j_.value(css_color(fill)).value(css_color(state_ink(fill, style_.text_primary)));
        j_.value(css_color(s.state_color(i))).close(']');
    }
    j_.close(']').close('}');
}

// What the y axis @p a has to know of a series for its ticks and, when it stays fitted,
// for its range.
void PageWriter::fitting(const Axes& a, const Series& s)
{
    if (a.yscale() == ScaleType::Linear && !a.yaxis_datetime())
    {
        const WholeValuesOf whole  = whole_values_of(s);
        const auto*         line   = dynamic_cast<const LineSeries*>(&s);
        const bool          joined = ((line && line->draw_style() == DrawStyle::Default)
                             || dynamic_cast<const ChunkedLineSeries*>(&s))
                            && s.line_style() != LineStyle::None;
        if (whole.all)
            j_.field("whole", joined ? 1 : 2);   // between the points of a line are others
        j_.flag("noWhole", !whole.counts).flag("noValue", !whole.any);
    }
    j_.flag("noFit", s.excluded_from_autoscale());
    if (!a.keep_y_fitted())
        return;

    // The room beside the data ends at these values, as in Axes: a bar stands on the axis.
    std::vector<double> stick;
    const auto          add = [&stick](double v)
    {
        if (std::isfinite(v))
            stick.push_back(v);
    };
    const auto grid = [this](double x0, double x1)
    { j_.key("grid").open('[').value(std::min(x0, x1)).value(std::max(x0, x1)).close(']'); };
    const double yo = s.y_offset();
    if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
    {
        if (bars->orientation() == BarOrientation::Vertical)
            add(bars->value_origin() + yo);
    }
    else if (dynamic_cast<const HistogramSeries*>(&s))
        add(yo);
    else if (const auto* stems = dynamic_cast<const StemSeries*>(&s))
        add(stems->baseline() + yo);
    else if (const auto* between = dynamic_cast<const BandSeries*>(&s))
    {
        add(constant_value(between->lower_values()) + yo);
        add(constant_value(between->upper_values()) + yo);
    }
    else if (const auto* img = dynamic_cast<const ImageSeries*>(&s); img && !img->empty())
    {
        grid(img->x0(), img->x1());
        add(img->y0());
        add(img->y1());
        // Its first edge above 0, where a log axis starts.
        const size_t cells = std::max<size_t>(img->rows() - (img->node_aligned() ? 1 : 0), 1);
        const double lo    = std::min(img->y0(), img->y1());
        const double step  = std::abs(img->y1() - img->y0()) / static_cast<double>(cells);
        if (lo <= 0.0 && step > 0.0)
            add(std::min(lo + (std::floor(-lo / step) + 1.0) * step,
                         std::max(img->y0(), img->y1())));
    }
    else if (const auto* contour = dynamic_cast<const ContourSeries*>(&s);
             contour && !contour->x_coords().empty() && !contour->y_coords().empty())
    {
        const auto [x0, x1] = std::ranges::minmax(contour->x_coords());
        const auto [y0, y1] = std::ranges::minmax(contour->y_coords());
        grid(x0 + s.x_offset() + contour->x_origin(), x1 + s.x_offset() + contour->x_origin());
        add(y0 + yo + contour->y_origin());
        add(y1 + yo + contour->y_origin());
    }
    if (stick.empty())
        return;
    j_.key("stick").open('[');
    for (const double v : stick)
        j_.value(v);
    j_.close(']');
}

void PageWriter::image(const ImageSeries& img, float alpha)
{
    const size_t cols = img.cols();
    const size_t rows = img.rows();
    const auto   data = img.data();
    // Cells averaged in blocks of step x step when there are too many.
    size_t step = 1;
    while ((cols + step - 1) / step * ((rows + step - 1) / step) > HTML_MAX_CELLS)
        ++step;
    const bool   nodes = img.node_aligned();
    const size_t w     = (cols + step - 1) / step;
    const size_t h     = (rows + step - 1) / step;

    j_.open('{').field("k", "image").field("cols", w).field("rows", h);
    // The last block may be only partly on the image.
    const auto stretched = [&](double a, double b, size_t cells, size_t blocks)
    {
        return step == 1
                   ? b
                   : a + (b - a) * static_cast<double>(blocks * step) / static_cast<double>(cells);
    };
    double x0 = img.x0(), x1 = stretched(img.x0(), img.x1(), cols, w);
    double y0 = img.y0(), y1 = img.y1();
    if (img.origin() == ImageOrigin::Upper)
        y0 = stretched(y1, y0, rows, h);   // row 0 is at y1
    else
        y1 = stretched(y0, y1, rows, h);
    j_.field("x0", x0).field("x1", x1).field("y0", y0).field("y1", y1);
    j_.flag("upper", img.origin() == ImageOrigin::Upper);
    j_.flag("nodes", nodes && step == 1);
    j_.flag("smooth", img.interpolation() == ImageInterpolation::Bilinear);
    j_.field("op", alpha);
    if (step > 1)
    {
        j_.field("mean", step);
        remarks_.push_back(std::format("{} has {} x {} cells. In this file each cell is the mean "
                                       "of {} x {} of them.",
                                       called(img),
                                       cols,
                                       rows,
                                       step,
                                       step));
    }
    if (img.is_rgba())
    {
        std::vector<uint8_t> px(w * h * 4);
        for (size_t r = 0; r < h; ++r)
            for (size_t c = 0; c < w; ++c)
            {
                std::array<double, 4> sum{};
                size_t                n = 0;
                for (size_t y = r * step; y < std::min(rows, (r + 1) * step); ++y)
                    for (size_t x = c * step; x < std::min(cols, (c + 1) * step); ++x, ++n)
                    {
                        const float* q = &data[(y * cols + x) * 4];
                        for (size_t ch = 0; ch < 3; ++ch)
                            sum[ch] += static_cast<double>(q[ch]) * q[3];
                        sum[3] += q[3];
                    }
                for (size_t ch = 0; ch < 4; ++ch)
                {
                    const double v           = ch == 3      ? sum[3] / static_cast<double>(n)
                                               : sum[3] > 0 ? sum[ch] / sum[3]
                                                            : 0.0;
                    px[(r * w + c) * 4 + ch] = static_cast<uint8_t>(
                        std::isfinite(v) ? std::lround(std::clamp(v, 0.0, 1.0) * 255.0) : 0);
                }
            }
        j_.key("rgba").open('[').value(blob(px)).value(1).value(0).close(']');
    }
    else
    {
        if (step == 1)
            column("v", data.first(cols * rows));
        else
        {
            std::vector<float> v(w * h);
            for (size_t r = 0; r < h; ++r)
                for (size_t c = 0; c < w; ++c)
                {
                    double sum = 0.0;
                    size_t n   = 0;
                    for (size_t y = r * step; y < std::min(rows, (r + 1) * step); ++y)
                        for (size_t x = c * step; x < std::min(cols, (c + 1) * step); ++x)
                            if (std::isfinite(data[y * cols + x]))
                            {
                                sum += data[y * cols + x];
                                ++n;
                            }
                    v[r * w + c] = static_cast<float>(n > 0 ? sum / static_cast<double>(n) : NaN);
                }
            column("v", v);
        }
        lut(img.cmap(), img.vmin(), img.vmax(), img.levels());
        if (img.show_values() && img.has_colormap() && step == 1)
            j_.field("digits", img.value_decimals());
    }
    j_.close('}');
}

void PageWriter::custom(const CustomSeries& s, const Color& c)
{
    const float  rgba[4] = {c.r, c.g, c.b, c.a};
    CustomShapes sink;
    const char*  why = host_.custom_series
                           ? host_.custom_series(s, rgba, s.plot_style().opacity, sink)
                           : "this export has no plugins";
    if (why)
    {
        remarks_.push_back(
            std::format("{} (made by a plugin, type \"{}\") is not in this file: {}.",
                        called(s),
                        s.type_name(),
                        why));
        SPECTRA_LOG_WARN("html",
                         "HTML export: plugin series of type '{}' not exported: {}",
                         s.type_name(),
                         why);
        return;
    }
    for (const CustomShapes::Shape& shape : sink.shapes)
    {
        j_.open('{').field("k", shape.width > 0.0f ? "line" : "poly");
        color("c", shape.color);
        if (shape.width > 0.0f)
            j_.field("w", shape.width);
        column("x", shape.x, s.x_offset());
        column("y", shape.y, s.y_offset());
        j_.close('}');
    }
}

// Arrows whose heads are sized in pixels, which the viewer has to do again for
// every view.  The rest of the shapes are drawn as they are.
void PageWriter::shape_parts(const ShapeSeries& s, const Color& c)
{
    for (const ShapeDef& def : s.shapes())
    {
        if (def.type != ShapeDef::Type::Arrow || def.arrow_head_custom)
            continue;
        double x1 = def.params[0], y1 = def.params[1], x2 = def.params[2], y2 = def.params[3];
        if (def.rotation != 0.0f)
        {
            const double cx = (x1 + x2) * 0.5, cy = (y1 + y2) * 0.5;
            const double cs = std::cos(def.rotation), sn = std::sin(def.rotation);
            const auto   turn = [&](double& x, double& y)
            {
                const double dx = x - cx, dy = y - cy;
                x = cx + dx * cs - dy * sn;
                y = cy + dx * sn + dy * cs;
            };
            turn(x1, y1);
            turn(x2, y2);
        }
        j_.open('{')
            .field("k", "arrow")
            .field("w", 1.5f + LINE_EXTRA_PX)
            .field("lw", def.line_width);
        color("c", c);
        j_.key("at").open('[');
        for (const double v :
             {x1 + s.x_offset(), y1 + s.y_offset(), x2 + s.x_offset(), y2 + s.y_offset()})
            j_.value(v);
        j_.close(']').close('}');
    }
}

void PageWriter::module_series(const SeriesModule& module, const Series& s, const Color& c)
{
    // Shapes: without the arrows of shape_parts().
    std::unique_ptr<Series> copy;
    if (const auto* shapes = dynamic_cast<const ShapeSeries*>(&s))
    {
        auto rest = std::make_unique<ShapeSeries>(*shapes);
        rest->clear_shapes();
        for (const ShapeDef& def : shapes->shapes())
            if (def.type != ShapeDef::Type::Arrow || def.arrow_head_custom)
                rest->add_shape(def);
        rest->set_arrow_head_scale(1.0f);
        rest->rebuild_geometry();
        copy = std::move(rest);
    }
    else if (const auto* bars = dynamic_cast<const BarSeries*>(&s);
             bars && bars->corner_radius() > 0.0f)
    {
        // Square: the page rounds the corners, whose size on the axes changes with the zoom.
        auto square = std::make_unique<BarSeries>(*bars);
        square->corner_radius(0.0f);
        copy = std::move(square);
    }
    else if (module.rebuilt_copy)
        copy = module.rebuilt_copy(s, {});
    const Series& src = copy ? *copy : s;

    SeriesDraws draws;
    module.build(SeriesView{.series     = src,
                            .color      = c,
                            .background = style_.background,
                            .opacity    = s.opacity()},
                 draws);
    split_at_limits(s, limit_colors(style_.warning, style_.alarm, c, style_.background), draws);

    // All points of a chunked line: its geometry has only those for a view.
    const auto*    chunked = dynamic_cast<const ChunkedLineSeries*>(&src);
    SeriesGeometry g;
    if (!chunked)
        g = module.geometry(src);
    const double x0    = chunked ? s.x_offset() : g.x_origin(s);
    const double y0    = chunked ? s.y_offset() : g.y_origin(s);
    const auto*  line  = dynamic_cast<const LineSeries*>(&src);
    const auto   along = line ? endless_axis(*line) : Endless::No;

    Points                 points;
    std::span<const float> values;
    const bool             samples =
        chunked || dynamic_cast<const ScatterSeries*>(&src) != nullptr || line != nullptr;
    if (samples)
    {
        if (chunked)
            points = reduced_points(detail::StoredSamples::x(*chunked),
                                    detail::StoredSamples::y(*chunked),
                                    x0,
                                    y0);
        else if (along != Endless::No)
            points = {x_samples(*line), y_samples(*line), x0, y0};
        else
            points = reduced_points(g.x, g.y, x0, y0);
        values = g.values;
        if (points.reduced)
            remarks_.push_back(std::format("{} has {} samples. This file has {} of them: the "
                                           "lowest and the highest of every stretch.",
                                           called(s),
                                           points.size(),
                                           points.kept.size()));
    }
    std::vector<float> kept_values;
    if (points.reduced && !values.empty())
    {
        for (const size_t i : points.kept)
            kept_values.push_back(i < values.size() ? values[i] : 0.0f);
        values = kept_values;
    }

    j_.key("parts").open('[');
    for (const SeriesPrimitive& p : draws.items())
    {
        if (p.kind == SeriesPrimitive::Kind::Image)
        {
            image(*p.image, p.color.a);
            continue;
        }
        if (p.kind == SeriesPrimitive::Kind::Fill)
        {
            fill_part(g.fill.subspan(size_t{p.first} * 3, size_t{p.count} * 3),
                      p.color,
                      x0,
                      y0,
                      dynamic_cast<const BarSeries*>(&s));
            continue;
        }
        const bool polyline = p.kind == SeriesPrimitive::Kind::Polyline;
        j_.open('{').field("k", polyline ? "line" : "marks");
        color("c", p.color);
        if (polyline)
            line_look(p.size, p.line);
        else
            marker(p.marker,
                   p.size,
                   vector_scatter_edge(p.marker, p.colormap != nullptr, style_),
                   p.marker_fill);
        if (p.band)
        {
            // Only where the values are in it.
            j_.key("within").open('[').value(p.band->lo).value(p.band->hi).close(']');
        }
        j_.flag("fade", p.density);
        if (p.steps != DrawStyle::Default)
            j_.field("steps", static_cast<int>(p.steps));
        if (samples)
        {
            if (along != Endless::No)
                j_.field("endless", along == Endless::AlongX ? "x" : "y");
            point_columns("x", "y", points);
            if (p.colormap && !p.flat && !values.empty())
            {
                column("v", values);
                lut(*p.colormap, p.value_min, p.value_max);
            }
        }
        else
        {
            const bool outliers = p.points == SeriesPrimitive::Points::Outliers;
            const auto xs       = outliers ? g.outlier_x : g.x.floats();
            const auto ys       = outliers ? g.outlier_y : g.y.floats();
            if (p.stride == 1)
            {
                column("x", xs.subspan(p.first, p.count), x0);
                column("y", ys.subspan(p.first, p.count), y0);
            }
            else
            {
                std::vector<float> px;
                std::vector<float> py;
                for (size_t i = 0; i < p.count; ++i)
                {
                    px.push_back(xs[p.first + i * p.stride]);
                    py.push_back(ys[p.first + i * p.stride]);
                }
                column("x", px, x0);
                column("y", py, y0);
            }
        }
        if (const auto* bars = dynamic_cast<const BarSeries*>(&s); polyline && bars)
            round_corners(*bars);
        // The outline of thin bars fades: it would cover them.
        if (polyline)
        {
            double      width = 0.0;
            const char* axis  = "x";
            float       edge  = 0.0f;
            bool        own   = false;
            if (const auto* bars = dynamic_cast<const BarSeries*>(&src))
            {
                width = bars->drawn_width();
                axis  = bars->orientation() == BarOrientation::Vertical ? "x" : "y";
                edge  = bars->edge_width();
                own   = bars->edge_color().has_value() || !(bars->fill_alpha() > 0.0f);
            }
            else if (const auto* bins = dynamic_cast<const HistogramSeries*>(&src);
                     bins && bins->bin_edges().size() > 1)
            {
                width = bins->bin_edges()[1] - bins->bin_edges()[0];
                edge  = bins->edge_width();
                own   = bins->edge_color().has_value() || !(bins->fill_alpha() > 0.0f);
            }
            if (width > 0.0 && !own)
                j_.key("thin").open('[').value(axis).value(width).value(edge).close(']');
        }
        if (const auto* contour = dynamic_cast<const ContourSeries*>(&src))
        {
            if (contour->uses_colormap())
            {
                for (const auto& r : contour->level_ranges())
                    if (r.first_point == p.first)
                        j_.field("level", r.level);
            }
            else
            {
                // One line for all levels: where the points of each start.
                j_.key("levels").open('[');
                for (const auto& r : contour->level_ranges())
                    j_.open('[').value(r.first_point).value(r.level).close(']');
                j_.close(']');
            }
        }
        j_.close('}');
    }
    if (const auto* shapes = dynamic_cast<const ShapeSeries*>(&s))
        shape_parts(*shapes, c);
    j_.close(']');
    hover(src, points, values);
}

// What the pointer finds besides the points of lines and markers.
void PageWriter::hover(const Series& s, const Points& points, std::span<const float> values)
{
    // Rectangles, and lines of a name, a format and a column: x and y are values
    // of the axes, v is a plain number.
    struct Row
    {
        const char*         name;
        const char*         format;
        std::vector<double> values;
    };
    std::array<std::vector<double>, 4> box;   // x0, x1, y0, y1
    std::vector<Row>                   rows;
    const double                       xo  = s.x_offset();
    const double                       yo  = s.y_offset();
    const auto                         add = [&](double x0, double x1, double y0, double y1)
    {
        box[0].push_back(std::min(x0, x1));
        box[1].push_back(std::max(x0, x1));
        box[2].push_back(std::min(y0, y1));
        box[3].push_back(std::max(y0, y1));
    };
    if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
    {
        const bool   upright = bars->orientation() == BarOrientation::Vertical;
        const double half    = bars->drawn_width() * 0.5;
        rows                 = {{upright ? "X" : "Y", upright ? "x" : "y", {}}, {"Value", "v", {}}};
        for (size_t i = 0; i < bars->bar_positions().size(); ++i)
        {
            const double at  = bars->bar_positions()[i] + (upright ? xo : yo);
            const double mid = at + bars->layout_offset();
            const double lo  = bars->bar_base(i) + (upright ? yo : xo);
            const double hi  = bars->bar_top(i) + (upright ? yo : xo);
            if (upright)
                add(mid - half, mid + half, lo, hi);
            else
                add(lo, hi, mid - half, mid + half);
            rows[0].values.push_back(at);
            rows[1].values.push_back(bars->bar_heights()[i]);
        }
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        rows = {{"Bin", "bin", {}},
                {hist->cumulative() ? (hist->density() ? "Cum. fraction" : "Cum. count")
                 : hist->density()  ? "Density"
                                    : "Count",
                 "v",
                 {}}};
        for (size_t i = 0; i < hist->bin_counts().size() && i + 1 < hist->bin_edges().size(); ++i)
        {
            add(hist->bin_edges()[i] + xo,
                hist->bin_edges()[i + 1] + xo,
                yo,
                hist->bin_counts()[i] + yo);
            rows[0].values.push_back(static_cast<double>(i));
            rows[1].values.push_back(hist->bin_counts()[i]);
        }
    }
    else if (const auto* boxes = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        rows = {{"X", "x", {}},
                {"Max", "y", {}},
                {"Q3", "y", {}},
                {"Median", "y", {}},
                {"Q1", "y", {}},
                {"Min", "y", {}}};
        for (size_t i = 0; i < boxes->stats().size() && i < boxes->positions().size(); ++i)
        {
            const BoxPlotStats& b  = boxes->stats()[i];
            const double        at = boxes->positions()[i] + xo;
            add(at - boxes->box_width() * 0.5,
                at + boxes->box_width() * 0.5,
                b.whisker_low + yo,
                b.whisker_high + yo);
            float lo = b.whisker_low;
            float hi = b.whisker_high;
            for (const float v : b.outliers)
            {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            const double shown[] = {at, hi + yo, b.q3 + yo, b.median + yo, b.q1 + yo, lo + yo};
            for (size_t r = 0; r < rows.size(); ++r)
                rows[r].values.push_back(shown[r]);
        }
    }
    else if (const auto* violins = dynamic_cast<const ViolinSeries*>(&s))
    {
        rows = {{"X", "x", {}}, {"Max", "y", {}}, {"Min", "y", {}}, {"Samples", "v", {}}};
        for (const auto& v : violins->violins())
        {
            double lo = INF;
            double hi = -INF;
            for (const float f : v.values)
                if (std::isfinite(f))
                {
                    lo = std::min(lo, static_cast<double>(f));
                    hi = std::max(hi, static_cast<double>(f));
                }
            if (!(lo <= hi))
                continue;
            const double at = v.x_position + xo;
            add(at - violins->violin_width() * 0.5,
                at + violins->violin_width() * 0.5,
                lo + yo,
                hi + yo);
            rows[0].values.push_back(at);
            rows[1].values.push_back(hi + yo);
            rows[2].values.push_back(lo + yo);
            rows[3].values.push_back(static_cast<double>(v.values.size()));
        }
    }
    if (!rows.empty())
    {
        j_.key("boxes").open('{');
        constexpr const char* NAMES[] = {"x0", "x1", "y0", "y1"};
        for (size_t i = 0; i < 4; ++i)
            column(NAMES[i], box[i]);
        j_.key("rows").open('[');
        for (const Row& r : rows)
        {
            j_.open('{').field("n", r.name).field("f", r.format);
            column("v", r.values);
            j_.close('}');
        }
        j_.close(']').close('}');
        return;
    }
    if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
    {
        j_.key("pts").open('{');
        column("x", stem->stem_x(), xo);
        column("y", stem->stem_y(), yo);
        j_.close('}');
        return;
    }
    if (points.size() == 0)
        return;
    j_.key("pts").open('{');
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        if (const auto along = endless_axis(*line); along != Endless::No)
            j_.field("only", along == Endless::AlongX ? "y" : "x");
    point_columns("x", "y", points);
    if (!values.empty())
        column("v", values);
    j_.close('}');
}

void PageWriter::series(const Axes& a, const Series& s)
{
    Color c = vector_series_color(s, style_);
    c.a     = std::clamp(s.color().a * s.opacity(), 0.0f, 1.0f);
    j_.open('{');
    text("name", legend_text(a, s));
    color("c", c);
    fitting(a, s);
    categories(s);
    if (const auto* cs = dynamic_cast<const CustomSeries*>(&s))
    {
        j_.key("parts").open('[');
        custom(*cs, c);
        j_.close(']');
    }
    else if (const auto* b = dynamic_cast<const BandSeries*>(&s))
    {
        j_.key("parts").open('[');
        band(*b, c);
        j_.close(']');
    }
    else if (const auto* states = dynamic_cast<const StateSeries*>(&s))
    {
        strip(*states);
        j_.key("parts").open('[').close(']');
    }
    else if (const SeriesModule* module = find_series_module(s))
        module_series(*module, s, c);
    else
        remarks_.push_back(called(s) + " cannot be shown in an HTML file.");

    if (const auto* shapes = dynamic_cast<const ShapeSeries*>(&s))
    {
        ShapeSeries copy = *shapes;   // its text is generated with the geometry
        copy.rebuild_geometry();
        if (!copy.text_annotations().empty())
        {
            j_.key("texts").open('[');
            for (const auto& t : copy.text_annotations())
            {
                Color ink = t.text_color.a > 0.01f ? t.text_color : vector_series_color(s, style_);
                ink.a *= s.opacity();
                j_.open('{').field("x", t.x + s.x_offset()).field("y", t.y + s.y_offset());
                text("t", t.content);
                color("c", ink);
                j_.field("s", t.font_size > 0.0f ? t.font_size : 14.0f);
                j_.field("h", std::clamp(t.align, 0, 2)).field("v", std::clamp(t.valign, 0, 2));
                j_.close('}');
            }
            j_.close(']');
        }
    }
    j_.close('}');
}

// ─── Axes ───────────────────────────────────────────────────────────────────

void PageWriter::axis(const Axes& a, bool x_axis)
{
    const ScaleType scale = x_axis ? a.xscale() : a.yscale();
    AxisLimits      lim   = sanitize_log_limits(scale, x_axis ? a.x_limits() : a.y_limits());
    const bool      kept  = !x_axis && a.keep_y_fitted();
    const bool      back  = kept && a.fitted_y_reversed();
    // An automatic range has room for the strips of states below the data.  How much of
    // it they need depends on the size of the plot, so the viewer adds it.
    const bool automatic =
        kept || (!x_axis && !a.explicit_ylim() && a.autoscale_mode() != AutoscaleMode::Manual);
    if (back)
        std::swap(lim.min, lim.max);
    if (const double room = automatic ? strip_room(a) : 0.0; room > 0.0)
    {
        const double lo = to_axis_space(scale, lim.min);
        const double hi = to_axis_space(scale, lim.max);
        lim.min         = from_axis_space(scale, hi - (hi - lo) / (1.0 + room));
    }
    j_.open('{').field("min", lim.min).field("max", lim.max).flag("auto", automatic);
    j_.flag("fitted", kept).flag("back", back);
    j_.flag("tight", kept && a.autoscale_mode() == AutoscaleMode::Tight);
    if (scale != ScaleType::Linear)
        j_.field("scale",
                 is_sqrt_scale(scale)       ? "sqrt"
                 : scale == ScaleType::Log2 ? "log2"
                                            : "log10");
    j_.flag("time", x_axis ? a.xaxis_datetime() : a.yaxis_datetime());
    text("label", x_axis ? a.get_xlabel() : a.get_ylabel());
    j_.flag("bare", !(x_axis ? a.x_tick_labels_enabled() : a.y_tick_labels_enabled()));
    const std::string& name = x_axis ? a.readout().x_name : a.readout().y_name;
    if (!name.empty())
        j_.field("name", mathtext::to_plain_text(name));
    if (const TickResult* manual = x_axis ? a.manual_xticks() : a.manual_yticks())
    {
        j_.key("ticks").open('{').key("at").open('[');
        for (const double v : manual->positions)
            j_.value(v);
        j_.close(']');
        if (manual->labels.size() == manual->positions.size() && !manual->labels.empty())
        {
            j_.key("labels").open('[');
            for (const std::string& l : manual->labels)
                text(l);
            j_.close(']');
        }
        j_.close('}');
    }
    j_.close('}');
}

// The bands of Axes::marked_ranges(), and the names on them.
void PageWriter::ranges(const Axes& a)
{
    if (a.marked_ranges().empty())
        return;
    j_.key("ranges").open('[');
    for (const MarkedRange& r : a.marked_ranges())
    {
        Color fill = r.color.value_or(style_.marked_range);
        Color edge = fill;
        fill.a *= MarkedBand::FILL_OPACITY;
        edge.a *= MarkedBand::EDGE_OPACITY;
        use(r.name);
        j_.open('{').field("a", r.start).field("b", r.end).field("t", r.name);
        color("c", fill);
        color("e", edge);
        j_.close('}');
    }
    j_.close(']');
}

// The clock of the date axes: how far it is from UTC (seconds) until the first change,
// and the changes with the offset from then on.
void PageWriter::zone()
{
    const TimeZone* zone = nullptr;
    for (const auto& a : figure_.axes())
        if (a && a->date_zone()
            && (a->xaxis_datetime() || a->yaxis_datetime()
                || (a->twin() && a->twin()->yaxis_datetime())))
            zone = a->date_zone();
    if (!zone)
        return;
    const std::vector<double> changes = zone->changes(-INF, INF);
    j_.key("zone").open('{');
    j_.field("first", zone->offset(changes.empty() ? 0.0 : changes.front() - 1.0));
    j_.key("changes").open('[');
    for (const double at : changes)
        j_.open('[').value(at).value(zone->offset(at)).close(']');
    j_.close(']').close('}');
}

// The y axis and the series of the plot, or of its right axis.  Not the hidden ones:
// whoever hides a curve does not expect to hand it on, and a click would show it.
void PageWriter::side(const Axes& a, bool right)
{
    j_.open('{').key("y");
    axis(a, false);
    j_.key("series").open('[');
    int index = 0;
    for (const auto& s : a.series())
    {
        if (!s || !s->visible())
            continue;
        place_[s.get()] = {right ? 1 : 0, index++};
        series(a, *s);
    }
    j_.close(']');
    annotations(a);
    j_.close('}');
}

void PageWriter::annotations(const Axes& a)
{
    if (a.annotations().empty())
        return;
    j_.key("texts").open('[');
    for (const auto& ann : a.annotations())
    {
        if (!ann || !ann->visible() || ann->text().empty())
            continue;
        const Color ink = ann->color().value_or(style_.text_primary);
        j_.open('{').field("x", ann->x()).field("y", ann->y());
        text("t", ann->text(), ann->bold());
        j_.flag("bold", ann->bold());
        color("c", ink);
        j_.field("s", ann->font_size() > 0.0f ? ann->font_size() : 14.0f);
        j_.field("h", static_cast<int>(ann->halign())).field("v", static_cast<int>(ann->valign()));
        if (ann->rotation() != 0.0f)
            j_.field("turn", ann->rotation());
        if (!ann->clip())
            j_.field("free", 1);
        if (ann->has_arrow())
            j_.key("to").open('[').value(ann->arrow_x()).value(ann->arrow_y()).close(']');
        if (ann->halo() && ann->halo_width() > 0.0f)
        {
            color("halo", ann->halo_color().value_or(style_.background));
            j_.field("hw", ann->halo_width());
        }
        if (const auto& box = ann->bbox())
        {
            Color fill = box->fill.value_or(style_.background);
            Color edge = box->edge.value_or(style_.axis_line);
            if (!box->fill)
                fill.a = 0.9f;
            if (!box->edge)
                edge.a = 0.5f;
            j_.key("box").open('{').field("pad", box->pad);
            color("fill", fill);
            color("edge", edge);
            j_.field("w", box->edge_width).close('}');
        }
        j_.close('}');
    }
    j_.close(']');
}

void PageWriter::notes(size_t index)
{
    const auto series_of = [&](const HtmlExtras::Note& n) -> const Series*
    {
        if (n.series < 0 || index >= figure_.axes().size() || !figure_.axes()[index])
            return nullptr;
        const Axes* host = figure_.axes()[index].get();
        const Axes* from = n.right ? host->twin() : host;
        const auto  at   = static_cast<size_t>(n.series);
        return from && at < from->series().size() ? from->series()[at].get() : nullptr;
    };
    bool any = false;
    for (const HtmlExtras::Note& n : extras_.notes)
    {
        if (n.axes != index || n.lines.empty())
            continue;
        const Series* s = series_of(n);
        if (s && !s->visible())
            continue;
        if (!any)
            j_.key("notes").open('[');
        any = true;
        j_.open('{').field("x", n.x).field("y", n.y).flag("right", n.right);
        if (n.dx && n.dy)
            j_.field("dx", *n.dx).field("dy", *n.dy);
        if (n.ink)
            color("c", *n.ink);
        std::optional<Color> edge = n.edge;
        if (!edge && s)
            edge = vector_series_color(*s, style_);
        if (edge)
            color("edge", *edge);
        j_.key("lines").open('[');
        for (const std::string& l : n.lines)
        {
            use(l);
            j_.value(l);
        }
        j_.close(']').close('}');
    }
    if (any)
        j_.close(']');
}

void PageWriter::colorbar(const AxesBase& a)
{
    if (!colorbar_layout::wants_colorbar(a))
        return;
    const auto           source = colorbar_layout::find_source(a);
    constexpr size_t     ROWS   = 256;
    std::vector<uint8_t> rgba(ROWS * 4);
    for (size_t row = 0; row < ROWS; ++row)
    {
        const float t = 1.0f - (static_cast<float>(row) + 0.5f) / static_cast<float>(ROWS);
        const Color c = colorbar_layout::sample_source(*source, t);
        size_t      i = row * 4;
        for (const float v : {c.r, c.g, c.b, 1.0f})
            rgba[i++] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    }
    std::string shared;
    const auto  ticks = colorbar_layout::compute_ticks(source->vmin, source->vmax, &shared);
    j_.key("bar").open('{').field("b", blob(rgba)).field("lo", source->vmin);
    j_.field("hi", source->vmax);
    if (!a.colorbar_label().empty())
        text("label", a.colorbar_label());
    if (!shared.empty())
        text("shared", shared);
    j_.key("ticks").open('[');
    for (const auto& t : ticks)
    {
        j_.open('[').value(t.value);
        text(t.label);
        j_.close(']');
    }
    j_.close(']').close('}');
}

void PageWriter::legend(const AxesBase& a)
{
    const LegendConfig& cfg = figure_.legend();
    if (!cfg.visible || cfg.position == LegendPosition::None)
        return;
    std::vector<Series*> entries = legend_layout::legend_entries(a);
    std::erase_if(entries, [&](const Series* s) { return !place_.contains(s); });
    if (entries.empty())
        return;
    LegendPosition at   = legend_layout::effective_position(a, cfg);
    const bool     free = at == LegendPosition::Best;
    if (free && a.shown_legend().corner)
        at = *a.shown_legend().corner;
    j_.key("legend").open('{').flag("free", free);
    // Best without a corner: the viewer picks one.
    constexpr const char* PLACES[] = {"tr", "tl", "br", "bl", "", "", "out"};
    if (at != LegendPosition::Best)
        j_.field("at", PLACES[static_cast<size_t>(at)]);
    j_.field("s", cfg.font_size > 0.0f ? cfg.font_size : 14.0f).field("pad", cfg.padding);
    const Color bg = cfg.uses_bg_color() ? cfg.bg_color : style_.legend_bg;
    color("bg", {bg.r, bg.g, bg.b, bg.a * 0.92f});
    color("edge", cfg.uses_border_color() ? cfg.border_color : style_.legend_border);
    color("ink",
          cfg.uses_bg_color() ? legend_layout::label_ink(style_.text_secondary,
                                                         Color{bg.r, bg.g, bg.b, bg.a * 0.92f},
                                                         style_.background)
                              : style_.text_secondary);
    j_.key("rows").open('[');
    for (const Series* s : entries)
    {
        const std::array<int, 2>& place = place_.at(s);
        j_.open('{').field("side", place[0]).field("i", place[1]);
        text("t", legend_text(a, *s));
        Color c =
            legend_layout::swatch_colormap_color(*s).value_or(vector_series_color(*s, style_));
        c.a = std::clamp(s->color().a * s->opacity(), 0.0f, 1.0f);
        color("c", c);
        const LegendSwatch swatch = legend_swatch(*s);
        const bool         has    = swatch.marker != MarkerStyle::None;
        switch (swatch.kind)
        {
            case SwatchKind::Line:
            {
                const float width = legend_line_width(swatch);
                j_.field("k", "line").field("w", width + LINE_EXTRA_PX);
                const auto dash = vector_dash_array(
                    legend_dash_pattern(swatch.line_style, legend_swatch_size::WIDTH),
                    width);
                if (!dash.empty())
                {
                    j_.key("dash").open('[');
                    for (const float d : dash)
                        j_.value(d);
                    j_.close(']');
                }
                if (has)
                    marker(swatch.marker,
                           std::clamp(swatch.marker_size, 4.0f, 10.0f),
                           0.0f,
                           Color{bg.r, bg.g, bg.b, 1.0f});
                break;
            }
            case SwatchKind::Marker:
                j_.field("k", "mark");
                marker(swatch.marker, std::clamp(swatch.marker_size, 5.0f, 10.0f), 0.0f, {});
                break;
            case SwatchKind::Stem:
                j_.field("k", "stem");
                if (has)
                    marker(swatch.marker, legend_swatch_size::STEM_HEAD, 0.0f, {});
                break;
            case SwatchKind::Fill:
                j_.field("k", "fill");
                break;
            case SwatchKind::States:
                j_.field("k", "states").key("cs").open('[');
                if (const auto* states = dynamic_cast<const StateSeries*>(s))
                    for (const Color& band : state_sample(*states, style_.background))
                        j_.value(css_color(band));
                j_.close(']');
                break;
        }
        j_.close('}');
    }
    j_.close(']').close('}');
}

// 3D axes, as an SVG picture of the figure with nothing else in it.
void PageWriter::picture(const AxesBase& a)
{
    SvgStyle style               = style_;
    style.transparent_background = true;
    style.embed_font             = true;
    SvgExportHost host           = host_;
    host.only                    = &a;
    const std::string svg        = svg_export_to_string(figure_, style, host);
    // The part of it that is the cell, with the title above and what is beside it.
    const Rect& vp = a.viewport();
    const auto  w  = static_cast<float>(figure_.width());
    const auto  h  = static_cast<float>(figure_.height());
    const float x0 = std::max(0.0f, vp.x - 16.0f);
    const float y0 = std::max(0.0f, vp.y - 34.0f);
    float       x1 = vp.x + vp.w + 16.0f;
    if (colorbar_layout::wants_colorbar(a))
        x1 += colorbar_layout::RESERVED_WIDTH
              + (a.colorbar_label().empty() ? 0.0f : colorbar_layout::TITLE_WIDTH);
    if (const Rect& strip = a.outside_legend_area(); strip.w > 0.0f)
        x1 = std::max(x1, strip.x + strip.w);
    x1             = std::min(x1, w);
    const float y1 = std::min(h, vp.y + vp.h + 16.0f);
    j_.key("picture").open('{');
    j_.field("b", blob({reinterpret_cast<const uint8_t*>(svg.data()), svg.size()}));
    j_.field("w", w).field("h", h);
    j_.key("cell").open('[').value(x0).value(y0).value(x1 - x0).value(y1 - y0).close(']');
    j_.field("alt", mathtext::to_plain_text(a.title())).close('}');
    const std::string title = mathtext::to_plain_text(a.title());
    remarks_.push_back(
        (title.empty() ? std::string("The 3D plot") : "The 3D plot \"" + title + "\"")
        + " is a picture: it does not turn or zoom here.");
}

void PageWriter::axes(const Axes& a, size_t index)
{
    a.sync_bar_layout();
    if (a.twin())
        a.twin()->sync_bar_layout();
    const AxisTextMetrics tm = axis_text_metrics(a.axis_style(), 1.0f);
    const AxisStyle&      as = a.axis_style();
    text("title", a.get_title(), as.title_bold);
    j_.flag("titleBold", as.title_bold);
    j_.flag("hidden", !a.axes_visible());
    j_.flag("grid", a.grid_enabled()).flag("minorGrid", a.minor_grid_enabled());
    j_.flag("minorTicks", a.minor_ticks_enabled()).flag("border", a.border_enabled());
    j_.flag("open", a.despined()).flag("inside", a.tick_direction() == TickDirection::In);
    j_.flag("noSlope", !a.readout().slope);
    j_.field("tickPx", tm.tick_px).field("labelPx", tm.label_px).field("titlePx", tm.title_px);
    j_.field("tickLen", tm.tick_length).field("gridW", as.grid_width);
    if (as.grid_color.a > 0.0f)
        color("gridC", as.grid_color);
    if (axis_color_is_set(as.tick_color))
        color("tickC", as.tick_color);
    if (axis_color_is_set(as.label_color))
        color("labelC", as.label_color);
    j_.key("x");
    axis(a, true);
    j_.key("left");
    side(a, false);
    if (const Axes* twin = a.twin())
    {
        j_.key("right");
        side(*twin, true);
    }
    ranges(a);
    colorbar(a);
    legend(a);
    notes(index);
}

// The number of the first plot of the group that each plot's x (y) axis is in.
std::vector<size_t> PageWriter::x_groups() const
{
    const auto&         axes = figure_.axes();
    std::vector<size_t> group(axes.size());
    for (size_t i = 0; i < group.size(); ++i)
        group[i] = i;
    const auto join = [&](size_t a, size_t b)
    {
        const size_t to = std::min(group[a], group[b]);
        const size_t of = std::max(group[a], group[b]);
        std::ranges::replace(group, of, to);
    };
    for (size_t i = 0; i < axes.size(); ++i)
        if (axes[i])
            for (const Axes* p : axes[i]->shared_x_axes())
                for (size_t k = 0; k < axes.size(); ++k)
                    if (axes[k].get() == p)
                        join(i, k);
    for (const auto& linked : extras_.linked_x)
        for (const size_t k : linked)
            if (k < axes.size() && linked.front() < axes.size())
                join(linked.front(), k);
    return group;
}

// How much an automatic y range grows below the data for the strips of states, as a
// part of it.  Plots that share y have the room that one of them needs most.
double PageWriter::strip_room(const Axes& a)
{
    const auto of = [](const Axes& m)
    {
        const ScaleType  scale = m.yscale();
        const AxisLimits one{from_axis_space(scale, 0.0), from_axis_space(scale, 1.0)};
        return -to_axis_space(scale, with_strip_room(m, one).min);
    };
    double room = of(a);
    for (const Axes* m : a.shared_y_axes())
        room = std::max(room, of(*m));
    return room;
}

std::vector<size_t> PageWriter::y_groups() const
{
    const auto&         axes = figure_.axes();
    std::vector<size_t> group(axes.size());
    for (size_t i = 0; i < group.size(); ++i)
    {
        group[i] = i;
        if (axes[i])
            for (const Axes* p : axes[i]->shared_y_axes())
                for (size_t k = 0; k < i; ++k)
                    if (axes[k].get() == p)
                        group[i] = std::min(group[i], group[k]);
    }
    return group;
}

std::string PageWriter::page()
{
    const FigureStyle&   fs    = figure_.style();
    const TickLabelStyle ticks = tick_label_style();
    j_.open('{').field("version", 1).field("em", inter_em_px(1.0f));
    theme();
    text("title", figure_.suptitle());
    j_.field("rows", std::max(1, figure_.grid_rows()))
        .field("cols", std::max(1, figure_.grid_cols()));
    j_.key("margins").open('[').value(fs.margin_left).value(fs.margin_right);
    j_.value(fs.margin_top).value(fs.margin_bottom).close(']');
    j_.key("gaps").open('[').value(fs.subplot_hgap).value(fs.subplot_vgap).close(']');
    j_.flag("fixed", !fs.constrained_layout);
    j_.field("minRow", fs.min_subplot_height);
    j_.field("numbers", static_cast<int>(ticks.format));
    j_.flag("comma", ticks.decimal_separator == ',');
    zone();

    const std::vector<size_t> gx = x_groups();
    const std::vector<size_t> gy = y_groups();
    std::string               name;
    j_.key("plots").open('[');
    for (size_t i = 0; i < figure_.axes().size(); ++i)
    {
        const Axes* a = figure_.axes()[i].get();
        if (!a)
            continue;
        if (name.empty())
            name = mathtext::to_plain_text(a->get_title());
        j_.open('{').field("slot", i).field("xg", gx[i]).field("yg", gy[i]);
        // Shared in the figure itself: inner plots show no tick labels.
        j_.flag("shareX", a->x_shared()).flag("shareY", a->y_shared());
        axes(*a, i);
        j_.close('}');
    }
    for (size_t i = 0; i < figure_.all_axes().size(); ++i)
    {
        const AxesBase* a = figure_.all_axes()[i].get();
        if (!a)
            continue;
        if (name.empty())
            name = mathtext::to_plain_text(a->title());
        j_.open('{').field("slot", i);
        picture(*a);
        j_.close('}');
    }
    j_.close(']');
    if (!remarks_.empty())
    {
        j_.key("remarks").open('[');
        for (const std::string& r : remarks_)
            j_.value(r);
        j_.close(']');
    }
    font("font", used_, false);
    font("fontBold", used_bold_, true);
    j_.key("data").open('[');
    for (const std::string& b : blobs_)
        j_.raw_string(b);
    j_.close(']').close('}');

    if (!figure_.suptitle().empty())
        name = mathtext::to_plain_text(figure_.suptitle());
    if (name.empty())
        name = "Figure";
    std::string safe_name;
    for (const uint32_t cp : utf8_codepoints(name))
    {
        // As numbers: nothing of the name can be markup.
        const bool plain = (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z')
                           || (cp >= 'a' && cp <= 'z') || cp == ' ';
        const bool valid = cp >= 0x20 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp < 0xE000);
        if (plain)
            safe_name += static_cast<char>(cp);
        else
            safe_name += std::format("&#{};", valid ? cp : 0xFFFD);
    }

    const std::string_view script(reinterpret_cast<const char*>(HtmlViewer_js_data),
                                  HtmlViewer_js_size);
    const std::string_view css(reinterpret_cast<const char*>(HtmlViewer_css_data),
                               HtmlViewer_css_size);
    std::string            out;
    out.reserve(j_.text().size() + script.size() + css.size() + 2048);
    out += "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n";
    // Nothing is loaded and no script runs but the viewer below.
    out += "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; "
           "script-src 'sha256-";
    out += csp_hash(HtmlViewer_js_sha256);
    out += "'; style-src 'sha256-";
    out += csp_hash(HtmlViewer_css_sha256);
    out += "'; img-src data:; base-uri 'none'; form-action 'none'\">\n";
    out += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n";
    out +=
        "<meta name=\"generator\" content=\"Spectra\">\n<title>" + safe_name + "</title>\n<style>";
    out += css;
    out += "</style>\n</head>\n<body>\n<main id=\"stage\"></main>\n<footer id=\"foot\"></footer>\n"
           "<noscript>This page needs JavaScript to draw the figure.</noscript>\n"
           "<script type=\"application/json\" id=\"figure\">";
    out += j_.text();
    out += "</script>\n<script>";
    out += script;
    out += "</script>\n</body>\n</html>\n";
    return out;
}

}   // namespace

std::vector<std::size_t> html_kept_points(const std::vector<double>& x,
                                          const std::vector<double>& y,
                                          std::size_t                limit)
{
    const size_t        n = std::min(x.size(), y.size());
    std::vector<size_t> kept;
    if (n <= limit)
    {
        kept.resize(n);
        for (size_t i = 0; i < n; ++i)
            kept[i] = i;
        return kept;
    }
    // Of a curve that goes back and forth in x the ends in x stay too.
    double last      = -INF;
    bool   ascending = true;
    for (size_t i = 0; i < n && ascending; ++i)
        if (std::isfinite(x[i]))
        {
            ascending = x[i] >= last;
            last      = x[i];
        }
    const size_t        per     = ascending ? 4 : 6;
    const size_t        buckets = std::max<size_t>(1, limit / per);
    std::vector<size_t> points;
    points.reserve(limit);
    // First, last, lowest, highest, leftmost and rightmost one of a bucket.
    std::vector<size_t> of(6);
    const auto          bucket_start = [&](size_t b)
    { return static_cast<size_t>(static_cast<std::uint64_t>(b) * n / buckets); };
    for (size_t b = 0; b < buckets; ++b)
    {
        const size_t end   = bucket_start(b + 1);
        size_t       found = 0;
        for (size_t i = bucket_start(b); i < end; ++i)
        {
            if (is_gap(x[i], y[i]))
                continue;
            if (found++ == 0)
                std::ranges::fill(of, i);
            of[1] = i;
            if (y[i] < y[of[2]])
                of[2] = i;
            if (y[i] > y[of[3]])
                of[3] = i;
            if (x[i] < x[of[4]])
                of[4] = i;
            if (x[i] > x[of[5]])
                of[5] = i;
        }
        if (found == 0)
            continue;
        std::sort(of.begin(), of.begin() + static_cast<std::ptrdiff_t>(per));
        for (size_t k = 0; k < per; ++k)
            if (points.empty() || points.back() != of[k])
                points.push_back(of[k]);
    }
    // A gap between two of them stays a gap.
    size_t next = 0;
    bool   gap  = false;
    for (size_t i = 0; i < n; ++i)
    {
        if (next < points.size() && points[next] == i)
        {
            kept.push_back(i);
            ++next;
            gap = false;
        }
        else if (!gap && is_gap(x[i], y[i]))
        {
            kept.push_back(i);
            gap = true;
        }
    }
    return kept;
}

std::string html_export_to_string(const Figure&        figure,
                                  const SvgStyle&      style,
                                  const SvgExportHost& host,
                                  const HtmlExtras&    extras)
{
    return PageWriter(figure, style, host, extras).page();
}

bool html_export_write(const std::string&   path,
                       const Figure&        figure,
                       const SvgStyle&      style,
                       const SvgExportHost& host,
                       const HtmlExtras&    extras)
{
    return io::write_file(path, html_export_to_string(figure, style, host, extras));
}

}   // namespace spectra
