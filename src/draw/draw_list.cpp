// draw_list.cpp - recording and replay of DrawSink calls.

#include "draw/draw_list.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>
#include <unordered_map>

namespace spectra
{
namespace
{

// The arena grows in chunks of at least this size (a longer string gets a
// chunk of its own).
constexpr size_t kArenaChunk = 64u * 1024u;

// Approximate heap bytes held by a std::vector member (capacity * element size).
template <class V>
size_t vec_bytes(const V& v)
{
    return v.capacity() * sizeof(typename V::value_type);
}

// The heap a recorded style holds (its dash pattern; the strings live in the arena).
size_t style_bytes(const VectorStyle& s)
{
    return vec_bytes(s.dash);
}

// Rewrite one gradient reference to the handle the target sink returned.
void rewrite_gradient(VectorPaint& p, const std::unordered_map<int, int>& recorded_to_target)
{
    if (p.kind == PaintKind::Gradient)
    {
        if (auto it = recorded_to_target.find(p.gradient); it != recorded_to_target.end())
            p.gradient = it->second;
    }
}

void rewrite_style(VectorStyle& s, const std::unordered_map<int, int>& recorded_to_target)
{
    rewrite_gradient(s.fill, recorded_to_target);
    rewrite_gradient(s.stroke, recorded_to_target);
}

bool same_color(const Color& x, const Color& y)
{
    return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
}

bool same_paint(const VectorPaint& x, const VectorPaint& y)
{
    return x.kind == y.kind && same_color(x.color, y.color) && x.gradient == y.gradient;
}

// Field-by-field style equality for the pool: cls and dash by content, the
// optional colour by has_value + value, every other field by ==.
bool same_style(const VectorStyle& x, const VectorStyle& y)
{
    return x.cls == y.cls && x.color.has_value() == y.color.has_value()
           && (!x.color.has_value() || same_color(*x.color, *y.color)) && same_paint(x.fill, y.fill)
           && x.fill_opacity == y.fill_opacity && same_paint(x.stroke, y.stroke)
           && x.stroke_width == y.stroke_width && x.stroke_opacity == y.stroke_opacity
           && x.join == y.join && x.cap == y.cap && x.dash == y.dash && x.opacity == y.opacity
           && x.crisp_edges == y.crisp_edges && x.opacity_before_width == y.opacity_before_width;
}

}   // namespace

// Append `s` to the arena and return a view of the copy.  Chunked storage:
// the string goes into the current chunk when it fits, else a new chunk starts
// (chunk buffers never move, so recorded views stay valid).  Plain append, for
// the large unique strings (path data, text bodies, tooltips).
std::string_view DrawList::append(std::string_view s)
{
    if (s.empty())
        return std::string_view{};
    if (s.size() > chunk_cap - chunk_used)
    {
        const size_t cap = std::max(kArenaChunk, s.size());
        chunks.push_back(std::make_unique<char[]>(cap));
        chunk_used = 0;
        chunk_cap  = cap;
        arena_bytes += cap;
    }
    char* dst = chunks.back().get() + chunk_used;
    std::memcpy(dst, s.data(), s.size());
    chunk_used += s.size();
    return std::string_view(dst, s.size());
}

// Deduplicated intern for the short names (style cls, group data_type, image
// cls, text cls, note_skipped_series strings): one arena entry per distinct
// name.  An empty name stays an empty view (no arena entry); the previous
// name is checked first (consecutive calls usually share one class).
std::string_view DrawList::intern_name(std::string_view s)
{
    if (s.empty())
        return std::string_view{};
    if (s == last_name)
        return last_name;
    if (auto it = names.find(s); it != names.end())
    {
        last_name = *it;
        return *it;
    }
    const std::string_view v = append(s);
    names.insert(v);
    last_name = v;
    return v;
}

uint32_t DrawList::record_style(const VectorStyle& s)
{
    if (!styles.empty() && same_style(styles.back(), s))
        return static_cast<uint32_t>(styles.size() - 1);
    styles.push_back(s);
    styles.back().cls = intern_name(s.cls);
    return static_cast<uint32_t>(styles.size() - 1);
}

void DrawList::replay(DrawSink& out) const
{
    std::unordered_map<int, int> clips;   // recorded clip handle -> target sink's handle
    std::unordered_map<int, int> grads;   // recorded gradient handle -> target sink's handle

    for (const Command& cmd : commands)
    {
        std::visit(
            [&](const auto& c)
            {
                using T = std::decay_t<decltype(c)>;
                if constexpr (std::is_same_v<T, ClipRect>)
                {
                    clips[c.handle] = out.define_clip_rect(c.x, c.y, c.w, c.h);
                }
                else if constexpr (std::is_same_v<T, LinearGradient>)
                {
                    grads[c.handle] =
                        out.define_linear_gradient(c.x1, c.y1, c.x2, c.y2, c.color, c.a0, c.a1);
                }
                else if constexpr (std::is_same_v<T, Marker>)
                {
                    out.define_marker(c.id, std::span<const MarkerPart>(c.parts));
                }
                else if constexpr (std::is_same_v<T, GroupBegin>)
                {
                    VectorGroup g = groups[c.idx];
                    if (!clips.empty() && g.clip >= 0)
                    {
                        if (auto it = clips.find(g.clip); it != clips.end())
                            g.clip = it->second;
                    }
                    if (!grads.empty())
                        rewrite_style(g.style, grads);
                    out.begin_group(g);
                }
                else if constexpr (std::is_same_v<T, GroupEnd>)
                {
                    out.end_group();
                }
                else if constexpr (std::is_same_v<T, PathCall>)
                {
                    if (grads.empty())
                        out.path(c.indent, c.d, styles[c.style]);
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        out.path(c.indent, c.d, s);
                    }
                }
                else if constexpr (std::is_same_v<T, LineCall>)
                {
                    if (grads.empty())
                        out.line(c.indent, c.x1, c.y1, c.x2, c.y2, styles[c.style]);
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        out.line(c.indent, c.x1, c.y1, c.x2, c.y2, s);
                    }
                }
                else if constexpr (std::is_same_v<T, PolygonCall>)
                {
                    const std::span<const VectorPoint> pts(points.data() + c.first, c.count);
                    if (grads.empty())
                        out.polygon(c.indent, pts, styles[c.style]);
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        out.polygon(c.indent, pts, s);
                    }
                }
                else if constexpr (std::is_same_v<T, CircleCall>)
                {
                    if (grads.empty())
                        out.circle(c.indent, c.cx, c.cy, c.r, styles[c.style]);
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        out.circle(c.indent, c.cx, c.cy, c.r, s);
                    }
                }
                else if constexpr (std::is_same_v<T, RectCall>)
                {
                    if (grads.empty())
                        out.rect(c.indent, c.x, c.y, c.w, c.h, c.rx, styles[c.style]);
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        out.rect(c.indent, c.x, c.y, c.w, c.h, c.rx, s);
                    }
                }
                else if constexpr (std::is_same_v<T, MarkerRun>)
                {
                    if (grads.empty())
                    {
                        const VectorStyle& st = styles[c.style];
                        for (uint32_t i = 0; i < c.count; ++i)
                        {
                            const VectorPoint& p = points[c.first + i];
                            out.use_marker(c.indent, c.marker, p.x, p.y, st);
                        }
                    }
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        for (uint32_t i = 0; i < c.count; ++i)
                        {
                            const VectorPoint& p = points[c.first + i];
                            out.use_marker(c.indent, c.marker, p.x, p.y, s);
                        }
                    }
                }
                else if constexpr (std::is_same_v<T, MarkerSeriesCall>)
                {
                    const MarkerSeries& ms = marker_series[c.idx];
                    if (grads.empty())
                        out.marker_series(c.indent, c.marker, ms, styles[c.style]);
                    else
                    {
                        VectorStyle s = styles[c.style];
                        rewrite_style(s, grads);
                        out.marker_series(c.indent, c.marker, ms, s);
                    }
                }
                else if constexpr (std::is_same_v<T, ImageCall>)
                {
                    out.image(c.indent,
                              c.x,
                              c.y,
                              c.w,
                              c.h,
                              std::span<const uint8_t>(c.rgba),
                              c.px_w,
                              c.px_h,
                              c.pixelated,
                              c.opacity,
                              c.cls);
                }
                else if constexpr (std::is_same_v<T, TextCall>)
                {
                    out.text(texts[c.idx]);
                }
                else if constexpr (std::is_same_v<T, SkippedSeries>)
                {
                    out.note_skipped_series(c.type_name, c.label, c.reason);
                }
            },
            cmd);
    }
}

