#include "draw/axes3d_labels.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

#include "core/axes3d.hpp"
#include "core/axis_text_style.hpp"

namespace spectra
{

namespace
{

struct Box
{
    float x0, y0, x1, y1;
};

Box box_of(const PlacedText& t, const TextSize& size)
{
    const float x = t.halign == HAlign::Left     ? t.x
                    : t.halign == HAlign::Center ? t.x - size.w * 0.5f
                                                 : t.x - size.w;
    const float y = t.valign == VAlign::Top      ? t.y
                    : t.valign == VAlign::Middle ? t.y - size.h * 0.5f
                                                 : t.y - size.h;
    return {x, y, x + size.w, y + size.h};
}

bool overlap(const Box& a, const Box& b, float gap)
{
    return a.x0 < b.x1 + gap && a.x1 + gap > b.x0 && a.y0 < b.y1 + gap && a.y1 + gap > b.y0;
}

class Placer
{
   public:
    explicit Placer(const Rect& cell) : cell_(cell) {}

    [[nodiscard]] bool is_free(const Box& b) const
    {
        constexpr float GAP = 2.0f;
        return std::none_of(placed_.begin(),
                            placed_.end(),
                            [&](const Box& o) { return overlap(b, o, GAP); });
    }
    [[nodiscard]] bool in_cell(const Box& b) const
    {
        constexpr float TOLERANCE = 1.0f;
        return b.x0 >= cell_.x - TOLERANCE && b.x1 <= cell_.x + cell_.w + TOLERANCE
               && b.y0 >= cell_.y - TOLERANCE && b.y1 <= cell_.y + cell_.h + TOLERANCE;
    }
    void add(const Box& b) { placed_.push_back(b); }
    // An arrow, as a row of small boxes: wider at the head.
    void add_arrow(const Axes3DView::ScreenPoint& from,
                   const Axes3DView::ScreenPoint& to,
                   float                          head)
    {
        constexpr float SHAFT = 2.0f;
        const float     dx    = to.x - from.x;
        const float     dy    = to.y - from.y;
        const float     len   = std::hypot(dx, dy);
        const int       steps = std::clamp(static_cast<int>(len / SHAFT), 1, 200);
        for (int i = 0; i <= steps; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(steps);
            const float x = from.x + dx * t;
            const float y = from.y + dy * t;
            const float r = (1.0f - t) * len < head * 2.0f ? head : SHAFT;
            add({x - r, y - r, x + r, y + r});
        }
    }
    [[nodiscard]] const Rect& cell() const { return cell_; }

    // How far down `b` has to go to get below the labels in its way.
    [[nodiscard]] float shift_below(const Box& b) const
    {
        float shift = 0.0f;
        for (bool moved = true; moved;)
        {
            moved = false;
            for (const Box& o : placed_)
                if (overlap({b.x0, b.y0 + shift, b.x1, b.y1 + shift}, o, 0.0f))
                {
                    shift += o.y1 - (b.y0 + shift) + 2.0f;
                    moved = true;
                }
        }
        return shift;
    }

