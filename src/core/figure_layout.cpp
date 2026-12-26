#include "core/figure_layout.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <spectra/figure.hpp>

#include "core/axis_scale.hpp"
#include "core/axis_text_style.hpp"
#include "core/colorbar_layout.hpp"
#include "core/text_metrics.hpp"
#include "core/time_zone.hpp"
#include "core/legend_layout.hpp"
#include "core/state_strips.hpp"

namespace spectra
{

namespace
{

// Renderer / SVG constants for the axis decorations (render_geometry.cpp,
// vector_scene.cpp): tick label padding, gap to the y label, gap between the
// x tick labels and the x label row, all in logical pixels (scaled with the
// axes' text scale).
constexpr float TICK_PADDING   = 5.0f;
constexpr float YLABEL_GAP     = 6.0f;
constexpr float XLABEL_ROW_GAP = 4.0f;
constexpr float OFFSET_ROW_GAP = 4.0f;
constexpr float TITLE_PADDING  = 5.0f;
constexpr float VERTICAL_OUTER = 6.0f;
// Free space between two rows of plots when the upper one shows no x labels.
constexpr float CLOSE_ROW_GAP = 10.0f;
// Space above the suptitle.
constexpr float SUPTITLE_PAD = 8.0f;
// Clearance kept past an outermost x tick label that overhangs the plot edge:
// it only has to stay clear of the figure edge / neighbour, so a label that
// already fits the style margin never grows it.
constexpr float EDGE_TICK_PAD = 2.0f;

// Metrics of `axes` at the theme font sizes and scale 1 (what the default
// margins are sized for): the baseline bottom/top growth is measured against.
AxisTextMetrics default_metrics(const Axes& axes)
{
    AxisStyle base;
    base.tick_length = axes.axis_style().tick_length;
    return axis_text_metrics(base, 1.0f);
}

// A view counts as "in motion" while its limits change again within this
// time of the previous change; the layout hold is released once the limits
// have been still for this long.
constexpr std::chrono::duration<double> HOLD_SETTLE{0.4};

// Track `axes`' limits for the layout hold (Axes::LayoutHold): start holding
// on the second change within HOLD_SETTLE, release HOLD_SETTLE after the last
// change, reset when the text scale or the figure size changes.
void update_layout_hold(const Axes&                           axes,
                        float                                 text_scale,
                        float                                 cell_w,
                        float                                 cell_h,
                        std::chrono::steady_clock::time_point now)
{
    Axes::LayoutHold& h = axes.layout_hold();
    if (h.text_scale != text_scale || h.cell_w != cell_w || h.cell_h != cell_h)
    {
        h.release();
        h.text_scale = text_scale;
        h.cell_w     = cell_w;
        h.cell_h     = cell_h;
    }
    const AxisLimits xl = axes.x_limits();
    const AxisLimits yl = axes.y_limits();
    if (!h.have_limits)
    {
        h.have_limits = true;
        h.x0          = xl.min;
        h.x1          = xl.max;
        h.y0          = yl.min;
        h.y1          = yl.max;
        return;
    }
    const bool changed = xl.min != h.x0 || xl.max != h.x1 || yl.min != h.y0 || yl.max != h.y1;
    if (changed)
    {
        // A change after a pause starts a new motion: drop what an earlier one
        // held (no layout may have run while the view was at rest).
        if (h.have_change && now - h.last_change >= HOLD_SETTLE)
            h.release();
        else if (h.have_change)
            h.moving = true;
        h.have_change = true;
        h.last_change = now;
        h.x0          = xl.min;
        h.x1          = xl.max;
        h.y0          = yl.min;
        h.y1          = yl.max;
    }
    else if (h.have_change && now - h.last_change >= HOLD_SETTLE)
    {
        h.release();   // at rest: back to the plain layout
    }
}

// True when no plot of grid row `row` shows text below it.
bool row_hides_x_labels(const Figure& fig, int row)
{
    const size_t cols  = static_cast<size_t>(std::max(1, fig.grid_cols()));
    bool         plots = false;
    for (size_t i = static_cast<size_t>(row) * cols; i < (static_cast<size_t>(row) + 1) * cols; ++i)
    {
        if (i < fig.all_axes().size() && fig.all_axes()[i])
            return false;
        if (i >= fig.axes().size() || !fig.axes()[i])
            continue;
        const Axes& a = *fig.axes()[i];
        if (a.x_tick_labels_visible() || !a.xlabel().empty())
            return false;
        plots = true;
    }
    return plots;
}

// Suptitle line height at text scale `s`.
float suptitle_line_height(float s)
{
    return SUPTITLE_FONT_PX * SUPTITLE_SCALE * PLOT_TEXT_LINE_FACTOR * s;
}

}   // namespace

bool layout_hold_due(const Figure& fig, std::chrono::steady_clock::time_point now)
{
    const std::vector<Axes*> list = axes_with_twins(fig);
    return std::any_of(list.begin(),
                       list.end(),
                       [now](const Axes* axes)
                       {
                           const Axes::LayoutHold& h = axes->layout_hold();
                           return h.moving && now - h.last_change >= HOLD_SETTLE;
                       });
}

GridDividers grid_dividers(const Figure& fig)
{
    const size_t rows = static_cast<size_t>(std::max(1, fig.grid_rows()));
    const size_t cols = static_cast<size_t>(std::max(1, fig.grid_cols()));
    // What each row and column covers with its labels.
    struct Span
    {
        float lo = std::numeric_limits<float>::max();
        float hi = std::numeric_limits<float>::lowest();
    };
    std::vector<Span> row_span(rows);
    std::vector<Span> col_span(cols);
    const auto        cover = [&](size_t slot, const AxesBase& axes, AxesDecorations d)
    {
        const Rect& vp = axes.viewport();
        // A right y axis, colorbar or legend beside the plot.
        if (const auto* a2 = dynamic_cast<const Axes*>(&axes); a2 && a2->twin())
            d.right += left_label_extent(*a2->twin());
        if (colorbar_layout::wants_colorbar(axes))
            d.right += colorbar_layout::reserved_width(vp.w,
                                                       !axes.colorbar_label().empty(),
                                                       axes.text_scale());
        if (const Rect& legend = axes.outside_legend_area(); legend.w > 0.0f)
            d.right = std::max(d.right, legend.x + legend.w - vp.x - vp.w);
        Span& row = row_span[slot / cols];
        Span& col = col_span[slot % cols];
        row.lo    = std::min(row.lo, vp.y - d.top);
        row.hi    = std::max(row.hi, vp.y + vp.h + d.bottom);
        col.lo    = std::min(col.lo, vp.x - d.left);
        col.hi    = std::max(col.hi, vp.x + vp.w + d.right);
    };
    for (size_t i = 0; i < rows * cols; ++i)
    {
        if (i < fig.axes().size() && fig.axes()[i])
            cover(i, *fig.axes()[i], measure_decorations(*fig.axes()[i]));
        if (i < fig.all_axes().size() && fig.all_axes()[i])
            cover(i, *fig.all_axes()[i], {});
    }
    const auto middles = [](const std::vector<Span>& spans)
    {
        std::vector<float> out;
        for (size_t i = 0; i + 1 < spans.size(); ++i)
            if (spans[i].hi >= spans[i].lo && spans[i + 1].hi >= spans[i + 1].lo
                && spans[i].hi <= spans[i + 1].lo)
                out.push_back((spans[i].hi + spans[i + 1].lo) * 0.5f);
        return out;
    };
    return {middles(row_span), middles(col_span)};
}

std::vector<Axes*> axes_with_twins(const Figure& fig)
{
    std::vector<Axes*> out;
    out.reserve(fig.axes().size());
    for (const auto& a : fig.axes())
    {
        if (!a)
            continue;
        out.push_back(a.get());
        if (a->twin())
            out.push_back(a->twin());
    }
    return out;
}

bool axes_shown(const Axes& axes)
{
    return axes.axes_visible() && (!axes.is_twin() || axes.twin_host()->axes_visible());
}

float left_label_extent(const Axes& axes)
{
    if (!axes_shown(axes))
        return 0.0f;
    const AxisTextMetrics m      = axis_text_metrics(axes);
    float                 tick_w = 0.0f;
    if (axes.y_tick_labels_visible())
    {
        const TickResult ticks = axes.compute_y_ticks();
        for (const auto& l : ticks.labels)
            tick_w = std::max(tick_w, inter_text_width(l, m.tick_px));
    }
    if (Axes::LayoutHold& h = axes.layout_hold(); h.moving)
    {
        tick_w     = std::max(tick_w, h.y_tick_w);   // never shrinks while moving
        h.y_tick_w = tick_w;
    }
    float need = m.tick_length + m.px(TICK_PADDING) + tick_w;
    if (!axes.ylabel().empty())
        need += m.px(YLABEL_GAP) + m.label_px * PLOT_TEXT_LINE_FACTOR;
    return need + m.px(LEFT_LABEL_OUTER_PAD);
}

float bottom_label_extent(const Axes& axes, const AxisTextMetrics& m)
{
    if (!axes_shown(axes))
        return 0.0f;
    // Tick marks, then the tick labels (hidden on inner shared axes).
    const bool  show_x = axes.x_tick_labels_visible();
    const float tick_h = m.tick_px * PLOT_TEXT_LINE_FACTOR;
    float       need   = m.tick_length;
    if (show_x)
        need += m.px(TICK_PADDING) + tick_h;
    // Row under the tick label row: the X label and/or the X tick offset /
    // multiplier annotation (drawn at the tick size on the same row,
    // render_plot_text()).
    float row_h = 0.0f;
    if (!axes.xlabel().empty())
        row_h = m.label_px * PLOT_TEXT_LINE_FACTOR;
    bool offset_row = show_x && !axes.compute_x_ticks().offset_label.empty();
    if (Axes::LayoutHold& h = axes.layout_hold(); h.moving && show_x)
    {
        offset_row     = offset_row || h.x_offset_row;   // stays once reserved
        h.x_offset_row = offset_row;
    }
    if (offset_row)
        row_h = std::max(row_h, tick_h);
    if (row_h > 0.0f)
        need = m.tick_length + m.px(TICK_PADDING) + tick_h + m.px(XLABEL_ROW_GAP) + row_h;
    return need + m.px(VERTICAL_OUTER);
}

float top_label_extent(const Axes& axes, const AxisTextMetrics& m)
{
    // The title and the Y tick offset annotation share the row above the plot.
    float need = 0.0f;
    if (!axes.title().empty())
        need = m.title_px * PLOT_TEXT_LINE_FACTOR + m.px(TITLE_PADDING);
    const bool show_y     = axes_shown(axes) && axes.y_tick_labels_visible();
    bool       offset_row = show_y && !axes.compute_y_ticks().offset_label.empty();
    if (Axes::LayoutHold& h = axes.layout_hold(); h.moving && show_y)
    {
        offset_row     = offset_row || h.y_offset_row;   // stays once reserved
        h.y_offset_row = offset_row;
    }
    if (offset_row)
        need = std::max(need, m.tick_px * PLOT_TEXT_LINE_FACTOR + m.px(OFFSET_ROW_GAP));
    return need > 0.0f ? need + m.px(VERTICAL_OUTER) : 0.0f;
}

AxesDecorations measure_decorations(const Axes& axes)
{
    AxesDecorations       d;
    const AxisTextMetrics m  = axis_text_metrics(axes);
    const Rect&           vp = axes.viewport();

    d.left = left_label_extent(axes);

    // X tick labels are centred on their ticks: the outer ones stick out past
    // the plot edges by up to half their width.  That much is reserved wherever
    // the ticks are, so that a pan or zoom does not move the plot edges (and
    // with them the data under the pointer).
    if (axes_shown(axes) && axes.x_tick_labels_visible() && vp.w > 0.0f)
    {
        const TickResult xt    = axes.compute_x_ticks();
        const ScaleType  sc    = axes.xscale();
        const AxisLimits lim   = axes.x_limits();
        const double     a0    = to_axis_space(sc, lim.min);
        const double     a1    = to_axis_space(sc, lim.max);
        const double     range = a1 - a0 != 0.0 ? a1 - a0 : 1.0;
        float            over  = 0.0f;   // half the widest visible label
        for (size_t i = 0; i < xt.positions.size() && i < xt.labels.size(); ++i)
        {
            const float px =
                vp.x + static_cast<float>((to_axis_space(sc, xt.positions[i]) - a0) / range) * vp.w;
            if (!(px >= vp.x - 0.5f && px <= vp.x + vp.w + 0.5f))
                continue;
            // Every digit as wide as a 0: "1180" and "1205" need the same room.
            std::string label = xt.labels[i];
            std::ranges::replace_if(label, [](char c) { return c >= '0' && c <= '9'; }, '0');
            over = std::max(over, inter_text_width(label, m.tick_px) * 0.5f);
        }
        if (Axes::LayoutHold& h = axes.layout_hold(); h.moving)
        {
            over         = std::max(over, h.x_overhang);   // never shrinks while moving
            h.x_overhang = over;
        }
        if (over > 0.0f)
        {
            d.left  = std::max(d.left, over + m.px(EDGE_TICK_PAD));
            d.right = over + m.px(EDGE_TICK_PAD);
        }
    }

    d.bottom = bottom_label_extent(axes, m);
    d.top    = top_label_extent(axes, m);
    return d;
}

float suptitle_band_height(const Figure& fig, float text_scale)
{
    if (fig.suptitle().empty())
        return 0.0f;
    if (!(text_scale > 0.0f))
        text_scale = 1.0f;
    return SUPTITLE_PAD * text_scale + suptitle_line_height(text_scale);
}

float min_row_height(const FigureStyle& style, float text_scale)
{
    return style.min_subplot_height == FigureStyle{}.min_subplot_height
               ? std::min(style.min_subplot_height, 90.0f * text_scale)
               : style.min_subplot_height;
}

float figure_text_scale(const Figure& fig)
{
    for (const auto& a : fig.all_axes())
        if (a)
            return a->text_scale();
    for (const auto& a : fig.axes())
        if (a)
            return a->text_scale();
    return 1.0f;
}

GridSpacing compute_figure_spacing(const Figure&                       fig,
                                   const std::vector<AxesDecorations>& decor,
                                   float                               width,
                                   float                               height,
                                   const Margins&                      outer,
                                   float                               gap_scale)
{
    const int          rows  = std::max(1, fig.grid_rows());
    const int          cols  = std::max(1, fig.grid_cols());
    const FigureStyle& style = fig.style();
    if (!(gap_scale > 0.0f))
        gap_scale = 1.0f;

    GridSpacing sp;
    sp.outer = outer;
    sp.col_gaps.assign(static_cast<size_t>(cols - 1),
                       std::max(0.0f, style.subplot_hgap * gap_scale));
    sp.row_gaps.assign(static_cast<size_t>(rows - 1),
                       std::max(0.0f, style.subplot_vgap * gap_scale));
    if (!style.constrained_layout)
        return sp;

    // The default gap has room for x tick labels: rows that show none (inner
    // rows of a shared x axis) stand closer together.
    const float        default_gap = style.subplot_vgap * gap_scale;
    std::vector<float> close(sp.row_gaps.size(), 0.0f);
    if (style.subplot_vgap == FigureStyle{}.subplot_vgap)
        for (int r = 0; r + 1 < rows; ++r)
            if (row_hides_x_labels(fig, r))
                sp.row_gaps[r] = close[r] = CLOSE_ROW_GAP * gap_scale;

    // What each column / row needs on each side: the most any of its axes needs.
    std::vector<float> L(static_cast<size_t>(cols), 0.0f);
    std::vector<float> R(static_cast<size_t>(cols), 0.0f);
    std::vector<float> T(static_cast<size_t>(rows), 0.0f);
    std::vector<float> B(static_cast<size_t>(rows), 0.0f);
    for (size_t i = 0; i < decor.size() && i < static_cast<size_t>(rows * cols); ++i)
    {
        const size_t r = i / static_cast<size_t>(cols);
        const size_t c = i % static_cast<size_t>(cols);
        L[c]           = std::max(L[c], decor[i].left);
        R[c]           = std::max(R[c], decor[i].right);
        T[r]           = std::max(T[r], decor[i].top);
        B[r]           = std::max(B[r], decor[i].bottom);
    }

    GridSpacing grown = sp;
    for (int c = 0; c + 1 < cols; ++c)
        grown.col_gaps[c] = std::max(sp.col_gaps[c], R[c] + L[c + 1]);
    for (int r = 0; r + 1 < rows; ++r)
        grown.row_gaps[r] =
            std::max({sp.row_gaps[r],
                      B[r] + T[r + 1],
                      close[r] > 0.0f ? std::min(default_gap, B[r] + T[r + 1] + close[r]) : 0.0f});
    grown.outer.left   = std::max(outer.left, L.front());
    grown.outer.right  = std::max(outer.right, R.back());
    grown.outer.top    = std::max(outer.top, T.front());
    grown.outer.bottom = std::max(outer.bottom, B.back());

    // Never let the spacing eat the plots: past MAX_SPACING_FRACTION of the
    // size, every grown value gives back the same share of its growth (and on
    // figures too small even for the minimums, everything shrinks; the outer
    // margins keep @p lo_need / @p hi_need, the labels at the edges, first).
    auto limit = [](float               size,
                    float               lo_need,
                    float               hi_need,
                    float&              lo_base,
                    float&              hi_base,
                    std::vector<float>& gaps_base,
                    float&              lo,
                    float&              hi,
                    std::vector<float>& gaps)
    {
        float base = lo_base + hi_base;
        float sum  = lo + hi;
        for (size_t i = 0; i < gaps.size(); ++i)
        {
            base += gaps_base[i];
            sum += gaps[i];
        }
        const float cap = size * MAX_SPACING_FRACTION;
        if (!(sum > cap))
            return;
        if (!(base < cap))
        {
            // Even the minimums do not fit (tiny figure): shrink everything.
            float       k       = sum > 0.0f ? std::max(0.0f, cap) / sum : 0.0f;
            const float lo_keep = std::max(lo * k, std::min(lo, lo_need));
            const float hi_keep = std::max(hi * k, std::min(hi, hi_need));
            if (!gaps.empty() && lo_keep + hi_keep < cap * 0.5f)
            {
                k  = (cap - lo_keep - hi_keep) / std::max(1.0f, sum - lo - hi);
                lo = lo_keep;
                hi = hi_keep;
            }
            else
            {
                lo *= k;
                hi *= k;
            }
            for (auto& g : gaps)
                g *= k;
            return;
        }
        const float t = (cap - base) / (sum - base);
        lo            = lo_base + (lo - lo_base) * t;
        hi            = hi_base + (hi - hi_base) * t;
        for (size_t i = 0; i < gaps.size(); ++i)
            gaps[i] = gaps_base[i] + (gaps[i] - gaps_base[i]) * t;
    };
    limit(width,
          L.front(),
          R.back(),
          sp.outer.left,
          sp.outer.right,
          sp.col_gaps,
          grown.outer.left,
          grown.outer.right,
          grown.col_gaps);
    limit(height,
          T.front(),
          B.back(),
          sp.outer.top,
          sp.outer.bottom,
          sp.row_gaps,
          grown.outer.top,
          grown.outer.bottom,
          grown.row_gaps);
    return grown;
}

namespace
{

AxesBase* slot_axes(Figure& fig, size_t i)
{
    if (i < fig.axes().size() && fig.axes()[i])
        return fig.axes()[i].get();
    if (i < fig.all_axes().size() && fig.all_axes()[i])
        return fig.all_axes()[i].get();
    return nullptr;
}

std::vector<bool> legends_kept_inside(Figure& fig, size_t slots)
{
    std::vector<bool> keep(slots, false);
    for (size_t i = 0; i < slots; ++i)
        if (const AxesBase* a = slot_axes(fig, i))
            keep[i] = legend_layout::keeps_side(*a);
    return keep;
}

// Hide the tick labels of inner shared axes: x on axes with an x-share peer
// below them in the same column, y on axes with a y-share peer to their left
// in the same row (matplotlib's label_outer for sharex / sharey).
void update_shared_tick_labels(Figure& fig)
{
    const size_t cols = static_cast<size_t>(std::max(1, fig.grid_cols()));
    const auto&  axes = fig.axes();
    auto         slot = [&](const Axes* a) -> size_t
    {
        for (size_t i = 0; i < axes.size(); ++i)
            if (axes[i].get() == a)
                return i;
        return SIZE_MAX;
    };
    for (size_t i = 0; i < axes.size(); ++i)
    {
        Axes* a = axes[i].get();
        if (!a)
            continue;
        bool inner_x = false;
        bool inner_y = false;
        for (const Axes* p : a->shared_x_axes())
        {
            const size_t j = slot(p);
            if (j != SIZE_MAX && j % cols == i % cols && j / cols > i / cols)
                inner_x = true;
        }
        for (const Axes* p : a->shared_y_axes())
        {
            const size_t j = slot(p);
            if (j != SIZE_MAX && j / cols == i / cols && j % cols < i % cols)
                inner_y = true;
        }
        a->set_tick_labels_inner(inner_x, inner_y);
    }
}

// Heights of the rows that hold nothing but strips of states, 0 for the others.  Empty
// when every row does: they share the figure like any other plots.
std::vector<float> strip_row_heights(const Figure& fig, int rows, int cols, float text_scale)
{
    std::vector<float> heights(static_cast<size_t>(rows), 0.0f);
    bool               others = false;
    bool               strips = false;
    for (int r = 0; r < rows; ++r)
    {
        float highest = 0.0f;
        bool  only    = true;
        for (int c = 0; c < cols && only; ++c)
        {
            const size_t i  = static_cast<size_t>(r * cols + c);
            const Axes*  ax = i < fig.axes().size() ? fig.axes()[i].get() : nullptr;
            if (ax)
            {
                const float h = state_plot_height(*ax, text_scale);
                only          = h > 0.0f;
                highest       = std::max(highest, h);
            }
            else if (i < fig.all_axes().size() && fig.all_axes()[i])
            {
                only = false;
            }
        }
        only                            = only && highest > 0.0f;
        heights[static_cast<size_t>(r)] = only ? highest : 0.0f;
        others                          = others || !only;
        strips                          = strips || only;
    }
    if (!others || !strips)
        return {};
    return heights;
}

void set_text_scale(Figure& fig, float text_scale)
{
    for (auto& a : fig.axes())
        if (a)
            a->set_text_scale(text_scale);
    for (auto& a : fig.all_axes())
        if (a)
            a->set_text_scale(text_scale);
}

}   // namespace

void apply_subplot_layout(Figure&                  fig,
                          const std::vector<Rect>& rects,
                          const SubplotRoom&       room,
                          const std::vector<bool>& keep_legend_inside)
{
    const int    cols  = std::max(1, fig.grid_cols());
    const size_t slots = rects.size();
    const size_t rows  = (slots + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols);
    auto at = [](const std::vector<float>& v, size_t i) { return i < v.size() ? v[i] : 0.0f; };

    // Pass 1: outside-legend strips and the growth each column (left) and row
    // (top, bottom) needs.  Top / bottom only grow for text larger than what
    // the default margins are sized for (custom font sizes, UI scale), so
    // figures with the theme font sizes keep their layout.
    std::vector<float> legend_w(slots, 0.0f);
    std::vector<float> grow(static_cast<size_t>(cols), 0.0f);
    std::vector<float> grow_top(rows, 0.0f);
    std::vector<float> grow_bottom(rows, 0.0f);
    for (size_t i = 0; i < slots; ++i)
    {
        AxesBase* a = slot_axes(fig, i);
        if (!a)
            continue;
        legend_w[i] =
            legend_layout::reserved_width(*a, fig.legend(), rects[i], 0.0f, keep_legend_inside[i]);
        auto* a2 = dynamic_cast<Axes*>(a);
        if (!a2)
            continue;
        a2->set_viewport(rects[i], legend_w[i]);   // provisional: tick count follows the height
        const size_t col   = i % static_cast<size_t>(cols);
        const float  extra = left_label_extent(*a2) - at(room.left, col);
        if (extra > 0.0f)
        {
            const float cap = rects[i].w * LEFT_GROWTH_MAX_FRACTION;
            grow[col]       = std::max(grow[col], std::min(extra, cap));
        }

        const AxisTextMetrics m            = axis_text_metrics(*a2);
        const AxisTextMetrics base         = default_metrics(*a2);
        const float           vcap         = rects[i].h * VERTICAL_GROWTH_MAX_FRACTION;
        const size_t          row          = i / static_cast<size_t>(cols);
        const float           extra_bottom = bottom_label_extent(*a2, m)
                                   - std::max(at(room.bottom, row), bottom_label_extent(*a2, base));
        if (extra_bottom > 0.0f)
            grow_bottom[row] = std::max(grow_bottom[row], std::min(extra_bottom, vcap));
        const float extra_top =
            top_label_extent(*a2, m) - std::max(at(room.top, row), top_label_extent(*a2, base));
        if (extra_top > 0.0f)
            grow_top[row] = std::max(grow_top[row], std::min(extra_top, vcap));
    }

    // The widest outside-legend strip of each grid column's 2D axes: every 2D
    // plot of the column ends at the same x, so stacked subplots (often
    // sharing their x axis) line up even when only some have a strip.
    std::vector<float> col_strip(static_cast<size_t>(cols), 0.0f);
    for (size_t i = 0; i < slots && i < fig.axes().size(); ++i)
        if (fig.axes()[i])
            col_strip[i % static_cast<size_t>(cols)] =
                std::max(col_strip[i % static_cast<size_t>(cols)], legend_w[i]);
    // A Best legend left inside is checked again in the narrower plot the
    // column's strip leaves it: when its data now runs under every corner
    // it moves out to the strip too (QA: a split pane put humidity_pct's
    // legend on its line).  A wider strip narrows the others: check again.
    for (int pass = 0; pass < 3; ++pass)
    {
        bool changed = false;
        for (size_t i = 0; i < slots && i < fig.axes().size(); ++i)
        {
            const size_t col = i % static_cast<size_t>(cols);
            if (!fig.axes()[i] || legend_w[i] > 0.0f || !(col_strip[col] > 0.0f))
                continue;
            const float w = legend_layout::reserved_width(*fig.axes()[i],
                                                          fig.legend(),
                                                          rects[i],
                                                          col_strip[col],
                                                          keep_legend_inside[i]);
            if (w > 0.0f)
            {
                legend_w[i]    = w;
                col_strip[col] = std::max(col_strip[col], w);
                changed        = true;
            }
        }
        if (!changed)
            break;
    }

    // Pass 2: final viewports (3D axes keep the plain cell).
    std::vector<Rect>  placed(slots);
    std::vector<float> placed_strip(slots, 0.0f);
    for (size_t i = 0; i < slots; ++i)
    {
        if (i < fig.axes().size() && fig.axes()[i])
        {
            Rect        r = rects[i];
            const float g =
                std::min(grow[i % static_cast<size_t>(cols)], r.w * LEFT_GROWTH_MAX_FRACTION);
            r.x += g;
            r.w               = std::max(0.0f, r.w - g);
            const size_t row  = i / static_cast<size_t>(cols);
            const float  vcap = r.h * VERTICAL_GROWTH_MAX_FRACTION;
            const float  gt   = std::min(grow_top[row], vcap);
            const float  gb   = std::min(grow_bottom[row], vcap);
            r.y += gt;
            r.h = std::max(0.0f, r.h - gt - gb);
            // An axes with a strip gets the column's (its legend lays out
            // from the strip's left edge); one without keeps the same room
            // free, capped like AxesBase::set_viewport() caps a strip.
            const float strip = col_strip[i % static_cast<size_t>(cols)];
            if (legend_w[i] > 0.0f)
            {
                placed_strip[i] = strip;
            }
            else
            {
                r.w -= std::min(strip, r.w * 0.5f);
            }
            placed[i] = r;
            fig.axes()[i]->set_viewport(r, placed_strip[i]);
        }
        if (i < fig.all_axes().size() && fig.all_axes()[i])
            fig.all_axes()[i]->set_viewport(rects[i], legend_w[i]);
    }

    // Pass 3: a right y axis (twinx) or a colorbar narrows only its own plot
    // area, so the other 2D plots of the grid column give up the same room:
    // every plot of a column ends at the same x, and stacked subplots (often
    // sharing their x axis) show one time at one pixel column.  Their cells
    // shrink, so a colorbar, right axis or legend strip moves along with the
    // plot.  Repeated because a colorbar reservation follows the cell width.
    auto plot_right = [](const Rect& vp) { return vp.x + vp.w; };
    for (int pass = 0; pass < 3; ++pass)
    {
        std::vector<float> col_right(static_cast<size_t>(cols), 0.0f);
        std::vector<bool>  col_seen(static_cast<size_t>(cols), false);
        for (size_t i = 0; i < slots && i < fig.axes().size(); ++i)
        {
            const auto* a2 = dynamic_cast<const Axes*>(fig.axes()[i].get());
            if (!a2 || !(a2->viewport().w > 0.0f))
                continue;
            const size_t col = i % static_cast<size_t>(cols);
            const float  rx  = plot_right(a2->viewport());
            col_right[col]   = col_seen[col] ? std::min(col_right[col], rx) : rx;
            col_seen[col]    = true;
        }
        bool changed = false;
        for (size_t i = 0; i < slots && i < fig.axes().size(); ++i)
        {
            auto* a2 = dynamic_cast<Axes*>(fig.axes()[i].get());
            if (!a2 || !(a2->viewport().w > 0.0f))
                continue;
            const float excess =
                plot_right(a2->viewport()) - col_right[i % static_cast<size_t>(cols)];
            if (!(excess > 0.01f))
                continue;
            placed[i].w = std::max(0.0f, placed[i].w - std::min(excess, a2->viewport().w * 0.5f));
            a2->set_viewport(placed[i], placed_strip[i]);
            changed = true;
        }
        if (!changed)
            break;
    }
}

float layout_figure(Figure&        fig,
                    const Rect&    content,
                    const Margins& outer,
                    float          min_subplot_height,
                    float          text_scale)
{
    return layout_figure(fig,
                         content,
                         outer,
                         min_subplot_height,
                         text_scale,
                         std::chrono::steady_clock::now());
}

float layout_figure(Figure&                               fig,
                    const Rect&                           content,
                    const Margins&                        outer,
                    float                                 min_subplot_height,
                    float                                 text_scale,
                    std::chrono::steady_clock::time_point now)
{
    if (!(text_scale > 0.0f))
        text_scale = 1.0f;
    const int    rows  = std::max(1, fig.grid_rows());
    const int    cols  = std::max(1, fig.grid_cols());
    const size_t slots = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    const float  band  = suptitle_band_height(fig, text_scale);

    // The text scale first: every measurement below depends on it.
    set_text_scale(fig, text_scale);
    update_shared_tick_labels(fig);
    const TimeZone* zone = TimeZone::of_figure(fig.time_zone());
    for (Axes* a : axes_with_twins(fig))
    {
        a->date_zone(zone);   // also one that came from another figure
        update_layout_hold(*a, text_scale, content.w, content.h, now);
    }

    // Before the provisional viewports below: they mark axes as laid out.
    const std::vector<bool> keep_legend_inside = legends_kept_inside(fig, slots);

    const std::vector<float> row_heights = strip_row_heights(fig, rows, cols, text_scale);

    // Manual spacing first: the final one when constrained layout is off, the
    // provisional viewports the labels are measured at otherwise.
    std::vector<AxesDecorations> decor(slots);
    GridSpacing                  sp =
        compute_figure_spacing(fig, decor, content.w, content.h - band, outer, text_scale);
    if (fig.style().constrained_layout)
    {
        GridSpacing prov = sp;
        prov.outer.top += band;
        prov.row_heights  = row_heights;
        const auto rects0 = compute_grid_layout(content.w,
                                                content.h,
                                                rows,
                                                cols,
                                                prov,
                                                content.x,
                                                content.y,
                                                min_subplot_height);
        for (size_t i = 0; i < slots && i < fig.axes().size(); ++i)
        {
            Axes* a = fig.axes()[i].get();
            if (!a)
                continue;
            a->set_viewport(rects0[i],
                            legend_layout::reserved_width(*a,
                                                          fig.legend(),
                                                          rects0[i],
                                                          0.0f,
                                                          keep_legend_inside[i]));
            decor[i] = measure_decorations(*a);
        }
        sp = compute_figure_spacing(fig, decor, content.w, content.h - band, outer, text_scale);
    }
    const float outer_top = sp.outer.top;
    sp.outer.top += band;
    sp.row_heights = row_heights;

    float      content_h = 0.0f;
    const auto rects     = compute_grid_layout(content.w,
                                           content.h,
                                           rows,
                                           cols,
                                           sp,
                                           content.x,
                                           content.y,
                                           min_subplot_height,
                                           &content_h);

    // Room around each column / row: the outer margin, else the gap minus
    // what the neighbouring column / row needs on its facing side.
    auto decor_at = [&](int r, int c) -> const AxesDecorations&
    { return decor[static_cast<size_t>(r * cols + c)]; };
    SubplotRoom room;
    room.left.assign(static_cast<size_t>(cols), sp.outer.left);
    for (int c = 1; c < cols; ++c)
    {
        float right_need = 0.0f;
        for (int r = 0; r < rows; ++r)
            right_need = std::max(right_need, decor_at(r, c - 1).right);
        room.left[c] = std::max(0.0f, sp.col_gaps[c - 1] - right_need);
    }
    room.top.assign(static_cast<size_t>(rows), outer_top);
    room.bottom.assign(static_cast<size_t>(rows), sp.outer.bottom);
    for (int r = 0; r + 1 < rows; ++r)
    {
        float top_need    = 0.0f;   // of the row below
        float bottom_need = 0.0f;   // of this row
        for (int c = 0; c < cols; ++c)
        {
            top_need    = std::max(top_need, decor_at(r + 1, c).top);
            bottom_need = std::max(bottom_need, decor_at(r, c).bottom);
        }
        room.bottom[r]  = std::max(0.0f, sp.row_gaps[r] - top_need);
        room.top[r + 1] = std::max(0.0f, sp.row_gaps[r] - bottom_need);
    }
    apply_subplot_layout(fig, rects, room, keep_legend_inside);
    fig.set_layout_area(Rect{content.x, content.y, content.w, std::max(content.h, content_h)});

    if (band > 0.0f && !rects.empty())
    {
        const float x0 = rects.front().x;
        const float x1 =
            rects[static_cast<size_t>(cols - 1)].x + rects[static_cast<size_t>(cols - 1)].w;
        fig.set_suptitle_rect(Rect{x0,
                                   content.y + SUPTITLE_PAD * text_scale,
                                   std::max(0.0f, x1 - x0),
                                   suptitle_line_height(text_scale)});
    }
    else
    {
        fig.set_suptitle_rect(Rect{0.0f, 0.0f, 0.0f, 0.0f});
    }
    return content_h;
}

}   // namespace spectra
