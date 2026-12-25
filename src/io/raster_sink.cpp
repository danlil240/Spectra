#include "io/raster_sink.hpp"

#include <algorithm>
#include <cmath>

namespace spectra
{

namespace
{

constexpr int   SUBROWS = 4;   // samples of a pixel's height; its width is exact
constexpr float OPAQUE  = 65535.0f;

struct Edge
{
    double x0, y0, x1, y1;   // y0 < y1
    int    winding;
};

// The subpaths of path data in figure pixels.
struct Shape final : public PathSink
{
    struct Part
    {
        std::vector<VectorPoint> points;
        bool                     closed = false;
    };
    std::vector<Part> parts;

    void move_to(double x, double y) override { parts.push_back({{{x, y}}, false}); }
    void line_to(double x, double y) override
    {
        if (parts.empty())
            return;
        if (parts.back().closed)   // goes on from where the closed one started
            parts.push_back({{parts.back().points.front()}, false});
        parts.back().points.push_back({x, y});
    }
    void close() override
    {
        if (!parts.empty())
            parts.back().closed = true;
    }
};

}   // namespace

RasterSink::RasterSink(const Rect& area, double scale)
    : area_(area), scale_(scale),
      width_(static_cast<uint32_t>(std::max(1.0, std::ceil(area.w * scale)))),
      height_(static_cast<uint32_t>(std::max(1.0, std::ceil(area.h * scale)))),
      rgba_(size_t{width_} * height_ * 4, 0), mask_(size_t{width_} * height_, 0)
{
    groups_.push_back({{}, Box{0, 0, static_cast<int>(width_), static_cast<int>(height_)}});
    begin_mask();
}

std::vector<uint8_t> RasterSink::pixels() const
{
    std::vector<uint8_t> out(rgba_.size(), 0);
    for (size_t i = 0; i < rgba_.size(); i += 4)
    {
        const uint32_t alpha = rgba_[i + 3];
        if (alpha == 0)
            continue;
        for (size_t k = 0; k < 3; ++k)
            out[i + k] =
                static_cast<uint8_t>(std::min(255u, (rgba_[i + k] * 255u + alpha / 2) / alpha));
        out[i + 3] = static_cast<uint8_t>((alpha * 255u + 32767u) / 65535u);
    }
    return out;
}

// ─── Definitions and groups ─────────────────────────────────────────────────

int RasterSink::define_clip_rect(double x, double y, double w, double h)
{
    const VectorPoint a     = to_picture(x, y);
    const VectorPoint b     = to_picture(x + w, y + h);
    const auto        pixel = [](double v, uint32_t size)
    { return static_cast<int>(std::lround(std::clamp(v, 0.0, static_cast<double>(size)))); };
    clips_.push_back(
        {pixel(a.x, width_), pixel(a.y, height_), pixel(b.x, width_), pixel(b.y, height_)});
    return static_cast<int>(clips_.size()) - 1;
}

int RasterSink::define_linear_gradient(double       x1,
                                       double       y1,
                                       double       x2,
                                       double       y2,
                                       const Color& color,
                                       float        a0,
                                       float        a1)
{
    const VectorPoint a      = to_picture(x1, y1);
    const VectorPoint b      = to_picture(x2, y2);
    const double      dx     = b.x - a.x;
    const double      dy     = b.y - a.y;
    const double      length = dx * dx + dy * dy;
    const double      k      = length > 0.0 ? 1.0 / length : 0.0;
    gradients_.push_back({a.x, a.y, dx * k, dy * k, color, a0, a1});
    return static_cast<int>(gradients_.size()) - 1;
}

void RasterSink::define_marker(int id, std::span<const MarkerPart> parts)
{
    markers_[id].assign(parts.begin(), parts.end());
    stamps_.erase(id);
}

void RasterSink::begin_group(const VectorGroup& g)
{
    Group group{resolve_style(groups_.back().style, g.style), groups_.back().clip};
    if (g.clip >= 0 && static_cast<size_t>(g.clip) < clips_.size())
    {
        const Box& c  = clips_[static_cast<size_t>(g.clip)];
        group.clip.x0 = std::max(group.clip.x0, c.x0);
        group.clip.y0 = std::max(group.clip.y0, c.y0);
        group.clip.x1 = std::min(group.clip.x1, c.x1);
        group.clip.y1 = std::min(group.clip.y1, c.y1);
    }
    groups_.push_back(std::move(group));
}

void RasterSink::end_group()
{
    if (groups_.size() > 1)
        groups_.pop_back();
}

// ─── Pixels ─────────────────────────────────────────────────────────────────

void RasterSink::blend(int x, int y, const Ink& ink, float coverage)
{
    float alpha = ink.alpha;
    if (ink.gradient)
    {
        const Gradient& g  = *ink.gradient;
        const double    at = std::clamp((x + 0.5 - g.x) * g.dx + (y + 0.5 - g.y) * g.dy, 0.0, 1.0);
        alpha *= g.a0 + (g.a1 - g.a0) * static_cast<float>(at);
    }
    const float a = std::clamp(alpha * coverage, 0.0f, 1.0f);
    if (!(a > 0.0f))
        return;
    uint16_t*   p         = &rgba_[(static_cast<size_t>(y) * width_ + static_cast<size_t>(x)) * 4];
    const float source[4] = {ink.color.r, ink.color.g, ink.color.b, 1.0f};
    for (int k = 0; k < 4; ++k)
        p[k] = static_cast<uint16_t>(std::min(OPAQUE,
                                              std::clamp(source[k], 0.0f, 1.0f) * a * OPAQUE
                                                  + static_cast<float>(p[k]) * (1.0f - a) + 0.5f));
}

void RasterSink::begin_mask()
{
    touched_ = {static_cast<int>(width_), static_cast<int>(height_), 0, 0};
}

void RasterSink::cover(int x, int y, float coverage)
{
    uint8_t& m = mask_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)];
    m = std::max(m, static_cast<uint8_t>(std::clamp(coverage, 0.0f, 1.0f) * 255.0f + 0.5f));
    touched_.x0 = std::min(touched_.x0, x);
    touched_.y0 = std::min(touched_.y0, y);
    touched_.x1 = std::max(touched_.x1, x + 1);
    touched_.y1 = std::max(touched_.y1, y + 1);
}