size_t DrawList::size() const
{
    return commands.size();
}

bool DrawList::empty() const
{
    return commands.empty();
}

size_t DrawList::style_count() const
{
    return styles.size();
}

void DrawList::clear()
{
    commands.clear();
    chunks.clear();
    chunk_used  = 0;
    chunk_cap   = 0;
    arena_bytes = 0;
    names.clear();
    last_name = std::string_view{};
    points.clear();
    styles.clear();
    groups.clear();
    texts.clear();
    marker_series.clear();
}

size_t DrawList::bytes() const
{
    size_t n = commands.capacity() * sizeof(Command);
    n += arena_bytes;
    n += points.capacity() * sizeof(VectorPoint);
    n += styles.capacity() * sizeof(VectorStyle);
    for (const VectorStyle& st : styles)
        n += vec_bytes(st.dash);
    n += groups.capacity() * sizeof(VectorGroup);
    n += texts.capacity() * sizeof(VectorText);
    n += marker_series.capacity() * sizeof(MarkerSeries);
    for (const Command& cmd : commands)
    {
        std::visit(
            [&](const auto& c)
            {
                using T = std::decay_t<decltype(c)>;
                if constexpr (std::is_same_v<T, Marker>)
                    n += vec_bytes(c.parts);
                else if constexpr (std::is_same_v<T, GroupBegin>)
                    n += style_bytes(groups[c.idx].style);
                else if constexpr (std::is_same_v<T, ImageCall>)
                    n += vec_bytes(c.rgba);
            },
            cmd);
    }
    return n;
}

