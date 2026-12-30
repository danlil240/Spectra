// svg_export.cpp — SVG serialization of the vector export walk
// (io/vector_scene.cpp).  SvgWriter turns VectorWriter calls into SVG
// elements: marker symbols instanced with <use>, clip paths and alpha
// gradients in <defs>, text pinned to the Inter advances the layout used
// (textLength), and optionally an embedded Inter subset.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "draw/draw_list.hpp"
#include "io/font_subset.hpp"
#include "io/svg_export_internal.hpp"
#include "core/text_metrics.hpp"
#include "io/vector_scene.hpp"
#include "io/vector_writer.hpp"
#include "io/write_file.hpp"

namespace spectra
{

namespace
{

std::string num(double v)
{
    return vector_num(v);
}

float clamp01(float v)
{
    return std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
}

// "#rrggbb" — alpha is emitted separately as an *-opacity attribute.
std::string hex(const Color& c)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string           out      = "#";
    for (float ch : {c.r, c.g, c.b})
    {
        const int v = static_cast<int>(std::lround(clamp01(ch) * 255.0f));
        out += digits[(v >> 4) & 0xF];
        out += digits[v & 0xF];
    }
    return out;
}

// ` name="a"` when a is visibly below 1, otherwise nothing.
std::string opacity_attr(const char* name, float a)
{
    a = clamp01(a);
    if (a >= 0.999f)
        return {};
    return std::string(" ") + name + "=\"" + num(std::round(a * 1000.0f) / 1000.0f) + "\"";
}

// XML-escape text for element content or attribute values.  The document is
// declared UTF-8: a byte that is not is taken as Latin-1.  Characters that XML
// 1.0 forbids are dropped.  Either would make the whole file unreadable.
std::string xml_escape(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    const auto put = [&out](uint32_t byte) { out += static_cast<char>(byte); };
    for (const uint32_t cp : utf8_codepoints(s))
    {
        switch (cp)
        {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&apos;";
                break;
            default:
                if ((cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r')
                    || (cp >= 0xD800 && cp < 0xE000) || cp == 0xFFFE || cp == 0xFFFF
                    || cp > 0x10FFFF)
                    break;
                if (cp < 0x80)
                    put(cp);
                else if (cp < 0x800)
                {
                    put(0xC0 | (cp >> 6));
                    put(0x80 | (cp & 0x3F));
                }
                else if (cp < 0x10000)
                {
                    put(0xE0 | (cp >> 12));
                    put(0x80 | ((cp >> 6) & 0x3F));
                    put(0x80 | (cp & 0x3F));
                }
                else
                {
                    put(0xF0 | (cp >> 18));
                    put(0x80 | ((cp >> 12) & 0x3F));
                    put(0x80 | ((cp >> 6) & 0x3F));
                    put(0x80 | (cp & 0x3F));
                }
                break;
        }
    }
    return out;
}

// Text safe inside an XML comment ("--" is not allowed there).
std::string comment_text(std::string_view s)
{
    std::string out = xml_escape(s);
    for (size_t at = out.find("--"); at != std::string::npos; at = out.find("--", at))
        out.replace(at, 2, "-\xE2\x80\x90");   // "-" + U+2010 hyphen
    if (!out.empty() && out.back() == '-')
        out.back() = '_';
    return out;
}

const char* anchor_name(VectorAnchor a)
{
    switch (a)
    {
        case VectorAnchor::Middle:
            return "middle";
        case VectorAnchor::End:
            return "end";
        case VectorAnchor::Start:
            break;
    }
    return "start";
}

class SvgWriter final : public VectorWriter
{
   public:
    explicit SvgWriter(const SvgStyle& style) : style_(style) {}

    int define_clip_rect(double x, double y, double w, double h) override
    {
        const int id = next_id_++;
        defs_ += "    <clipPath id=\"";
        put_id(defs_, defs_ids_, "clip", id);
        defs_ += "\"><rect x=\"" + num(x) + "\" y=\"" + num(y) + "\" width=\"" + num(w)
                 + "\" height=\"" + num(h) + "\"/></clipPath>\n";
        return id;
    }

    int define_linear_gradient(double       x1,
                               double       y1,
                               double       x2,
                               double       y2,
                               const Color& color,
                               float        a0,
                               float        a1) override
    {
        const int         id = next_id_++;
        const std::string h  = hex(color);
        defs_ += "    <linearGradient id=\"";
        put_id(defs_, defs_ids_, "fg", id);
        defs_ += "\" gradientUnits=\"userSpaceOnUse\" x1=\"" + num(x1) + "\" y1=\"" + num(y1)
                 + "\" x2=\"" + num(x2) + "\" y2=\"" + num(y2)
                 + "\"><stop offset=\"0\" stop-color=\"" + h + "\" stop-opacity=\"" + num(a0)
                 + "\"/><stop offset=\"1\" stop-color=\"" + h + "\" stop-opacity=\"" + num(a1)
                 + "\"/></linearGradient>\n";
        return id;
    }

    void define_marker(int id, std::span<const MarkerPart> parts) override
    {
        defs_ += "    <symbol id=\"";
        put_id(defs_, defs_ids_, "mk", id);
        defs_ += "\" overflow=\"visible\">";
        for (const auto& p : parts)
        {
            switch (p.kind)
            {
                case MarkerPart::Kind::Circle:
                    defs_ += "<circle r=\"" + num(p.radius) + "\"";
                    break;
                case MarkerPart::Kind::Polygon:
                    defs_ += "<polygon points=\"";
                    for (size_t i = 0; i < p.points.size(); ++i)
                    {
                        if (i > 0)
                            defs_ += ' ';
                        vector_put_num(defs_, p.points[i].x);
                        defs_ += ',';
                        vector_put_num(defs_, p.points[i].y);
                    }
                    defs_ += "\"";
                    break;
                case MarkerPart::Kind::Path:
                    defs_ += "<path d=\"" + p.d + "\"";
                    break;
            }
            if (p.rim)
                defs_ += std::string(" fill=\"none\" stroke=\"")
                         + (p.rim_white ? "#ffffff" : "#000000") + "\" stroke-width=\""
                         + num(p.stroke_width) + "\" opacity=\"" + num(p.rim_opacity) + "\"/>";
            else if (p.filled)
                defs_ +=
                    " fill=\"" + (p.color ? hex(*p.color) : std::string("currentColor")) + "\"/>";
            else
                defs_ += " fill=\"none\" stroke=\"currentColor\" stroke-width=\""
                         + num(p.stroke_width) + "\"/>";
        }
        defs_ += "</symbol>\n";
    }

    void begin_group(const VectorGroup& g) override
    {
        indent(g.indent);
        body_ += "<g";
        class_attr(g.style.cls);
        if (!g.data_type.empty())
            body_ += " data-type=\"" + xml_escape(g.data_type) + "\"";
        if (g.clip >= 0)
        {
            body_ += " clip-path=\"url(#";
            put_id(body_, body_ids_, "clip", g.clip);
            body_ += ")\"";
        }
        style_attrs(g.style);
        body_ += ">";
        if (g.tooltip)
            body_ += "<title>" + xml_escape(*g.tooltip) + "</title>";
        body_ += "\n";
        group_indents_.push_back(g.indent);
    }

    void end_group() override
    {
        if (group_indents_.empty())
            return;
        indent(group_indents_.back());
        group_indents_.pop_back();
        body_ += "</g>\n";
    }

    void path(int ind, std::string_view d, const VectorStyle& s) override
    {
        indent(ind);
        body_ += "<path";
        class_attr(s.cls);
        body_ += " d=\"";
        body_ += d;
        body_ += "\"";
        finish_element(s);
    }

    void line(int ind, double x1, double y1, double x2, double y2, const VectorStyle& s) override
    {
        indent(ind);
        body_ += "<line";
        class_attr(s.cls);
        body_ += " x1=\"" + num(x1) + "\" y1=\"" + num(y1) + "\" x2=\"" + num(x2) + "\" y2=\""
                 + num(y2) + "\"";
        finish_element(s);
    }

    void polygon(int ind, std::span<const VectorPoint> pts, const VectorStyle& s) override
    {
        indent(ind);
        body_ += "<polygon";
        class_attr(s.cls);
        body_ += " points=\"";
        for (size_t i = 0; i < pts.size(); ++i)
        {
            if (i > 0)
                body_ += ' ';
            vector_put_num(body_, pts[i].x);
            body_ += ',';
            vector_put_num(body_, pts[i].y);
        }
        body_ += "\"";
        finish_element(s);
    }

    void circle(int ind, double cx, double cy, double r, const VectorStyle& s) override
    {
        indent(ind);
        body_ += "<circle";
        class_attr(s.cls);
        body_ += " cx=\"" + num(cx) + "\" cy=\"" + num(cy) + "\" r=\"" + num(r) + "\"";
        finish_element(s);
    }

    void rect(int ind, double x, double y, double w, double h, double rx, const VectorStyle& s)
        override
    {
        indent(ind);
        body_ += "<rect";
        class_attr(s.cls);
        body_ += " x=\"" + num(x) + "\" y=\"" + num(y) + "\" width=\"" + num(w) + "\" height=\""
                 + num(h) + "\"";
        if (rx > 0.0)
            body_ += " rx=\"" + num(rx) + "\"";
        finish_element(s);
    }

    void use_marker(int ind, int marker, double x, double y, const VectorStyle& s) override
    {
        indent(ind);
        body_ += "<use xlink:href=\"#";
        put_id(body_, body_ids_, "mk", marker);
        body_ += "\" x=\"" + num(x) + "\" y=\"" + num(y) + "\"";
        finish_element(s);
    }

    void image(int                      ind,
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
        if (rgba.size() < static_cast<size_t>(px_w) * px_h * 4)
            return;
        const auto png = ImageExporter::write_png_to_memory(rgba.data(), px_w, px_h);
        if (png.empty())
            return;
        indent(ind);
        body_ += "<image";
        class_attr(cls);
        body_ += " x=\"" + num(x) + "\" y=\"" + num(y) + "\" width=\"" + num(w) + "\" height=\""
                 + num(h) + "\" preserveAspectRatio=\"none\"" + opacity_attr("opacity", opacity);
        if (pixelated)
            body_ += " style=\"image-rendering:pixelated\"";
        body_ += " xlink:href=\"data:image/png;base64," + base64_encode(png) + "\"/>\n";
    }

    void text(const VectorText& t) override
    {
        if (mathtext::has_markup(t.text))
        {
            math_text(t);
            return;
        }
        plain_text(t);
    }

    void plain_text(const VectorText& t)
    {
        const float em = inter_em_px(t.font_px);
        indent(t.indent);
        body_ += "<text";
        class_attr(t.cls);
        body_ += " x=\"" + num(t.x) + "\" y=\"" + num(t.y) + "\" font-size=\"" + num(em) + "\"";
        // Annotation text always names its anchor, before the fill.
        if (!t.cls.empty())
            body_ += std::string(" text-anchor=\"") + anchor_name(t.anchor) + "\"";
        body_ += " fill=\"" + hex(t.color) + "\"" + opacity_attr("fill-opacity", t.color.a);
        if (t.cls.empty() && t.anchor != VectorAnchor::Start)
            body_ += std::string(" text-anchor=\"") + anchor_name(t.anchor) + "\"";
        text_length_attr(t.text, em, t.bold);
        weight_attr(t);
        halo_attrs(t);
        if (t.rotated)
            body_ += " transform=\"rotate(" + num(t.rot_deg) + " " + num(t.rot_x) + " "
                     + num(t.rot_y) + ")\"";
        body_ += ">" + xml_escape(t.text) + "</text>\n";
    }

    void weight_attr(const VectorText& t)
    {
        if (t.bold)
            body_ += " font-weight=\"700\"";
        else if (t.medium_weight)
            body_ += " font-weight=\"500\"";
    }

    // Halo: the glyph outlines stroked in the halo colour, painted under the
    // fill (inherited by every <tspan> of a mathtext label).
    void halo_attrs(const VectorText& t)
    {
        if (t.halo && t.halo_width > 0.0f)
            body_ += " stroke=\"" + hex(t.halo_color) + "\""
                     + opacity_attr("stroke-opacity", t.halo_color.a) + " stroke-width=\""
                     + num(2.0 * t.halo_width)
                     + "\" stroke-linejoin=\"round\" paint-order=\"stroke\"";
    }

    // Mathtext ($...$): one <tspan> per run, each placed at its laid-out pen position
    // (absolute x, so anchoring is resolved here) with its own size and baseline.
    void math_text(const VectorText& t)
    {
        const float                em = inter_em_px(t.font_px);
        std::vector<mathtext::Run> runs;
        const float                width = inter_mathtext_layout(t.text, em, runs, t.bold);
        if (runs.empty())
            return;
        if (runs.size() == 1 && runs[0].scale == 1.0f && runs[0].shift == 0.0f)
        {
            // Plain text that only had "\$" escapes.
            VectorText plain = t;
            plain.text       = runs[0].text;
            plain_text(plain);
            return;
        }
        const double x0 = t.anchor == VectorAnchor::Middle ? t.x - width * 0.5
                          : t.anchor == VectorAnchor::End  ? t.x - width
                                                           : t.x;
        indent(t.indent);
        body_ += "<text";
        class_attr(t.cls);
        body_ += " x=\"" + num(x0) + "\" y=\"" + num(t.y) + "\" font-size=\"" + num(em) + "\"";
        body_ += " fill=\"" + hex(t.color) + "\"" + opacity_attr("fill-opacity", t.color.a);
        weight_attr(t);
        halo_attrs(t);
        if (t.rotated)
            body_ += " transform=\"rotate(" + num(t.rot_deg) + " " + num(t.rot_x) + " "
                     + num(t.rot_y) + ")\"";
        body_ += ">";
        for (const mathtext::Run& r : runs)
        {
            if (r.kind != mathtext::Run::Kind::Text || r.text.empty())
                continue;
            const float px = em * r.scale;
            body_ += "<tspan x=\"" + num(x0 + r.x) + "\" y=\""
                     + num(t.y - static_cast<double>(r.shift) * t.font_px) + "\"";
            if (r.scale != 1.0f)
                body_ += " font-size=\"" + num(px) + "\"";
            text_length_attr(r.text, px, t.bold);
            body_ += ">" + xml_escape(r.text) + "</tspan>";
        }
        body_ += "</text>\n";
    }

    void note_skipped_series(std::string_view type_name,
                             std::string_view label,
                             std::string_view reason) override
    {
        body_ += "      <!-- plugin series '" + comment_text(type_name) + "'";
        if (!label.empty())
            body_ += " \"" + comment_text(label) + "\"";
        body_ += " not exported: " + comment_text(reason) + " -->\n";
    }

    [[nodiscard]] const char* format_name() const override { return "SVG"; }

    // The complete document for a w x h figure.
    [[nodiscard]] std::string document(uint32_t w, uint32_t h) const
    {
        std::string svg;
        svg.reserve(body_.size() + defs_.size() + 512);
        svg += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        svg += "<svg xmlns=\"http://www.w3.org/2000/svg\" "
               "xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"";
        svg += std::to_string(w) + "\" height=\"" + std::to_string(h) + "\" viewBox=\"0 0 "
               + std::to_string(w) + " " + std::to_string(h) + "\" font-family=\""
               + xml_escape(style_.font_family) + "\">\n";
        const std::string tag  = id_tag(w, h);
        std::string       defs = defs_;
        for (const size_t at : defs_ids_)
            defs.replace(at, ID_TAG_LEN, tag);
        // The used glyphs of Inter as "Inter": an @font-face family shadows an
        // installed font of the same name, so every viewer sets the same face.
        std::string faces;
        for (const bool bold : {false, true})
        {
            const std::vector<uint32_t>& used = used_[bold ? 1 : 0].codepoints;
            if (!style_.embed_font || used.empty())
                continue;
            const std::vector<uint8_t> font = inter_font_subset(used, bold);
            if (font.empty())
                SPECTRA_LOG_WARN("svg", "SVG export: Inter is unavailable, font not embedded");
            else
                faces += "@font-face{font-family:'Inter';font-style:normal;font-weight:"
                         + std::string(bold ? "700" : "400") + ";src:url(data:font/ttf;base64,"
                         + base64_encode(font) + ") format('truetype');}";
        }
        if (!faces.empty())
            defs = "    <style>" + faces + "</style>\n" + defs;
        if (!defs.empty())
            svg += "  <defs>\n" + defs + "  </defs>\n";
        if (!style_.transparent_background)
            svg += "  <rect class=\"background\" width=\"100%\" height=\"100%\" fill=\""
                   + hex(style_.background) + "\"/>\n";
        const size_t body_at = svg.size();
        svg += body_;
        for (const size_t at : body_ids_)
            svg.replace(body_at + at, ID_TAG_LEN, tag);
        svg += "</svg>\n";
        return svg;
    }

   private:
    void indent(int n) { body_.append(static_cast<size_t>(std::max(n, 0)), ' '); }

    void class_attr(std::string_view cls)
    {
        if (cls.empty())
            return;
        body_ += " class=\"";
        body_ += cls;
        body_ += "\"";
    }

    void put_paint(const VectorPaint& p)
    {
        switch (p.kind)
        {
            case PaintKind::None:
                body_ += "none";
                break;
            case PaintKind::Rgb:
                body_ += hex(p.color);
                break;
            case PaintKind::CurrentColor:
                body_ += "currentColor";
                break;
            case PaintKind::Gradient:
                body_ += "url(#";
                put_id(body_, body_ids_, "fg", p.gradient);
                body_ += ")";
                break;
            case PaintKind::Unset:
                break;
        }
    }

    // An id ends in a tag that differs between files, so that several of them can be
    // pasted into one HTML page, where the first definition of an id is used by all.
    // The tag comes from the content, which is not known yet: its place is noted.
    static constexpr size_t ID_TAG_LEN = 8;
    static void put_id(std::string& out, std::vector<size_t>& places, const char* kind, int id)
    {
        out += kind;
        out += std::to_string(id);
        out += '-';
        places.push_back(out.size());
        out.append(ID_TAG_LEN, '0');
    }

    // FNV-1a of everything drawn: the same figure gives the same file.
    [[nodiscard]] std::string id_tag(uint32_t w, uint32_t h) const
    {
        uint64_t   hash = 14695981039346656037ull;
        const auto add  = [&hash](std::string_view s)
        {
            for (const char c : s)
                hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        };
        add(std::to_string(w) + "x" + std::to_string(h));
        add(defs_);
        add(body_);
        std::string tag(ID_TAG_LEN, '0');
        for (size_t i = 0; i < ID_TAG_LEN; ++i)
            tag[i] = "0123456789abcdef"[(hash >> (60 - 4 * i)) & 0xF];
        return tag;
    }

    // Presentation attributes in the exporter's fixed order.
    void style_attrs(const VectorStyle& s)
    {
        if (s.color)
            body_ += " color=\"" + hex(*s.color) + "\"";
        if (s.fill.kind != PaintKind::Unset)
        {
            body_ += " fill=\"";
            put_paint(s.fill);
            body_ += "\"";
        }
        body_ += opacity_attr("fill-opacity", s.fill_opacity);
        if (s.stroke.kind != PaintKind::Unset)
        {
            body_ += " stroke=\"";
            put_paint(s.stroke);
            body_ += "\"";
        }
        const std::string width =
            s.stroke_width >= 0.0f ? " stroke-width=\"" + num(s.stroke_width) + "\"" : "";
        if (s.opacity_before_width)
            body_ += opacity_attr("stroke-opacity", s.stroke_opacity) + width;
        else
            body_ += width + opacity_attr("stroke-opacity", s.stroke_opacity);
        if (s.join == VectorLineJoin::Round)
            body_ += " stroke-linejoin=\"round\"";
        if (s.cap == VectorLineCap::Round)
            body_ += " stroke-linecap=\"round\"";
        else if (s.cap == VectorLineCap::Butt)
            body_ += " stroke-linecap=\"butt\"";
        if (!s.dash.empty())
        {
            body_ += " stroke-dasharray=\"";
            for (size_t i = 0; i < s.dash.size(); ++i)
            {
                if (i > 0)
                    body_ += ',';
                vector_put_num(body_, s.dash[i]);
            }
            body_ += "\"";
        }
        body_ += opacity_attr("opacity", s.opacity);
        if (s.crisp_edges)
            body_ += " shape-rendering=\"crispEdges\"";
    }

    void finish_element(const VectorStyle& s)
    {
        style_attrs(s);
        body_ += "/>\n";
    }

    void note_text(std::string_view text, bool bold)
    {
        UsedText& used = used_[bold ? 1 : 0];
        for (const uint32_t cp : utf8_codepoints(text))
        {
            if (cp < 128)
            {
                if (used.ascii_seen[cp])
                    continue;
                used.ascii_seen[cp] = true;
            }
            used.codepoints.push_back(cp);
        }
    }

    // ` textLength=".." lengthAdjust="spacingAndGlyphs"` pinning `text` to the Inter
    // advance the layout used, so fallback fonts cannot overflow fitted space.
    // Nothing for text Inter does not fully cover: its width is only an estimate.
    void text_length_attr(std::string_view text, float em_px, bool bold)
    {
        note_text(text, bold);
        if (!style_.fit_text_length || !inter_covers(text, bold))
            return;
        const float w = inter_text_width(text, em_px, bold);
        if (w > 0.0f)
            body_ += " textLength=\"" + num(w) + "\" lengthAdjust=\"spacingAndGlyphs\"";
    }

    const SvgStyle&     style_;
    std::string         defs_;
    std::string         body_;
    std::vector<size_t> defs_ids_;   // where the tag of an id goes, see put_id()
    std::vector<size_t> body_ids_;
    int                 next_id_ = 0;
    std::vector<int>    group_indents_;
    // Every codepoint of emitted <text> content.
    struct UsedText
    {
        std::vector<uint32_t> codepoints;
        std::array<bool, 128> ascii_seen{};
    };
    std::array<UsedText, 2> used_;   // regular, bold
};

}   // anonymous namespace

// ─── SvgExporter ────────────────────────────────────────────────────────────

std::string SvgExporter::to_string(const Figure& figure)
{
    return to_string(figure, default_svg_style_for(figure));
}

std::string SvgExporter::to_string(const Figure& figure, const SvgStyle& style)
{
    return svg_export_to_string(figure, style, SvgExportHost{});
}

std::string svg_export_to_string(const Figure&        figure,
                                 const SvgStyle&      style,
                                 const SvgExportHost& host)
{
    // The scene is recorded once into a draw list; the SVG writer reads the list.
    DrawList         list;
    DrawListRecorder recorder(list, "SVG");
    draw_vector_scene(figure, style, host, recorder);
    SvgWriter writer(style);
    list.replay(writer);
    return writer.document(figure.width(), figure.height());
}

bool SvgExporter::write_svg(const std::string& path, const Figure& figure)
{
    return write_svg(path, figure, default_svg_style_for(figure));
}

bool SvgExporter::write_svg(const std::string& path, const Figure& figure, const SvgStyle& style)
{
    return svg_export_write(path, figure, style, SvgExportHost{});
}

bool svg_export_write(const std::string&   path,
                      const Figure&        figure,
                      const SvgStyle&      style,
                      const SvgExportHost& host)
{
    const std::string content = svg_export_to_string(figure, style, host);
    return io::write_file(path, content);
}

}   // namespace spectra