void RasterSink::paint_mask(const Ink& ink)
{
    for (int y = touched_.y0; y < touched_.y1; ++y)
    {
        uint8_t* row = &mask_[static_cast<size_t>(y) * width_];
        for (int x = touched_.x0; x < touched_.x1; ++x)
        {
            if (row[x] == 0)
                continue;
            blend(x, y, ink, static_cast<float>(row[x]) / 255.0f);
            row[x] = 0;
        }
    }
    begin_mask();
}

// Nonzero winding, as SVG fills by default.
void RasterSink::cover_polygons(const std::vector<Subpath>& shape)
{
    for (const Subpath& s : shape)
        for (const VectorPoint& p : s.points)
            if (!std::isfinite(p.x) || !std::isfinite(p.y))
                return;
    std::vector<Edge> edges;
    double            top    = height_;
    double            bottom = 0.0;
    double            left   = width_;
    double            right  = 0.0;
    for (const Subpath& s : shape)
    {
        const size_t n = s.points.size();
        for (size_t i = 0; n > 2 && i < n; ++i)
        {
            VectorPoint a = s.points[i];
            VectorPoint b = s.points[(i + 1) % n];
            if (a.y == b.y)
                continue;
            const int winding = a.y < b.y ? 1 : -1;
            if (winding < 0)
                std::swap(a, b);
            edges.push_back({a.x, a.y, b.x, b.y, winding});
            top    = std::min(top, a.y);
            bottom = std::max(bottom, b.y);
            left   = std::min({left, a.x, b.x});
            right  = std::max({right, a.x, b.x});
        }
    }
    if (edges.empty())
        return;
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.y0 < b.y0; });

    // The part of the picture to draw in.
    const Box&         group = groups_.back().clip;
    const Box          clip{std::max(group.x0, static_cast<int>(std::floor(std::max(left, 0.0)))),
                   std::max(group.y0, static_cast<int>(std::floor(std::max(top, 0.0)))),
                   std::min(group.x1, static_cast<int>(std::ceil(std::clamp(right, 0.0, 1e9)))),
                   std::min(group.y1, static_cast<int>(std::ceil(std::clamp(bottom, 0.0, 1e9))))};
    std::vector<float> row(static_cast<size_t>(std::max(0, clip.x1 - clip.x0)), 0.0f);
    std::vector<const Edge*>            active;
    std::vector<std::pair<double, int>> crossings;
    size_t                              next = 0;
    for (int y = clip.y0; y < clip.y1 && !row.empty(); ++y)
    {
        int used0 = clip.x1;
        int used1 = clip.x0;
        for (int sub = 0; sub < SUBROWS; ++sub)
        {
            const double at = y + (sub + 0.5) / SUBROWS;
            while (next < edges.size() && edges[next].y0 <= at)
                active.push_back(&edges[next++]);
            std::erase_if(active, [at](const Edge* e) { return e->y1 <= at; });
            crossings.clear();
            for (const Edge* e : active)
                crossings.emplace_back(e->x0 + (at - e->y0) / (e->y1 - e->y0) * (e->x1 - e->x0),
                                       e->winding);
            std::sort(crossings.begin(), crossings.end());
            int winding = 0;
            for (size_t i = 0; i + 1 < crossings.size(); ++i)
            {
                winding += crossings[i].second;
                const double from = std::max(crossings[i].first, static_cast<double>(clip.x0));
                const double to   = std::min(crossings[i + 1].first, static_cast<double>(clip.x1));
                if (winding == 0 || !(to > from))
                    continue;
                const int first = static_cast<int>(from);
                const int last  = std::min(static_cast<int>(to), clip.x1 - 1);
                for (int x = first; x <= last; ++x)
                    row[static_cast<size_t>(x - clip.x0)] += static_cast<float>(
                        (std::min(to, x + 1.0) - std::max(from, static_cast<double>(x))) / SUBROWS);
                used0 = std::min(used0, first);
                used1 = std::max(used1, last + 1);
            }
        }
        for (int x = used0; x < used1; ++x)
        {
            float& c = row[static_cast<size_t>(x - clip.x0)];
            if (c > 0.0f)
                cover(x, y, c);
            c = 0.0f;
        }
    }
}