int DrawListRecorder::define_clip_rect(double x, double y, double w, double h)
{
    const int handle = next_clip++;
    list.commands.push_back(DrawList::ClipRect{handle, x, y, w, h});
    return handle;
}

int DrawListRecorder::define_linear_gradient(double       x1,
                                             double       y1,
                                             double       x2,
                                             double       y2,
                                             const Color& color,
                                             float        a0,
                                             float        a1)
{
    const int handle = next_grad++;
    list.commands.push_back(DrawList::LinearGradient{handle, x1, y1, x2, y2, color, a0, a1});
    return handle;
}

void DrawListRecorder::define_marker(int id, std::span<const MarkerPart> parts)
{
    DrawList::Marker cmd;
    cmd.id = id;
    cmd.parts.assign(parts.begin(), parts.end());
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::begin_group(const VectorGroup& g)
{
    list.groups.emplace_back(g);
    VectorGroup& out = list.groups.back();
    out.style.cls    = list.intern_name(g.style.cls);
    out.data_type    = list.intern_name(g.data_type);
    if (g.tooltip)
        out.tooltip = list.append(*g.tooltip);
    list.commands.push_back(DrawList::GroupBegin{static_cast<uint32_t>(list.groups.size() - 1)});
}

void DrawListRecorder::end_group()
{
    list.commands.push_back(DrawList::GroupEnd{});
}

void DrawListRecorder::path(int indent, std::string_view d, const VectorStyle& s)
{
    DrawList::PathCall cmd;
    cmd.indent = indent;
    cmd.d      = list.append(d);
    cmd.style  = list.record_style(s);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::line(int                indent,
                            double             x1,
                            double             y1,
                            double             x2,
                            double             y2,
                            const VectorStyle& s)
{
    DrawList::LineCall cmd;
    cmd.indent = indent;
    cmd.x1     = x1;
    cmd.y1     = y1;
    cmd.x2     = x2;
    cmd.y2     = y2;
    cmd.style  = list.record_style(s);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::polygon(int indent, std::span<const VectorPoint> pts, const VectorStyle& s)
{
    DrawList::PolygonCall cmd;
    cmd.indent = indent;
    cmd.first  = static_cast<uint32_t>(list.points.size());
    cmd.count  = static_cast<uint32_t>(pts.size());
    list.points.insert(list.points.end(), pts.begin(), pts.end());
    cmd.style = list.record_style(s);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::circle(int indent, double cx, double cy, double r, const VectorStyle& s)
{
    DrawList::CircleCall cmd;
    cmd.indent = indent;
    cmd.cx     = cx;
    cmd.cy     = cy;
    cmd.r      = r;
    cmd.style  = list.record_style(s);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::rect(int                indent,
                            double             x,
                            double             y,
                            double             w,
                            double             h,
                            double             rx,
                            const VectorStyle& s)
{
    DrawList::RectCall cmd;
    cmd.indent = indent;
    cmd.x      = x;
    cmd.y      = y;
    cmd.w      = w;
    cmd.h      = h;
    cmd.rx     = rx;
    cmd.style  = list.record_style(s);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::use_marker(int indent, int marker, double x, double y, const VectorStyle& s)
{
    const uint32_t style = list.record_style(s);
    // Extend the previous run when it has the same indent, marker and style
    // and its points sit at the end of the pool.
    if (!list.commands.empty())
    {
        if (auto* run = std::get_if<DrawList::MarkerRun>(&list.commands.back()))
        {
            if (run->indent == indent && run->marker == marker && run->style == style
                && run->first + run->count == static_cast<uint32_t>(list.points.size()))
            {
                list.points.push_back(VectorPoint{x, y});
                ++run->count;
                return;
            }
        }
    }
    DrawList::MarkerRun cmd;
    cmd.indent = indent;
    cmd.marker = marker;
    cmd.style  = style;
    cmd.first  = static_cast<uint32_t>(list.points.size());
    cmd.count  = 1;
    list.points.push_back(VectorPoint{x, y});
    list.commands.push_back(cmd);
}

void DrawListRecorder::marker_series(int                 indent,
                                     int                 marker,
                                     const MarkerSeries& m,
                                     const VectorStyle&  s)
{
    DrawList::MarkerSeriesCall cmd;
    cmd.indent = indent;
    cmd.marker = marker;
    cmd.style  = list.record_style(s);
    cmd.idx    = static_cast<uint32_t>(list.marker_series.size());
    list.marker_series.push_back(m);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::image(int                      indent,
                             double                   x,
                             double                   y,
                             double                   w,
                             double                   h,
                             std::span<const uint8_t> rgba,
                             uint32_t                 px_w,
                             uint32_t                 px_h,
                             bool                     pixelated,
                             float                    opacity,
                             std::string_view         cls)
{
    DrawList::ImageCall cmd;
    cmd.indent = indent;
    cmd.x      = x;
    cmd.y      = y;
    cmd.w      = w;
    cmd.h      = h;
    cmd.rgba.assign(rgba.begin(), rgba.end());
    cmd.px_w      = px_w;
    cmd.px_h      = px_h;
    cmd.pixelated = pixelated;
    cmd.opacity   = opacity;
    cmd.cls       = list.intern_name(cls);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::text(const VectorText& t)
{
    list.texts.push_back(t);
    VectorText& stored = list.texts.back();
    stored.text        = list.append(t.text);
    stored.cls         = list.intern_name(t.cls);
    list.commands.push_back(DrawList::TextCall{static_cast<uint32_t>(list.texts.size() - 1)});
}

void DrawListRecorder::note_skipped_series(std::string_view type_name,
                                           std::string_view label,
                                           std::string_view reason)
{
    DrawList::SkippedSeries cmd;
    cmd.type_name = list.intern_name(type_name);
    cmd.label     = list.intern_name(label);
    cmd.reason    = list.intern_name(reason);
    list.commands.push_back(std::move(cmd));
}

const char* DrawListRecorder::format_name() const
{
    return fmt;
}

}   // namespace spectra
