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

void place_ticks(const Axes3DView&  view,
                 const Axes3DTicks& ticks,
                 float              pad,
                 float              spacing,
                 const Axes3DFonts& fonts,
                 Placer&            placer,
                 Axes3DLabels&      out)
{
    const int up     = view.faces.up_axis;
    const int second = up == 2 ? 1 : 2;   // horizontal axis (the first is x)

    for (int a = 0; a < 3; ++a)
    {
        if (seen_end_on(view, a))
            continue;
        const auto   ai     = static_cast<size_t>(a);
        const double range  = view.hi[a] - view.lo[a];
        const double corner = view.faces.back_hi[ai] ? view.lo[a] : view.hi[a];

        struct Candidate
        {
            PlacedText3D label;
            Box          box;
            long long    number = 0;
        };
        std::vector<Candidate>       candidates;
        const TickResult&            t       = ticks[ai];
        const std::vector<long long> numbers = tick_numbers(t.positions);
        for (size_t i = 0; i < std::min(t.positions.size(), t.labels.size()); ++i)
        {
            // The horizontal axes meet at the front corner, where both may label
            // their end ("2" next to "-2" reads as "-2 2"): it is the first one's.
            if (a == second && std::abs(t.positions[i] - corner) <= std::abs(range) * 0.1)
                continue;
            const auto at = anchor(view, tick_label_point(view, a, t.positions[i]));
            if (!at)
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
            out.ticks.push_back(std::move(c.label));
        }
    }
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

// The names of the axes: beside their own tick labels.  The vertical axis has
// its arrow there; the arrows of the others get the letter if that is not
// already the name.
void place_names(const Axes3D&                   axes,
                 const Axes3DView&               view,
                 const Axes3DTicks&              ticks,
                 const std::array<AxisArrow, 3>& arrows,
                 float                           pad,
                 const Axes3DFonts&              fonts,
                 Placer&                         placer,
                 Axes3DLabels&                   out)
{
    constexpr float    OFFSET     = 8.0f;
    const std::string* names[3]   = {&axes.get_xlabel(), &axes.get_ylabel(), &axes.get_zlabel()};
    const char*        letters[3] = {"X", "Y", "Z"};
    for (int a = 0; a < 3; ++a)
    {
        const auto  ai    = static_cast<size_t>(a);
        Color       color = arrows[ai].color;
        std::string text  = axes3d_arrow_label(*names[a], letters[a], ticks[ai].offset_label);
        color.a           = 220.0f / 255.0f;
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
    for (const AxisArrow& arrow : arrows)
    {
        const auto from = anchor(view, arrow.line.from);
        const auto tip  = anchor(view, arrow.line.to);
        if (from && tip)
            placer.add_arrow(*from, *tip, pad);
    }
    place_ticks(view, ticks, pad, metrics.px(18.0f), fonts, placer, out);
    place_names(axes, view, ticks, arrows, pad, fonts, placer, out);
    return out;
}

}   // namespace spectra