// Coverage by the distance to the segment.  An end without a cap is cut off.
void RasterSink::cover_segment(VectorPoint a, VectorPoint b, double half, bool cap_a, bool cap_b)
{
    // A line thinner than a pixel covers less of it.
    const double strength = std::min(1.0, 2.0 * half);
    half                  = std::max(half, 0.5);
    const double dx       = b.x - a.x;
    const double dy       = b.y - a.y;
    const double length   = std::hypot(dx, dy);
    if (!std::isfinite(length) || (length == 0.0 && !cap_a && !cap_b))
        return;
    const double reach = half + 1.0;
    const Box&   clip  = groups_.back().clip;
    const auto   from  = [](double v, int least)
    { return static_cast<int>(std::max(std::floor(v), static_cast<double>(least))); };
    const auto to = [](double v, int most)
    { return static_cast<int>(std::min(std::ceil(v), static_cast<double>(most))); };
    const int    y0     = from(std::min(a.y, b.y) - reach, clip.y0);
    const int    y1     = to(std::max(a.y, b.y) + reach, clip.y1);
    const double left   = std::min(a.x, b.x) - reach;
    const double right  = std::max(a.x, b.x) + reach;
    const double across = std::abs(dy) > 1e-9 ? reach * length / std::abs(dy) + 1.0 : 0.0;
    for (int y = y0; y < y1; ++y)
    {
        double lo = left;
        double hi = right;
        if (across > 0.0)   // only near the line, not its whole box
        {
            const double x = a.x + (y + 0.5 - a.y) / dy * dx;
            lo             = std::max(lo, x - across);
            hi             = std::min(hi, x + across);
        }
        if (!(hi > lo))
            continue;
        const int x1 = to(hi, clip.x1);
        for (int x = from(lo, clip.x0); x < x1; ++x)
        {
            const double px    = x + 0.5 - a.x;
            const double py    = y + 0.5 - a.y;
            const double along = length > 0.0 ? (px * dx + py * dy) / length : 0.0;
            const double near  = std::clamp(along, 0.0, length);
            const double ux    = length > 0.0 ? dx / length : 1.0;
            const double uy    = length > 0.0 ? dy / length : 0.0;
            double       c     = half + 0.5 - std::hypot(px - near * ux, py - near * uy);
            if (!cap_a)
                c = std::min(c, along + 0.5);
            if (!cap_b)
                c = std::min(c, length - along + 0.5);
            if (c > 0.0)
                cover(x, y, static_cast<float>(std::min(c, 1.0) * strength));
        }
    }
}

