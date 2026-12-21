// draw_list.cpp - recording and replay of DrawSink calls.

#include "draw/draw_list.hpp"

#include <type_traits>
#include <unordered_map>

namespace spectra
{
namespace
{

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

// Copy `s` into the arena and return a view of the copy (deque: stable addresses).
std::string_view intern(std::deque<std::string>& arena, std::string_view s)
{
    arena.emplace_back(s);
    return arena.back();
}

}   // namespace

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
                    VectorGroup g = c.g;
                    if (g.clip >= 0)
                    {
                        if (auto it = clips.find(g.clip); it != clips.end())
                            g.clip = it->second;
                    }
                    rewrite_style(g.style, grads);
                    out.begin_group(g);
                }
                else if constexpr (std::is_same_v<T, GroupEnd>)
                {
                    out.end_group();
                }
                else if constexpr (std::is_same_v<T, PathCall>)
                {
                    VectorStyle s = c.s;
                    rewrite_style(s, grads);
                    out.path(c.indent, c.d, s);
                }
                else if constexpr (std::is_same_v<T, LineCall>)
                {
                    VectorStyle s = c.s;
                    rewrite_style(s, grads);
                    out.line(c.indent, c.x1, c.y1, c.x2, c.y2, s);
                }
                else if constexpr (std::is_same_v<T, PolygonCall>)
                {
                    VectorStyle s = c.s;
                    rewrite_style(s, grads);
                    out.polygon(c.indent, std::span<const VectorPoint>(c.pts), s);
                }
                else if constexpr (std::is_same_v<T, CircleCall>)
                {
                    VectorStyle s = c.s;
                    rewrite_style(s, grads);
                    out.circle(c.indent, c.cx, c.cy, c.r, s);
                }
                else if constexpr (std::is_same_v<T, RectCall>)
                {
                    VectorStyle s = c.s;
                    rewrite_style(s, grads);
                    out.rect(c.indent, c.x, c.y, c.w, c.h, c.rx, s);
                }
                else if constexpr (std::is_same_v<T, UseMarkerCall>)
                {
                    VectorStyle s = c.s;
                    rewrite_style(s, grads);
                    out.use_marker(c.indent, c.marker, c.x, c.y, s);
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
                    out.text(c.t);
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

void DrawList::clear()
{
    commands.clear();
    arena.clear();
}

size_t DrawList::bytes() const
{
    size_t n = commands.capacity() * sizeof(Command);
    for (const std::string& s : arena)
        n += s.capacity();
    for (const Command& cmd : commands)
    {
        std::visit(
            [&](const auto& c)
            {
                using T = std::decay_t<decltype(c)>;
                if constexpr (std::is_same_v<T, Marker>)
                    n += vec_bytes(c.parts);
                else if constexpr (std::is_same_v<T, GroupBegin>)
                    n += style_bytes(c.g.style);
                else if constexpr (std::is_same_v<T, PathCall>)
                    n += style_bytes(c.s);
                else if constexpr (std::is_same_v<T, LineCall>)
                    n += style_bytes(c.s);
                else if constexpr (std::is_same_v<T, PolygonCall>)
                    n += vec_bytes(c.pts) + style_bytes(c.s);
                else if constexpr (std::is_same_v<T, CircleCall>)
                    n += style_bytes(c.s);
                else if constexpr (std::is_same_v<T, RectCall>)
                    n += style_bytes(c.s);
                else if constexpr (std::is_same_v<T, UseMarkerCall>)
                    n += style_bytes(c.s);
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
    DrawList::GroupBegin cmd;
    cmd.g           = g;
    cmd.g.style.cls = intern(list.arena, g.style.cls);
    cmd.g.data_type = intern(list.arena, g.data_type);
    if (g.tooltip)
        cmd.g.tooltip = intern(list.arena, *g.tooltip);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::end_group()
{
    list.commands.push_back(DrawList::GroupEnd{});
}

void DrawListRecorder::path(int indent, std::string_view d, const VectorStyle& s)
{
    DrawList::PathCall cmd;
    cmd.indent = indent;
    cmd.d      = intern(list.arena, d);
    cmd.s      = s;
    cmd.s.cls  = intern(list.arena, s.cls);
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
    cmd.s      = s;
    cmd.s.cls  = intern(list.arena, s.cls);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::polygon(int indent, std::span<const VectorPoint> pts, const VectorStyle& s)
{
    DrawList::PolygonCall cmd;
    cmd.indent = indent;
    cmd.pts.assign(pts.begin(), pts.end());
    cmd.s     = s;
    cmd.s.cls = intern(list.arena, s.cls);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::circle(int indent, double cx, double cy, double r, const VectorStyle& s)
{
    DrawList::CircleCall cmd;
    cmd.indent = indent;
    cmd.cx     = cx;
    cmd.cy     = cy;
    cmd.r      = r;
    cmd.s      = s;
    cmd.s.cls  = intern(list.arena, s.cls);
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
    cmd.s      = s;
    cmd.s.cls  = intern(list.arena, s.cls);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::use_marker(int indent, int marker, double x, double y, const VectorStyle& s)
{
    DrawList::UseMarkerCall cmd;
    cmd.indent = indent;
    cmd.marker = marker;
    cmd.x      = x;
    cmd.y      = y;
    cmd.s      = s;
    cmd.s.cls  = intern(list.arena, s.cls);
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
    cmd.cls       = intern(list.arena, cls);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::text(const VectorText& t)
{
    DrawList::TextCall cmd;
    cmd.t      = t;
    cmd.t.text = intern(list.arena, t.text);
    cmd.t.cls  = intern(list.arena, t.cls);
    list.commands.push_back(std::move(cmd));
}

void DrawListRecorder::note_skipped_series(std::string_view type_name,
                                           std::string_view label,
                                           std::string_view reason)
{
    DrawList::SkippedSeries cmd;
    cmd.type_name = intern(list.arena, type_name);
    cmd.label     = intern(list.arena, label);
    cmd.reason    = intern(list.arena, reason);
    list.commands.push_back(std::move(cmd));
}

const char* DrawListRecorder::format_name() const
{
    return fmt;
}

}   // namespace spectra