   private:
    Rect             cell_;
    std::vector<Box> placed_;
};

// A label's point on screen, unless it is far outside the plot.
std::optional<Axes3DView::ScreenPoint> anchor(const Axes3DView& view, const vec3& data)
{
    constexpr float MARGIN = 200.0f;
    const Rect&     vp     = view.viewport;
    const auto      p      = view.project(data);
    if (!p || !(p->x >= vp.x - MARGIN && p->x <= vp.x + vp.w + MARGIN)
        || !(p->y >= vp.y - MARGIN && p->y <= vp.y + vp.h + MARGIN))
        return std::nullopt;
    return p;
}

// Above the plot, in the margin the layout reserves for it, so the titles of
// 2D and 3D subplots line up.
void place_title(const Axes3D&      axes,
                 const Rect&        vp,
                 float              pad,
                 const Axes3DFonts& fonts,
                 Placer&            placer,
                 Axes3DLabels&      out)
{
    if (axes.get_title().empty())
        return;
    out.title = fit_axes3d_title(
        axes.get_title(),
        vp.w,
        [&](const std::string& t, LabelFont f) { return fonts.title(t, f).w; },
        fonts.ellipsis);
    if (out.title.text.empty())
        return;
    const TextSize full = fonts.title(out.title.text, out.title.font);
    const float    w    = full.w * out.title.scale;
    const float    h    = full.h * out.title.scale;
    out.title_rect      = {vp.x + (vp.w - w) * 0.5f, std::max(vp.y - h - pad, 2.0f), w, h};
    placer.add({out.title_rect.x, out.title_rect.y, out.title_rect.x + w, out.title_rect.y + h});
}

// A label whose middle is on the ray from `at` along (dx, dy), `gap` past `at`.
Axes3DLabels::ArrowLabel label_past(const Axes3DView::ScreenPoint& at,
                                    float                          dx,
                                    float                          dy,
                                    float                          gap,
                                    const TextSize&                size)
{
    const float half = std::abs(dx) * size.w * 0.5f + std::abs(dy) * size.h * 0.5f;

    Axes3DLabels::ArrowLabel label;
    label.x      = at.x + dx * (gap + half);
    label.y      = at.y + dy * (gap + half);
    label.halign = HAlign::Center;
    label.valign = VAlign::Middle;
    label.depth  = at.depth;
    return label;
}

// Where the label of `value` on axis `a` belongs.  The two horizontal axes are
// labelled along the bottom edge of the box on the near side, the vertical one
// along its leftmost edge on screen: outside the data, as in MATLAB.
vec3 tick_label_point(const Axes3DView& view, int a, double value)
{
    constexpr double OFFSET = 0.04;   // from the box, of the axis' range

    const int up = view.faces.up_axis;
    double    p[3];
    for (int i = 0; i < 3; ++i)
    {
        const auto ii = static_cast<size_t>(i);
        if (i == a)
            p[i] = value;
        else if (a == up)
            p[i] = view.faces.up_corner_hi[ii] ? view.hi[i] : view.lo[i];
        else if (i == up)
            p[i] = view.lo[i];
        else   // the near side of the other horizontal axis
            p[i] = view.faces.back_hi[ii] ? view.lo[i] - (view.hi[i] - view.lo[i]) * OFFSET
                                          : view.hi[i] + (view.hi[i] - view.lo[i]) * OFFSET;
    }
    return {p[0], p[1], p[2]};
}

// Looking straight down an axis collapses it onto a point.
bool seen_end_on(const Axes3DView& view, int a)
{
    const vec3   look       = vec3_normalize(view.camera.target - view.camera.position);
    const double look_at[3] = {look.x, look.y, look.z};
    return std::abs(look_at[a]) > 0.98;
}

// How many steps of its axis each tick is from zero, so that every second tick
// is a round number too; just counted where the steps are not even.
std::vector<long long> tick_numbers(const std::vector<double>& positions)
{
    std::vector<long long> out(positions.size());
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<long long>(i);
    if (positions.size() < 2)
        return out;
    const double step = positions[1] - positions[0];
    for (size_t i = 0; i < out.size(); ++i)
        if (!(std::abs(positions[i] - positions[0] - step * static_cast<double>(i))
              < std::abs(step) * 1e-3)
            || !(std::abs(positions[i] / step) < 1e15))
            return out;
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = std::llround(positions[i] / step);
    return out;
}

// Where the grid line of `value` on axis `a` leaves `area` (figure pixels): at the
// bottom, for the vertical axis on the left.  Nothing where it is not in there.
std::optional<Axes3DView::ScreenPoint> grid_line_end(const Axes3D&     axes,
                                                     const Axes3DView& view,
                                                     int               a,
                                                     double            value,
                                                     const Rect&       area)
{
    using Plane = Axes3D::GridPlane;
    if (!axes.grid_enabled() || !(area.w > 0.0f) || !(area.h > 0.0f))
        return std::nullopt;
    constexpr Plane PLANES[3] = {Plane::YZ, Plane::XZ, Plane::XY};   // by their normal

    const int   up  = view.faces.up_axis;
    const Rect& vp  = view.viewport;
    const auto  ndc = [](float p, float start, float size)
    { return 2.0 * (p - start) / size - 1.0; };
    const double bounds[4] = {ndc(area.x, vp.x, vp.w),
                              ndc(area.x + area.w, vp.x, vp.w),
                              ndc(area.y, vp.y, vp.h),
                              ndc(area.y + area.h, vp.y, vp.h)};

    std::optional<Axes3DView::ScreenPoint> best;
    for (const int normal : {up, up == 2 ? 1 : 2, 0})
    {
        if (normal == a || (axes.grid_planes() & PLANES[normal]) == Plane::None)
            continue;
        const int along = 3 - a - normal;
        double    p[3];
        p[a]          = value;
        p[normal]     = axes3d_box::back_plane(view.faces, normal, view.lo, view.hi);
        p[along]      = view.lo[along];
        const vec3 p0 = {p[0], p[1], p[2]};
        p[along]      = view.hi[along];
        const vec3 p1 = {p[0], p[1], p[2]};

        // The part of the line inside: every bound is linear in clip space.
        const vec4 c0    = mat4_mul_vec4(view.data_to_clip, vec4{p0 - view.origin, 1.0});
        const vec4 c1    = mat4_mul_vec4(view.data_to_clip, vec4{p1 - view.origin, 1.0});
        double     start = 0.0;
        double     end   = 1.0;
        const auto clip  = [&](double d0, double d1)
        {
            if (d0 < 0.0 && d1 < 0.0)
                end = -1.0;
            else if (d0 < 0.0)
                start = std::max(start, d0 / (d0 - d1));
            else if (d1 < 0.0)
                end = std::min(end, d0 / (d0 - d1));
        };
        clip(c0.w - 0.01, c1.w - 0.01);
        clip(c0.x - bounds[0] * c0.w, c1.x - bounds[0] * c1.w);
        clip(bounds[1] * c0.w - c0.x, bounds[1] * c1.w - c1.x);
        clip(c0.y - bounds[2] * c0.w, c1.y - bounds[2] * c1.w);
        clip(bounds[3] * c0.w - c0.y, bounds[3] * c1.w - c1.y);
        if (!(start < end))
            continue;
        for (const double t : {start, end})
        {
            const auto at = view.project(p0 + (p1 - p0) * t);
            if (at && (!best || (a == up ? at->x < best->x : at->y > best->y)))
                best = at;
        }
        if (best && normal == up)   // on the floor, like the numbers at the edge
            break;
    }
    return best;
}

// That of the axis, unless the style has one (`own`).
Color axis_text_color(const AxisArrow& arrow, const Color& own)
{
    if (axis_color_is_set(own))
        return own;
    Color c = arrow.color;
    c.a     = 220.0f / 255.0f;
    return c;
}

// For each axis whose edge is out of sight, its numbers on the grid.
using GridNumbers = std::array<std::vector<PlacedText3D>, 3>;

GridNumbers place_ticks(const Axes3D&                 axes,
                        const Axes3DView&             view,
                        const Axes3DTicks&            ticks,
                        const std::vector<AxisArrow>& arrows,
                        float                         pad,
                        float                         spacing,
                        const Axes3DFonts&            fonts,
                        Placer&                       placer,
                        Axes3DLabels&                 out)
{
    const int up     = view.faces.up_axis;
    const int second = up == 2 ? 1 : 2;   // horizontal axis (the first is x)

    GridNumbers on_grid;
    for (int a = 0; a < 3; ++a)
    {
        if (seen_end_on(view, a))
            continue;
        const auto   ai     = static_cast<size_t>(a);
        const double range  = view.hi[a] - view.lo[a];
        const double corner = view.faces.back_hi[ai] ? view.lo[a] : view.hi[a];

        struct Candidate
        {
            Axes3DLabels::TickLabel label;
            Box                     box;
            long long               number = 0;
        };
        std::vector<Candidate>       candidates;
        const TickResult&            t       = ticks[ai];
        const std::vector<long long> numbers = tick_numbers(t.positions);
        size_t                       seen    = 0;
        for (size_t i = 0; i < std::min(t.positions.size(), t.labels.size()); ++i)
        {
            const auto at = anchor(view, tick_label_point(view, a, t.positions[i]));
            if (!at)
                continue;
            seen += placer.in_cell({at->x, at->y, at->x, at->y}) ? 1 : 0;
            // The horizontal axes meet at the front corner, where both may label
            // their end ("2" next to "-2" reads as "-2 2"): it is the first one's.
            if (a == second && std::abs(t.positions[i] - corner) <= std::abs(range) * 0.1)
                continue;
            Candidate& c   = candidates.emplace_back();
            c.label.text   = t.labels[i];
            c.label.x      = a == up ? at->x - pad : at->x;
            c.label.y      = at->y;
            c.label.halign = a == up ? HAlign::Right : HAlign::Center;
            c.label.valign = a == up ? VAlign::Middle : VAlign::Top;
            c.label.depth  = at->depth;
            c.box          = box_of(c.label, fonts.tick(c.label.text));
            c.number       = numbers[i];
        }

        // Zoomed in, the edge is out of sight: the numbers go to the grid lines,
        // where these leave the plot.  In the colour of the axis, as those of two
        // axes can stand in one row there.
        if (seen < std::min<size_t>(t.positions.size(), 2))
        {
            std::vector<Candidate> lines;
            for (size_t i = 0; i < std::min(t.positions.size(), t.labels.size()); ++i)
            {
                const TextSize size = fonts.tick(t.labels[i]);
                const Rect&    vp   = view.viewport;
                const float    in_x = size.w * 0.5f + pad;
                const float    in_y = size.h * 0.5f + pad;
                const auto     at   = grid_line_end(
                    axes,
                    view,
                    a,
                    t.positions[i],
                    {vp.x + in_x, vp.y + in_y, vp.w - 2.0f * in_x, vp.h - 2.0f * in_y});
                if (!at)
                    continue;
                Candidate& c   = lines.emplace_back();
                c.label.text   = t.labels[i];
                c.label.x      = at->x;
                c.label.y      = at->y;
                c.label.halign = HAlign::Center;
                c.label.valign = VAlign::Middle;   // depth 0: in front of the data
                c.label.color  = axis_text_color(arrows[ai], axes.axis_style().tick_color);
                c.box          = box_of(c.label, size);
                c.number       = numbers[i];
            }
            if (!lines.empty())
                candidates = std::move(lines);
        }

        // All of them, or every 2nd, 5th, ... where they are too close: an even
        // step, through zero if that leaves two of them.
        long long  every = 1;
        long long  from  = 0;
        const auto kept  = [&](const Candidate& c) { return (c.number - from) % every == 0; };
        const auto fits  = [&]
        {
            const Candidate* last = nullptr;
            for (const Candidate& c : candidates)
            {
                if (!kept(c))
                    continue;
                if (last
                    && (overlap(c.box, last->box, 2.0f)
                        || std::hypot(c.label.x - last->label.x, c.label.y - last->label.y)
                               < spacing))
                    return false;
                last = &c;
            }
            return true;
        };
        for (const long long step : {1, 2, 5, 10, 20, 50, 100})
        {
            every = step;
            from  = 0;
            if (std::ranges::count_if(candidates, kept) < 2 && !candidates.empty())
                from = candidates.front().number;
            if (fits())
                break;
        }

        for (Candidate& c : candidates)
        {
            if (!kept(c))
                continue;
            // An arrow may start where the first or last label is: a little
            // lower or higher, then.
            Box&        b     = c.box;
            const float most  = b.y1 - b.y0;
            float       shift = 0.0f;
            while (std::abs(shift) <= most
                   && !placer.is_free({b.x0, b.y0 + shift, b.x1, b.y1 + shift}))
                shift = a == up && shift > 0.0f ? -shift : std::abs(shift) + 1.0f;
            b.y0 += shift;
            b.y1 += shift;
            c.label.y += shift;
            if (std::abs(shift) > most || !placer.in_cell(b))
                continue;
            placer.add(b);
            if (c.label.color)
                on_grid[ai].push_back(c.label);
            out.ticks.push_back(std::move(c.label));
        }
    }
    return on_grid;
}

// The name of a horizontal axis, outside its own tick labels and halfway along
// them where that is free.  False if there is no room for it.
bool place_name(const Axes3DView&  view,
                int                a,
                const std::string& text,
                const Color&       color,
                float              pad,
                const Axes3DFonts& fonts,
                Placer&            placer,
                Axes3DLabels&      out)
{
    if (seen_end_on(view, a))
        return false;
    const auto from = anchor(view, tick_label_point(view, a, view.lo[a]));
    const auto to   = anchor(view, tick_label_point(view, a, view.hi[a]));
    const auto middle =
        anchor(view,
               (vec3{view.lo[0], view.lo[1], view.lo[2]} + vec3{view.hi[0], view.hi[1], view.hi[2]})
                   * 0.5);
    if (!from || !to || !middle)
        return false;
    const float len = std::hypot(to->x - from->x, to->y - from->y);
    if (!(len > 1.0f))
        return false;
    // Across the edge, away from the box.
    float nx = (from->y - to->y) / len;
    float ny = (to->x - from->x) / len;
    if (nx * (middle->x - from->x) + ny * (middle->y - from->y) > 0.0f)
    {
        nx = -nx;
        ny = -ny;
    }
    const TextSize size = fonts.arrow(text);
    for (const double along : {0.5, 0.35, 0.65, 0.2, 0.8})
    {
        const double value = view.lo[a] + (view.hi[a] - view.lo[a]) * along;
        const auto   at    = anchor(view, tick_label_point(view, a, value));
        if (!at)
            continue;
        for (float gap = pad; gap < pad * 20.0f; gap += 2.0f)
        {
            Axes3DLabels::ArrowLabel label = label_past(*at, nx, ny, gap, size);
            const Box                b     = box_of(label, size);
            if (!placer.in_cell(b))
                break;
            if (!placer.is_free(b))
                continue;
            label.text  = text;
            label.color = color;
            placer.add(b);
            out.arrows.push_back(std::move(label));
            return true;
        }
    }
    return false;
}

// The name of an axis whose edge is out of sight: beside one of its numbers on
// the grid, the middle one if there is room.
bool place_name_on_grid(const std::vector<PlacedText3D>& numbers,
                        bool                             vertical,
                        const std::string&               text,
                        const Color&                     color,
                        float                            pad,
                        const Axes3DFonts&               fonts,
                        Placer&                          placer,
                        Axes3DLabels&                    out)
{
    const TextSize size = fonts.arrow(text);
    for (size_t i = 0; i < numbers.size(); ++i)
    {
        const PlacedText3D&           number = numbers[(numbers.size() / 2 + i) % numbers.size()];
        const TextSize                own    = fonts.tick(number.text);
        const Axes3DView::ScreenPoint at{number.x, number.y, number.depth};

        Axes3DLabels::ArrowLabel label =
            vertical ? label_past(at, 1.0f, 0.0f, own.w * 0.5f + pad, size)
                     : label_past(at, 0.0f, -1.0f, own.h * 0.5f + pad, size);
        const Box b = box_of(label, size);
        if (!placer.is_free(b) || !placer.in_cell(b))
            continue;
        label.text  = text;
        label.color = color;
        placer.add(b);
        out.arrows.push_back(std::move(label));
        return true;
    }
    return false;
}

// The names of the axes: beside their own tick labels.  The vertical axis has
// its arrow there; the arrows of the others get the letter if that is not
// already the name.
void place_names(const Axes3D&                 axes,
                 const Axes3DView&             view,
                 const Axes3DTicks&            ticks,
                 const std::vector<AxisArrow>& arrows,
                 const GridNumbers&            on_grid,
                 float                         pad,
                 const Axes3DFonts&            fonts,
                 Placer&                       placer,
                 Axes3DLabels&                 out)
{
    constexpr float    OFFSET     = 8.0f;
    const std::string* names[3]   = {&axes.get_xlabel(), &axes.get_ylabel(), &axes.get_zlabel()};
    const char*        letters[3] = {"X", "Y", "Z"};
    for (int a = 0; a < 3; ++a)
    {
        const auto  ai    = static_cast<size_t>(a);
        const Color color = axis_text_color(arrows[ai], axes.axis_style().label_color);
        std::string text  = axes3d_arrow_label(*names[a], letters[a], ticks[ai].offset_label);
        if (place_name_on_grid(on_grid[ai],
                               a == view.faces.up_axis,
                               text,
                               color,
                               pad,
                               fonts,
                               placer,
                               out))
            continue;
        if (a != view.faces.up_axis && place_name(view, a, text, color, pad, fonts, placer, out))
        {
            if (names[a]->empty())
                continue;
            text = letters[a];
        }

        // Past the tip of the arrow, or beside it and below what is in the way
        // (typically the title, for the vertical axis).
        const auto from = anchor(view, arrows[ai].line.from);
        const auto tip  = anchor(view, arrows[ai].line.to);
        if (!from || !tip)
            continue;
        const float    dx   = tip->x - from->x;
        const float    dy   = tip->y - from->y;
        const float    len  = std::hypot(dx, dy);
        const TextSize size = fonts.arrow(text);

        const float              ux    = len > 1.0f ? dx / len : 1.0f;
        const float              uy    = len > 1.0f ? dy / len : 0.0f;
        Axes3DLabels::ArrowLabel label = label_past(*tip, ux, uy, OFFSET, size);
        if (!placer.is_free(box_of(label, size)))   // clear of the arrow's own head
            label = label_past(*tip, ux, uy, OFFSET * 1.5f, size);
        if (!placer.is_free(box_of(label, size)))
        {
            label.x = tip->x + OFFSET + size.w * 0.5f;
            label.y = tip->y;
            label.y += placer.shift_below(box_of(label, size));
        }
        const Box b = box_of(label, size);
        if (!placer.in_cell(b))
            continue;
        label.text  = std::move(text);
        label.color = color;
        placer.add(b);
        out.arrows.push_back(std::move(label));
    }
}

}   // namespace

Axes3DLabels axes3d_labels(const Axes3D&      axes,
                           const Axes3DView&  view,
                           const Axes3DTicks& ticks,
                           const Rect&        cell,
                           const Axes3DFonts& fonts)
{
    Axes3DLabels out;
    Placer       placer(cell);
    const auto   metrics = axis_text_metrics(axes);
    const float  pad     = metrics.px(5.0f);
    place_title(axes, view.viewport, pad, fonts, placer, out);
    const auto arrows = axis_arrows(axes, view, cell);
    if (arrows.empty())
        return out;   // hidden axes: only the title
    for (const AxisArrow& arrow : arrows)
    {
        const auto from = anchor(view, arrow.line.from);
        const auto tip  = anchor(view, arrow.line.to);
        if (!from || !tip)
            continue;
        // The head is as large as the renderer draws it: larger when zoomed in.
        const float px     = std::hypot(tip->x - from->x, tip->y - from->y);
        const auto  length = vec3_length(view.to_box(arrow.line.to) - view.to_box(arrow.line.from));
        const float head   = px * 0.048f * Axes3D::box_half_size() / static_cast<float>(length);
        placer.add_arrow(*from, *tip, std::clamp(head, pad, pad * 10.0f));
    }
    const GridNumbers on_grid =
        place_ticks(axes, view, ticks, arrows, pad, metrics.px(18.0f), fonts, placer, out);
    place_names(axes, view, ticks, arrows, on_grid, pad, fonts, placer, out);
    return out;
}

}   // namespace spectra