// Corners are round: at the widths of a series no other join can be told apart.
void RasterSink::cover_stroke(const std::vector<Subpath>& shape,
                              double                      width,
                              bool                        round_caps,
                              std::span<const float>      dash)
{
    const double half   = 0.5 * width;
    double       period = 0.0;
    for (const float d : dash)
        period += std::max(0.0f, d) * scale_;
    for (const Subpath& s : shape)
    {
        const size_t n        = s.points.size();
        const size_t segments = s.closed ? n : (n > 0 ? n - 1 : 0);
        if (!(period > 0.0))
        {
            for (size_t i = 0; i < segments; ++i)
                cover_segment(s.points[i],
                              s.points[(i + 1) % n],
                              half,
                              s.closed || i > 0 || round_caps,
                              s.closed || i + 1 < segments || round_caps);
            continue;
        }
        size_t k    = 0;   // the dash (even) or gap (odd) the line is in
        double left = dash[0] * scale_;
        for (size_t i = 0; i < segments; ++i)
        {
            const VectorPoint a      = s.points[i];
            const VectorPoint b      = s.points[(i + 1) % n];
            const double      length = std::hypot(b.x - a.x, b.y - a.y);
            const auto        at     = [&](double t)
            { return VectorPoint{a.x + (b.x - a.x) * t / length, a.y + (b.y - a.y) * t / length}; };
            for (double t = 0.0; length > 0.0 && t < length;)
            {
                const double step = std::min(left, length - t);
                if (k % 2 == 0)
                    cover_segment(at(t), at(t + step), half, round_caps, round_caps);
                t += step;
                left -= step;
                if (left > 1e-9)
                    continue;
                // An odd pattern goes on with dashes and gaps swapped.
                k    = (k + 1) % (2 * dash.size());
                left = std::max(1e-6, dash[k % dash.size()] * scale_);
            }
        }
    }
}

// ─── Shapes ─────────────────────────────────────────────────────────────────

void RasterSink::paint(const std::vector<Subpath>& shape, const VectorStyle& s, bool can_fill)
{
    const ResolvedStyle r       = resolve_style(groups_.back().style, s);
    const float         opacity = std::clamp(s.opacity, 0.0f, 1.0f);
    if (can_fill && paints(r.fill))
    {
        Ink ink{paint_color(r.fill, r), r.fill_opacity * opacity};
        if (r.fill.kind == PaintKind::Gradient)
        {
            if (r.fill.gradient < 0 || static_cast<size_t>(r.fill.gradient) >= gradients_.size())
                return;
            ink.gradient = &gradients_[static_cast<size_t>(r.fill.gradient)];
            ink.color    = ink.gradient->color;
            ink.alpha    = opacity;
        }
        cover_polygons(shape);
        paint_mask(ink);
    }
    if (paints(r.stroke) && r.stroke.kind != PaintKind::Gradient && r.stroke_width > 0.0f)
    {
        cover_stroke(shape, r.stroke_width * scale_, r.cap == VectorLineCap::Round, r.dash);
        paint_mask({paint_color(r.stroke, r), r.stroke_opacity * opacity});
    }
}

