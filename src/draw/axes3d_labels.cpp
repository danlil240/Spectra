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
    void                      add(const Box& b) { placed_.push_back(b); }
    [[nodiscard]] const Rect& cell() const { return cell_; }

    // How far down `b` has to go to get below the labels in its way.
    [[nodiscard]] float shift_below(const Box& b) const
    {
        float shift = 0.0f;
        for (const Box& o : placed_)
            if (overlap({b.x0, b.y0 + shift, b.x1, b.y1 + shift}, o, 0.0f))
                shift += o.y1 - (b.y0 + shift) + 2.0f;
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

// The two horizontal axes are labelled along the bottom edge of the box on the
// near side, the vertical one along its leftmost edge on screen: outside the
// data, as in MATLAB.
void place_ticks(const Axes3DView&  view,
                 const Axes3DTicks& ticks,
                 float              pad,
                 const Axes3DFonts& fonts,
                 Placer&            placer,
                 Axes3DLabels&      out)
{
    constexpr double OFFSET      = 0.04;    // from the box, of the axis' range
    constexpr float  MIN_SPACING = 18.0f;   // px between the labels of an axis

    const int    up         = view.faces.up_axis;
    const int    second     = up == 2 ? 1 : 2;   // horizontal axis (the first is x)
    const vec3   look       = vec3_normalize(view.camera.target - view.camera.position);
    const double look_at[3] = {look.x, look.y, look.z};

    for (int a = 0; a < 3; ++a)
    {
        // Looking straight down an axis collapses its ticks onto a point.
        if (std::abs(look_at[a]) > 0.98)
            continue;
        const auto   ai     = static_cast<size_t>(a);
        const double range  = view.hi[a] - view.lo[a];
        const double corner = view.faces.back_hi[ai] ? view.lo[a] : view.hi[a];

        double p[3];
        for (int i = 0; i < 3; ++i)
        {
            const auto ii = static_cast<size_t>(i);
            if (a == up)
                p[i] = view.faces.up_corner_hi[ii] ? view.hi[i] : view.lo[i];
            else if (i == up)
                p[i] = view.lo[i];
            else   // the near side of the other horizontal axis
                p[i] = view.faces.back_hi[ii] ? view.lo[i] - (view.hi[i] - view.lo[i]) * OFFSET
                                              : view.hi[i] + (view.hi[i] - view.lo[i]) * OFFSET;
        }

        const TickResult&                      t = ticks[ai];
        std::optional<Axes3DView::ScreenPoint> last;
        for (size_t i = 0; i < std::min(t.positions.size(), t.labels.size()); ++i)
        {
            // The horizontal axes meet at the front corner, where both may label
            // their end ("2" next to "-2" reads as "-2 2"): it is the first one's.
            if (a == second && std::abs(t.positions[i] - corner) <= std::abs(range) * 0.1)
                continue;
            p[a]          = t.positions[i];
            const auto at = anchor(view, {p[0], p[1], p[2]});
            if (!at || (last && std::hypot(at->x - last->x, at->y - last->y) < MIN_SPACING))
                continue;
            last = at;
            PlacedText3D label;
            label.text   = t.labels[i];
            label.x      = a == up ? at->x - pad : at->x;
            label.y      = at->y;
            label.halign = a == up ? HAlign::Right : HAlign::Center;
            label.valign = a == up ? VAlign::Middle : VAlign::Top;
            label.depth  = at->depth;
            const Box b  = box_of(label, fonts.tick(label.text));
            if (!placer.is_free(b) || !placer.in_cell(b))
                continue;
            placer.add(b);
            out.ticks.push_back(std::move(label));
        }
    }
}

// Past the tip of each arrow, or beside it and below what is in the way
// (typically the title, for the vertical axis).
void place_arrow_labels(const Axes3D&      axes,
                        const Axes3DView&  view,
                        const Axes3DTicks& ticks,
                        const Axes3DFonts& fonts,
                        Placer&            placer,
                        Axes3DLabels&      out)
{
    constexpr float    OFFSET     = 8.0f;
    const std::string* names[3]   = {&axes.get_xlabel(), &axes.get_ylabel(), &axes.get_zlabel()};
    const char*        letters[3] = {"X", "Y", "Z"};
    const auto         arrows     = axis_arrows(axes, view, placer.cell());
    if (arrows.empty())
        return;
    for (int a = 0; a < 3; ++a)
    {
        const auto ai   = static_cast<size_t>(a);
        const auto from = anchor(view, arrows[ai].line.from);
        const auto tip  = anchor(view, arrows[ai].line.to);
        if (!from || !tip)
            continue;
        const float dx  = tip->x - from->x;
        const float dy  = tip->y - from->y;
        const float len = std::hypot(dx, dy);

        Axes3DLabels::ArrowLabel label;
        label.color   = arrows[ai].color;
        label.color.a = 220.0f / 255.0f;
        label.text    = axes3d_arrow_label(*names[a], letters[a], ticks[ai].offset_label);
        label.x       = tip->x + (len > 1.0f ? dx / len * OFFSET : OFFSET);
        label.y       = tip->y + (len > 1.0f ? dy / len * OFFSET : 0.0f);
        label.valign  = VAlign::Middle;
        label.depth   = tip->depth;

        const TextSize size = fonts.arrow(label.text);
        if (!placer.is_free(box_of(label, size)))
        {
            label.x = tip->x + OFFSET;
            label.y += placer.shift_below(box_of(label, size));
        }
        const Box b = box_of(label, size);
        if (!placer.in_cell(b))
            continue;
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
    const float  pad = axis_text_metrics(axes).px(5.0f);
    place_title(axes, view.viewport, pad, fonts, placer, out);
    place_ticks(view, ticks, pad, fonts, placer, out);
    place_arrow_labels(axes, view, ticks, fonts, placer, out);
    return out;
}

}   // namespace spectra