void RasterSink::path(int, std::string_view d, const VectorStyle& s)
{
    Shape in;
    for_each_path_command(d, in);
    std::vector<Subpath> shape;
    shape.reserve(in.parts.size());
    for (const Shape::Part& part : in.parts)
    {
        Subpath& to = shape.emplace_back();
        to.closed   = part.closed;
        to.points.reserve(part.points.size());
        for (const VectorPoint& p : part.points)
            to.points.push_back(to_picture(p.x, p.y));
    }
    paint(shape, s, true);
}

void RasterSink::line(int, double x1, double y1, double x2, double y2, const VectorStyle& s)
{
    paint({Subpath{{to_picture(x1, y1), to_picture(x2, y2)}, false}}, s, false);
}

void RasterSink::polygon(int, std::span<const VectorPoint> pts, const VectorStyle& s)
{
    Subpath shape;
    shape.closed = true;
    for (const VectorPoint& p : pts)
        shape.points.push_back(to_picture(p.x, p.y));
    paint({std::move(shape)}, s, true);
}

void RasterSink::circle(int, double cx, double cy, double r, const VectorStyle& s)
{
    const VectorPoint at     = to_picture(cx, cy);
    const double      radius = r * scale_;
    const int         sides  = std::clamp(static_cast<int>(radius * 4.0), 12, 256);
    Subpath           shape;
    shape.closed = true;
    for (int i = 0; i < sides; ++i)
    {
        const double angle = 2.0 * 3.14159265358979323846 * i / sides;
        shape.points.push_back({at.x + radius * std::cos(angle), at.y + radius * std::sin(angle)});
    }
    paint({std::move(shape)}, s, true);
}

void RasterSink::rect(int, double x, double y, double w, double h, double, const VectorStyle& s)
{
    VectorPoint a = to_picture(x, y);
    VectorPoint b = to_picture(x + w, y + h);
    if (s.crisp_edges)   // cells side by side meet on a whole pixel
    {
        a = {std::round(a.x), std::round(a.y)};
        b = {std::round(b.x), std::round(b.y)};
    }
    paint({Subpath{{a, {b.x, a.y}, b, {a.x, b.y}}, true}}, s, true);
}

void RasterSink::image(int,
                       double                   x,
                       double                   y,
                       double                   w,
                       double                   h,
                       std::span<const uint8_t> rgba,
                       uint32_t                 px_w,
                       uint32_t                 px_h,
                       bool,
                       float opacity,
                       std::string_view)
{
    if (rgba.size() < size_t{px_w} * px_h * 4 || px_w == 0 || px_h == 0 || !(w > 0.0) || !(h > 0.0))
        return;
    const VectorPoint a    = to_picture(x, y);
    const VectorPoint b    = to_picture(x + w, y + h);
    const Box&        clip = groups_.back().clip;
    for (int py = std::max(clip.y0, static_cast<int>(std::lround(a.y)));
         py < std::min<double>(clip.y1, std::lround(b.y));
         ++py)
        for (int px = std::max(clip.x0, static_cast<int>(std::lround(a.x)));
             px < std::min<double>(clip.x1, std::lround(b.x));
             ++px)
        {
            const auto cell = [](double at, double lo, double hi, uint32_t n) {
                return std::min(n - 1,
                                static_cast<uint32_t>(std::max(0.0, (at - lo) / (hi - lo) * n)));
            };
            const size_t i =
                (size_t{cell(py + 0.5, a.y, b.y, px_h)} * px_w + cell(px + 0.5, a.x, b.x, px_w))
                * 4;
            blend(px,
                  py,
                  {{rgba[i] / 255.0f, rgba[i + 1] / 255.0f, rgba[i + 2] / 255.0f, 1.0f}, opacity},
                  rgba[i + 3] / 255.0f);
        }
}

// ─── Markers ────────────────────────────────────────────────────────────────

const std::vector<RasterSink::Stamp>& RasterSink::stamps(int marker)
{
    const auto known = stamps_.find(marker);
    if (known != stamps_.end())
        return known->second;
    std::vector<Stamp>& out = stamps_[marker];
    for (const MarkerPart& part : markers_[marker])
    {
        std::vector<Subpath> shape;
        if (part.kind == MarkerPart::Kind::Path)
        {
            Shape in;
            for_each_path_command(part.d, in);
            for (const Shape::Part& p : in.parts)
                shape.push_back({p.points, p.closed});
        }
        else
        {
            shape.push_back({part.points, true});
            if (part.kind == MarkerPart::Kind::Circle)
            {
                constexpr int SIDES = 48;
                shape.back().points.clear();
                for (int i = 0; i < SIDES; ++i)
                {
                    const double angle = 2.0 * 3.14159265358979323846 * i / SIDES;
                    shape.back().points.push_back(
                        {part.radius * std::cos(angle), part.radius * std::sin(angle)});
                }
            }
        }
        double extent = 0.0;
        for (const Subpath& p : shape)
            for (const VectorPoint& q : p.points)
                extent = std::max({extent, std::abs(q.x), std::abs(q.y)});
        const int radius =
            static_cast<int>(std::ceil((extent + 0.5 * part.stroke_width) * scale_)) + 1;

        // Drawn by a sink of the stamp's size.
        const double size = (2 * radius + 1) / scale_;
        RasterSink   sink(Rect{0.0f, 0.0f, static_cast<float>(size), static_cast<float>(size)},
                        scale_);
        for (Subpath& p : shape)
            for (VectorPoint& q : p.points)
                q = {(q.x) * scale_ + radius + 0.5, (q.y) * scale_ + radius + 0.5};
        if (part.filled)
            sink.cover_polygons(shape);
        else
            sink.cover_stroke(shape, part.stroke_width * scale_, false, {});

        Stamp stamp;
        stamp.radius      = radius;
        stamp.filled      = part.filled;
        stamp.rim         = part.rim;
        stamp.rim_white   = part.rim_white;
        stamp.rim_opacity = part.rim_opacity;
        stamp.color       = part.color;
        const size_t side = static_cast<size_t>(2 * radius + 1);
        stamp.coverage.assign(side * side, 0);
        for (size_t y = 0; y < std::min<size_t>(side, sink.height_); ++y)
            for (size_t x = 0; x < std::min<size_t>(side, sink.width_); ++x)
                stamp.coverage[y * side + x] = sink.mask_[y * sink.width_ + x];
        out.push_back(std::move(stamp));
    }
    return out;
}

void RasterSink::use_marker(int, int marker, double x, double y, const VectorStyle& s)
{
    const ResolvedStyle r       = resolve_style(groups_.back().style, s);
    const float         opacity = std::clamp(s.opacity, 0.0f, 1.0f);
    const VectorPoint   at      = to_picture(x, y);
    if (!(std::abs(at.x) < 1e6) || !(std::abs(at.y) < 1e6))
        return;
    const int  cx   = static_cast<int>(std::floor(at.x));
    const int  cy   = static_cast<int>(std::floor(at.y));
    const Box& clip = groups_.back().clip;
    for (const Stamp& stamp : stamps(marker))
    {
        Ink ink{r.color, (stamp.filled ? r.fill_opacity : r.stroke_opacity) * opacity};
        if (stamp.rim)
        {
            const float tone = stamp.rim_white ? 1.0f : 0.0f;
            ink.color        = {tone, tone, tone, 1.0f};
            ink.alpha *= stamp.rim_opacity;
        }
        else if (stamp.color)
            ink.color = *stamp.color;
        const int side = 2 * stamp.radius + 1;
        for (int py = std::max(clip.y0, cy - stamp.radius);
             py < std::min(clip.y1, cy + stamp.radius + 1);
             ++py)
        {
            const uint8_t* row =
                &stamp.coverage[static_cast<size_t>((py - cy + stamp.radius) * side)];
            for (int px = std::max(clip.x0, cx - stamp.radius);
                 px < std::min(clip.x1, cx + stamp.radius + 1);
                 ++px)
                if (const uint8_t c = row[px - cx + stamp.radius])
                    blend(px, py, ink, static_cast<float>(c) / 255.0f);
        }
    }
}

}   // namespace spectra
