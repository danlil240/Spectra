#pragma once

// Pure (ImGui-free) legend layout helpers: multi-column grid sizing so that
// legends never silently truncate entries, and "best" corner selection that
// minimises overlap with plotted data.  Shared by the interactive ImGui legend
// (LegendInteraction) and the renderer's legend for headless/export output
// (Renderer::render_legends) so both place the legend the same way.  Kept
// header-only and independent of ImGui so it can be unit tested.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_stats.hpp>
#include <vector>

#include "core/series_columns.hpp"
#include "core/state_strips.hpp"
#include "core/text_metrics.hpp"
#include "core/x_unit.hpp"

namespace spectra::legend_layout
{

// Spacing shared by both legend implementations (pixels).
inline constexpr float MARGIN      = 12.0f;   // legend box inset from the axes viewport edge
inline constexpr float COL_GAP     = 14.0f;   // gap between legend columns
inline constexpr float CLAMP_INSET = 4.0f;    // minimum inset after drag offsets / clamping
inline constexpr float CLEARANCE   = 8.0f;    // "Best" also avoids data this close to the box
// LegendPosition::OutsideRight: gap between the plot area (or its colorbar)
// and the legend box, and the largest share of a layout cell it may take.
inline constexpr float OUTSIDE_GAP          = 12.0f;
inline constexpr float OUTSIDE_MAX_FRACTION = 0.4f;
// Labels that do not fit that share may widen the strip up to this share of
// the cell, as long as the plot keeps OUTSIDE_MIN_PLOT_W: "altitude sp (-z)"
// is then shown in full instead of as "alti...p (-z)".
inline constexpr float OUTSIDE_LONG_MAX_FRACTION = 0.55f;
inline constexpr float OUTSIDE_MIN_PLOT_W        = 160.0f;
// Row of the interactive (window) legend: the swatch column (a line sample
// fits its dash pattern), the gap before the label, and the visibility-eye
// slot at the right end of the row (icon + gap before it).
inline constexpr float WINDOW_SWATCH_W   = 20.0f;
inline constexpr float WINDOW_SWATCH_GAP = 6.0f;
inline constexpr float WINDOW_EYE_W      = 16.0f;
inline constexpr float WINDOW_EYE_GAP    = 4.0f;
// Widest swatch column (+ visibility eye) of the three legend drawers (the
// window legend's row), and the label size assumed when
// LegendConfig::font_size is automatic (Label tier).
inline constexpr float OUTSIDE_SWATCH_W =
    WINDOW_SWATCH_W + WINDOW_SWATCH_GAP + WINDOW_EYE_W + WINDOW_EYE_GAP;
inline constexpr float OUTSIDE_AUTO_FONT_PX = 14.0f;
// "Best": one overlap point per this many pixels of line running under the legend.
inline constexpr float SEGMENT_PX_PER_POINT = 4.0f;

struct GridLayout
{
    int   entries      = 0;       // number of legend entries
    int   rows         = 0;       // rows per column (entry i -> col i / rows, row i % rows)
    int   cols         = 1;       // number of columns
    int   visible_rows = 0;       // rows that fit without scrolling
    bool  scroll       = false;   // true if rows > visible_rows (content scrolls)
    float width        = 0.0f;    // total legend width incl. padding
    float height       = 0.0f;    // total legend height incl. padding
    float cell_w       = 0.0f;    // column width used for the layout
    float cell_h       = 0.0f;    // row height used for the layout
    int   shown        = 0;       // entries laid out (all of them unless overflow > 0)
    int   overflow     = 0;       // entries summarised by a "+N more" cell
};

// Lay out n entries of width col_w / height row_h into as few columns as
// possible, keeping each column at most max_rows_per_col tall and the whole
// legend within max_w x max_h.  Only when even the widest grid that fits
// max_w cannot hold every entry does the layout fall back to scrolling.
inline GridLayout compute_grid(int   n,
                               float col_w,
                               float row_h,
                               float pad_x,
                               float pad_y,
                               float col_gap,
                               float max_w,
                               float max_h,
                               int   max_rows_per_col = 12)
{
    GridLayout g;
    g.entries = n;
    if (n <= 0 || row_h <= 0.0f)
        return g;

    // A single column never grows wider than the legend region: callers fit
    // (ellipsize) labels to column_width() when drawing (audit S04).
    col_w = std::min(col_w, std::max(0.0f, max_w - 2.0f * pad_x));

    const int rows_fit = std::max(1, static_cast<int>(std::floor((max_h - 2.0f * pad_y) / row_h)));
    const int rows_cap = std::max(1, std::min(rows_fit, max_rows_per_col));

    auto width_for = [&](int c)
    { return 2.0f * pad_x + static_cast<float>(c) * col_w + static_cast<float>(c - 1) * col_gap; };

    int cols = (n + rows_cap - 1) / rows_cap;
    if (cols > 1 && width_for(cols) > max_w)
    {
        // Too wide: use as many columns as fit, then let the rows grow up to
        // the available height (and scroll only beyond that).
        const int cols_fit =
            static_cast<int>(std::floor((max_w - 2.0f * pad_x + col_gap) / (col_w + col_gap)));
        cols = std::max(1, std::min(cols, cols_fit));
    }
    const int rows = (n + cols - 1) / cols;   // balance entries across columns

    g.cols         = cols;
    g.rows         = rows;
    g.visible_rows = std::min(rows, rows_fit);
    g.scroll       = rows > rows_fit;
    g.width        = width_for(cols);
    g.height       = 2.0f * pad_y + static_cast<float>(g.visible_rows) * row_h;
    g.cell_w       = col_w;
    g.cell_h       = row_h;
    g.shown        = n;
    return g;
}

// Text of the overflow indicator cell drawn by compute_static_grid layouts.
inline std::string overflow_text(int hidden)
{
    return "+" + std::to_string(hidden) + " more";
}

// Lines of the hover tooltip of a "+N more" cell: the labels of the entries
// the cell summarises (entries[shown..]), in legend order.  At most
// `max_lines` labels are listed; the rest are counted on a final
// "... and K more" line so the tooltip itself stays bounded.
inline std::vector<std::string> overflow_tooltip_lines(std::span<const std::string> labels,
                                                       int                          shown,
                                                       int                          max_lines = 20)
{
    std::vector<std::string> out;
    const int                n      = static_cast<int>(labels.size());
    const int                first  = std::clamp(shown, 0, n);
    const int                hidden = n - first;
    if (hidden <= 0)
        return out;
    // List every label when only one more would be summarised by the last line.
    const int listed = hidden <= max_lines + 1 ? hidden : std::max(0, max_lines);
    out.assign(labels.begin() + first, labels.begin() + first + listed);
    if (listed < hidden)
        out.push_back("\xE2\x80\xA6 and " + std::to_string(hidden - listed) + " more");
    return out;
}

inline std::vector<std::string> overflow_tooltip_lines(std::span<Series* const> entries,
                                                       int                      shown,
                                                       int                      max_lines = 20)
{
    std::vector<std::string> labels;
    labels.reserve(entries.size());
    for (const Series* s : entries)
        labels.push_back(s ? s->label() : std::string{});
    return overflow_tooltip_lines(std::span<const std::string>(labels), shown, max_lines);
}

// Static (non-scrollable) legend layout for image export (PNG / GPU
// readback), where a scrolling legend would silently lose entries.  Policy:
//   1. Use the regular compute_grid layout when it needs no scrolling.
//   2. Otherwise retry with the tighter row height `min_row_h`.
//   3. If every entry still cannot fit, fill every visible cell but the last
//      with entries (column-major, in order) and use the last cell for an
//      explicit "+N more" indicator (overflow_text), so omitted entries are
//      always reported rather than dropped silently.  `overflow_w` is the
//      width of the widest possible indicator text; columns are widened to
//      hold it if needed.
// The result never scrolls: rows == visible_rows, and `shown` + `overflow`
// == n.  The interactive ImGui legend keeps using compute_grid and scrolls.
//
// Font size (shared by the GPU/PNG and SVG legends): an explicit
// LegendConfig::font_size is used exactly, with row_h = font_size + 6 and
// min_row_h = font_size + 2 (the window legend's row height too), and is
// never shrunk to make more entries fit.  Only the automatic size (0) may
// fall back to a smaller font before entries are summarised; the SVG auto
// size (12.5 px) is already below the GPU tick font, so only the GPU path
// has a smaller font to try.
inline GridLayout compute_static_grid(int   n,
                                      float col_w,
                                      float row_h,
                                      float min_row_h,
                                      float overflow_w,
                                      float pad_x,
                                      float pad_y,
                                      float col_gap,
                                      float max_w,
                                      float max_h,
                                      int   max_rows_per_col = 12)
{
    GridLayout g =
        compute_grid(n, col_w, row_h, pad_x, pad_y, col_gap, max_w, max_h, max_rows_per_col);
    if (!g.scroll)
        return g;

    const float tight_h = min_row_h > 0.0f ? std::min(row_h, min_row_h) : row_h;
    if (tight_h < row_h)
    {
        g = compute_grid(n, col_w, tight_h, pad_x, pad_y, col_gap, max_w, max_h, max_rows_per_col);
        if (!g.scroll)
            return g;
    }

    const float cell_w = std::max(col_w, overflow_w);
    if (cell_w > col_w)
        g = compute_grid(n, cell_w, tight_h, pad_x, pad_y, col_gap, max_w, max_h, max_rows_per_col);
    if (!g.scroll)   // a wider column can only reduce capacity, but be safe
        return g;

    const int cells = g.cols * g.visible_rows;
    g.rows          = g.visible_rows;
    g.scroll        = false;
    g.shown         = std::max(0, std::min(n, cells - 1));
    g.overflow      = n - g.shown;
    return g;
}

namespace detail
{
inline bool apply_scale(ScaleType s, double v, double& out)
{
    switch (s)
    {
        case ScaleType::Log10:
            if (!(v > 0.0))
                return false;
            out = std::log10(v);
            return true;
        case ScaleType::Log2:
            if (!(v > 0.0))
                return false;
            out = std::log2(v);
            return true;
        case ScaleType::Sqrt:   // signed square root, as in core/axis_scale.hpp
            out = std::copysign(std::sqrt(std::abs(v)), v);
            return std::isfinite(v);
        default:
            out = v;
            return std::isfinite(v);
    }
}

inline Rect corner_rect(LegendPosition pos, const Rect& vp, float w, float h, float margin)
{
    Rect r;
    r.w = w;
    r.h = h;
    switch (pos)
    {
        case LegendPosition::TopLeft:
            r.x = vp.x + margin;
            r.y = vp.y + margin;
            break;
        case LegendPosition::BottomLeft:
            r.x = vp.x + margin;
            r.y = vp.y + vp.h - h - margin;
            break;
        case LegendPosition::BottomRight:
            r.x = vp.x + vp.w - w - margin;
            r.y = vp.y + vp.h - h - margin;
            break;
        case LegendPosition::OutsideRight:   // vp is the outside strip (legend_area)
            r.x = vp.x;
            r.y = vp.y;
            break;
        case LegendPosition::TopRight:
        default:
            r.x = vp.x + vp.w - w - margin;
            r.y = vp.y + margin;
            break;
    }
    return r;
}
}   // namespace detail

// Candidate corners for LegendPosition::Best, in tie-break preference order.
inline constexpr std::array<LegendPosition, 4> BEST_CANDIDATES = {
    LegendPosition::TopRight,
    LegendPosition::TopLeft,
    LegendPosition::BottomLeft,
    LegendPosition::BottomRight,
};

// Overlap weight of a legend that is fully covered by filled series area.  A
// partly covered legend scores proportionally (covering half of it is worth
// ~100 stray points), so "Best" avoids bars, boxes, violins, histograms,
// bands and shapes rather than only their outline vertices.
inline constexpr float FILL_OVERLAP_WEIGHT = 200.0f;

namespace detail
{
// The geometry of one 2D series as the placement scorer sees it: sampled
// points (lines, markers, outlines, outliers) and filled triangles
// (interleaved x, y, alpha per vertex, in data coordinates).
struct ScoredGeometry
{
    std::span<const float> xs;
    std::span<const float> ys;
    std::span<const float> extra_xs;   // e.g. box-plot outliers
    std::span<const float> extra_ys;
    std::span<const float> fill_verts;
    bool                   connected = false;   // xs/ys form a polyline (NaN = break)
    float                  radius    = 0.0f;    // marker radius in pixels (points)

    // xs/ys of a series without one array of floats: about max_samples of its
    // points.
    std::vector<float> sampled_x, sampled_y;
};

inline bool scored_geometry(const Series& s, ScoredGeometry& g, size_t max_samples)
{
    const auto sample = [&g, max_samples](const auto& points)
    {
        const size_t n      = points.point_count();
        const size_t stride = std::max<size_t>(1, n / std::max<size_t>(1, max_samples));
        g.sampled_x.reserve(n / stride + 1);
        g.sampled_y.reserve(n / stride + 1);
        for (size_t i = 0; i < n; i += stride)
        {
            g.sampled_x.push_back(static_cast<float>(points.x_at(i)));
            g.sampled_y.push_back(static_cast<float>(points.y_at(i)));
        }
        g.xs = g.sampled_x;
        g.ys = g.sampled_y;
    };
    const auto read = [&g, &sample](const auto& points)
    {
        const data::SampleView x = x_samples(points);
        const data::SampleView y = y_samples(points);
        if (x.contiguous() && y.contiguous())
        {
            g.xs = x.floats();
            g.ys = y.floats();
        }
        else
            sample(points);
    };
    if (auto* ls = dynamic_cast<const LineSeries*>(&s))
    {
        read(*ls);
        g.connected = ls->plot_style().has_line();
        if (ls->plot_style().has_marker())
            g.radius = 0.5f * ls->marker_size();
    }
    else if (auto* cl = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        sample(*cl);
        g.connected = cl->plot_style().has_line();
        if (cl->plot_style().has_marker())
            g.radius = 0.5f * cl->marker_size();
    }
    else if (auto* ss = dynamic_cast<const ScatterSeries*>(&s))
    {
        read(*ss);
        g.radius = 0.5f * std::max(ss->size(), ss->marker_size());
    }
    else if (auto* bs = dynamic_cast<const BarSeries*>(&s))
    {
        g.xs         = bs->x_data();
        g.ys         = bs->y_data();
        g.fill_verts = bs->fill_verts();
    }
    else if (auto* hs = dynamic_cast<const HistogramSeries*>(&s))
    {
        g.xs         = hs->x_data();
        g.ys         = hs->y_data();
        g.fill_verts = hs->fill_verts();
    }
    else if (auto* bp = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        g.xs         = bp->x_data();
        g.ys         = bp->y_data();
        g.extra_xs   = bp->outlier_x();
        g.extra_ys   = bp->outlier_y();
        g.fill_verts = bp->fill_verts();
    }
    else if (auto* vn = dynamic_cast<const ViolinSeries*>(&s))
    {
        g.xs         = vn->x_data();
        g.ys         = vn->y_data();
        g.fill_verts = vn->fill_verts();
    }
    else if (auto* bd = dynamic_cast<const BandSeries*>(&s))
    {
        g.xs         = bd->x_data();
        g.ys         = bd->y_data();
        g.fill_verts = bd->fill_verts();
    }
    else if (auto* sh = dynamic_cast<const ShapeSeries*>(&s))
    {
        g.xs         = sh->x_data();
        g.ys         = sh->y_data();
        g.fill_verts = sh->fill_verts();
    }
    else if (auto* st = dynamic_cast<const StemSeries*>(&s))
    {
        g.xs        = st->x_data();
        g.ys        = st->y_data();
        g.connected = true;
    }
    else
    {
        return false;
    }
    return true;
}

// Length of segment (x0, y0)-(x1, y1) inside rectangle r (Liang-Barsky clip).
inline float segment_rect_length(float x0, float y0, float x1, float y1, const Rect& r)
{
    const float dx   = x1 - x0;
    const float dy   = y1 - y0;
    float       t0   = 0.0f;
    float       t1   = 1.0f;
    const float p[4] = {-dx, dx, -dy, dy};
    const float q[4] = {x0 - r.x, r.x + r.w - x0, y0 - r.y, r.y + r.h - y0};
    for (int i = 0; i < 4; ++i)
    {
        if (p[i] == 0.0f)
        {
            if (q[i] < 0.0f)
                return 0.0f;   // parallel and outside
            continue;
        }
        const float t = q[i] / p[i];
        if (p[i] < 0.0f)
            t0 = std::max(t0, t);
        else
            t1 = std::min(t1, t);
        if (t0 > t1)
            return 0.0f;
    }
    return (t1 - t0) * std::sqrt(dx * dx + dy * dy);
}

// Area of the intersection of triangle (a, b, c) with rectangle r, by
// clipping the triangle against the four rectangle edges (Sutherland-Hodgman).
inline float triangle_rect_overlap(const std::array<float, 6>& tri, const Rect& r)
{
    // A triangle clipped by 4 half-planes has at most 7 vertices.
    std::array<float, 2 * 8> in{};
    std::array<float, 2 * 8> out{};
    int                      n = 3;
    for (int i = 0; i < 6; ++i)
        in[i] = tri[i];

    const float lo[2] = {r.x, r.y};
    const float hi[2] = {r.x + r.w, r.y + r.h};
    for (int edge = 0; edge < 4 && n > 0; ++edge)
    {
        const int   axis   = edge & 1;   // 0: x, 1: y
        const bool  is_min = edge < 2;   // keep v >= lo, else v <= hi
        const float bound  = is_min ? lo[axis] : hi[axis];
        auto        inside = [&](int k)
        { return is_min ? in[2 * k + axis] >= bound : in[2 * k + axis] <= bound; };
        int m = 0;
        for (int k = 0; k < n; ++k)
        {
            const int  j  = (k + n - 1) % n;   // previous vertex
            const bool ik = inside(k);
            const bool ij = inside(j);
            if (ik != ij)
            {
                const float t  = (bound - in[2 * j + axis]) / (in[2 * k + axis] - in[2 * j + axis]);
                out[2 * m]     = in[2 * j] + t * (in[2 * k] - in[2 * j]);
                out[2 * m + 1] = in[2 * j + 1] + t * (in[2 * k + 1] - in[2 * j + 1]);
                ++m;
            }
            if (ik)
            {
                out[2 * m]     = in[2 * k];
                out[2 * m + 1] = in[2 * k + 1];
                ++m;
            }
        }
        n  = m;
        in = out;
    }
    float area2 = 0.0f;   // shoelace
    for (int k = 0; k < n; ++k)
    {
        const int j = (k + 1) % n;
        area2 += in[2 * k] * in[2 * j + 1] - in[2 * j] * in[2 * k + 1];
    }
    return 0.5f * std::abs(area2);
}
}   // namespace detail

// Overlap of a legend of size w x h placed at the given corner with the
// visible 2D series: one per (sampled) data / outline point inside the
// legend (grown by CLEARANCE, and by the marker radius for markers), one per
// SEGMENT_PX_PER_POINT pixels of line segment crossing it (so a sparse line
// that cuts through the box between two samples still counts), plus
// FILL_OVERLAP_WEIGHT times the fraction of the legend covered by filled
// areas (bars, histograms, boxes, violins, bands, shapes).  Several corners
// are scored in one pass over the data.
template <size_t N>
std::array<size_t, N> overlap_scores(const Axes&                          axes,
                                     const Rect&                          vp,
                                     const std::array<LegendPosition, N>& corners,
                                     float                                w,
                                     float                                h,
                                     float                                margin,
                                     size_t max_samples_per_series = 4096,
                                     float  clearance              = CLEARANCE,
                                     size_t marker_weight          = 1)
{
    // Score a slightly inflated box so data that merely grazes the legend's
    // edge (a whisker tip, a violin's tail) also counts as crowding it.
    std::array<Rect, N> boxes;
    for (size_t b = 0; b < N; ++b)
    {
        Rect& r = boxes[b];
        r       = detail::corner_rect(corners[b], vp, w, h, margin);
        r.x -= clearance;
        r.y -= clearance;
        r.w += 2.0f * clearance;
        r.h += 2.0f * clearance;
    }

    const AxisLimits xl = axes.x_limits();
    const AxisLimits yl = axes.y_limits();
    double           x0 = 0.0, x1 = 1.0, y0 = 0.0, y1 = 1.0;
    if (!detail::apply_scale(axes.xscale(), xl.min, x0)
        || !detail::apply_scale(axes.xscale(), xl.max, x1)
        || !detail::apply_scale(axes.yscale(), yl.min, y0)
        || !detail::apply_scale(axes.yscale(), yl.max, y1))
        return {};
    const double dx = x1 - x0;
    const double dy = y1 - y0;
    if (!(std::abs(dx) > 0.0) || !(std::abs(dy) > 0.0) || vp.w <= 0.0f || vp.h <= 0.0f)
        return {};

    double xoff     = 0.0;
    double yoff     = 0.0;
    auto   to_pixel = [&](double x, double y, float& px, float& py)
    {
        double sx = 0.0, sy = 0.0;
        if (!detail::apply_scale(axes.xscale(), xoff + x, sx)
            || !detail::apply_scale(axes.yscale(), yoff + y, sy))
            return false;
        px = vp.x + static_cast<float>((sx - x0) / dx) * vp.w;
        py = vp.y + static_cast<float>(1.0 - (sy - y0) / dy) * vp.h;
        return true;
    };
    std::array<size_t, N> count{};
    std::array<float, N>  covered_area{};   // legend pixels covered by filled areas
    std::array<float, N>  line_px{};        // pixels of line segments under the legend

    // Counts the points inside each box grown by @p radius, @p weight each, and
    // with @p connected the pixels of the line between them inside the box.
    auto score_points = [&](std::span<const float> xs,
                            std::span<const float> ys,
                            float                  radius,
                            size_t                 weight,
                            bool                   connected)
    {
        const size_t n      = std::min(xs.size(), ys.size());
        const size_t stride = std::max<size_t>(1, n / std::max<size_t>(1, max_samples_per_series));
        std::array<float, N> len{};
        bool                 have = false;
        float                lx = 0.0f, ly = 0.0f;
        for (size_t i = 0; i < n; i += stride)
        {
            float px = 0.0f, py = 0.0f;
            if (!std::isfinite(xs[i]) || !std::isfinite(ys[i]) || !to_pixel(xs[i], ys[i], px, py))
            {
                have = false;   // NaN gap or unplottable point breaks the line
                continue;
            }
            for (size_t b = 0; b < N; ++b)
            {
                const Rect& r = boxes[b];
                if (px >= r.x - radius && px <= r.x + r.w + radius && py >= r.y - radius
                    && py <= r.y + r.h + radius)
                    count[b] += weight;
                // Most segments lie on one side of the box: no need to clip them.
                if (connected && have && std::max(lx, px) >= r.x && std::min(lx, px) <= r.x + r.w
                    && std::max(ly, py) >= r.y && std::min(ly, py) <= r.y + r.h)
                    len[b] += detail::segment_rect_length(lx, ly, px, py, r);
            }
            lx   = px;
            ly   = py;
            have = true;
        }
        for (size_t b = 0; b < N; ++b)
            line_px[b] += len[b];
    };

    for (const auto& sp : axes.series())
    {
        detail::ScoredGeometry g;
        if (!sp || !sp->visible() || !detail::scored_geometry(*sp, g, max_samples_per_series))
            continue;
        xoff = sp->x_offset();
        yoff = sp->y_offset();
        score_points(g.xs, g.ys, g.radius, g.connected ? 1 : marker_weight, g.connected);
        score_points(g.extra_xs, g.extra_ys, 0.0f, 1, false);

        const size_t tris = g.fill_verts.size() / 9;   // 3 vertices of {x, y, alpha}
        for (size_t t = 0; t < tris; ++t)
        {
            std::array<float, 6> tri{};
            bool                 ok = true;
            for (int v = 0; v < 3 && ok; ++v)
            {
                const float* vert = g.fill_verts.data() + (t * 3 + v) * 3;
                ok                = to_pixel(vert[0], vert[1], tri[2 * v], tri[2 * v + 1]);
            }
            if (!ok)
                continue;
            // Cheap bounding-box reject before clipping.
            const float min_x = std::min({tri[0], tri[2], tri[4]});
            const float max_x = std::max({tri[0], tri[2], tri[4]});
            const float min_y = std::min({tri[1], tri[3], tri[5]});
            const float max_y = std::max({tri[1], tri[3], tri[5]});
            for (size_t b = 0; b < N; ++b)
            {
                const Rect& r = boxes[b];
                if (max_x < r.x || min_x > r.x + r.w || max_y < r.y || min_y > r.y + r.h)
                    continue;
                covered_area[b] += detail::triangle_rect_overlap(tri, r);
            }
        }
    }
    for (const StateStrip& strip : state_strips(axes))
        for (size_t b = 0; b < N; ++b)
        {
            const Rect& r  = boxes[b];
            const Rect& s  = strip.row;
            const float iw = std::min(r.x + r.w, s.x + s.w) - std::max(r.x, s.x);
            const float ih = std::min(r.y + r.h, s.y + s.h) - std::max(r.y, s.y);
            covered_area[b] += std::max(0.0f, iw) * std::max(0.0f, ih);
        }
    std::array<size_t, N> scores{};
    for (size_t b = 0; b < N; ++b)
    {
        const float coverage = std::min(1.0f, covered_area[b] / (boxes[b].w * boxes[b].h));
        scores[b] = count[b] + static_cast<size_t>(std::lround(coverage * FILL_OVERLAP_WEIGHT))
                    + static_cast<size_t>(std::lround(line_px[b] / SEGMENT_PX_PER_POINT));
    }
    return scores;
}

// overlap_scores() of one corner.
inline size_t overlap_score(const Axes&    axes,
                            const Rect&    vp,
                            LegendPosition pos,
                            float          w,
                            float          h,
                            float          margin,
                            size_t         max_samples_per_series = 4096,
                            float          clearance              = CLEARANCE,
                            size_t         marker_weight          = 1)
{
    return overlap_scores<1>(axes,
                             vp,
                             {pos},
                             w,
                             h,
                             margin,
                             max_samples_per_series,
                             clearance,
                             marker_weight)[0];
}

// Fingerprint of what the Best corner is computed from: the plot rect, the
// legend size, the view limits and each series' data / visibility (also of
// a twinx() twin).  Selection, hover and other UI state are not part of it.
inline std::uint64_t best_corner_inputs(const AxesBase& axes, const Rect& vp, float w, float h)
{
    std::uint64_t hash = 1469598103934665603ull;   // FNV-1a
    auto          mix  = [&](std::uint64_t v)
    {
        hash ^= v;
        hash *= 1099511628211ull;
    };
    auto mix_f = [&](double v)
    {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        mix(bits);
    };
    for (float v : {vp.x, vp.y, vp.w, vp.h, w, h})
        mix_f(v);
    auto mix_axes = [&](const AxesBase& a)
    {
        if (const auto* a2 = dynamic_cast<const Axes*>(&a))
        {
            const AxisLimits xl = a2->x_limits();
            const AxisLimits yl = a2->y_limits();
            for (double v : {xl.min, xl.max, yl.min, yl.max})
                mix_f(v);
            mix(static_cast<std::uint64_t>(a2->xscale()) << 8
                | static_cast<std::uint64_t>(a2->yscale()));
        }
        for (const auto& sp : a.series())
        {
            if (!sp)
                continue;
            mix(reinterpret_cast<std::uintptr_t>(sp.get()));
            mix(sp->change_generation());
            mix(sp->visible() ? 1u : 0u);
        }
    };
    mix_axes(axes);
    if (const auto* a2 = dynamic_cast<const Axes*>(&axes); a2 && a2->twin())
        mix_axes(*a2->twin());
    return hash;
}

// Weight of a marker hidden by the legend when it is asked whether the legend
// fits inside at all.
inline constexpr size_t CROWDED_MARKER_WEIGHT = 10;

// overlap_score() of every corner of BEST_CANDIDATES, kept in the axes until
// the view, the data or the legend changes: the layout and the drawing both ask
// in every frame, and it reads thousands of points of each series.
enum class ScoreUse : std::uint8_t
{
    ChooseCorner,
    FitsInside,
};

inline std::array<size_t, 4> corner_scores(const Axes& axes,
                                           const Rect& vp,
                                           float       w,
                                           float       h,
                                           float       margin,
                                           ScoreUse    use)
{
    const std::span<Axes::LegendScores> all = axes.legend_scores();
    const std::span<Axes::LegendScores> kept =
        use == ScoreUse::ChooseCorner ? all.first(1) : all.subspan(1);
    // Odd, so that it is never the 0 of an empty cache.
    const std::uint64_t inputs =
        ((best_corner_inputs(axes, vp, w, h) ^ std::bit_cast<std::uint32_t>(margin))
         * 1099511628211ull)
        | 1u;
    for (const Axes::LegendScores& k : kept)
        if (k.inputs == inputs)
            return k.corner;
    // The oldest makes room.
    std::shift_right(kept.begin(), kept.end(), 1);
    Axes::LegendScores& scores = kept.front();
    // A twinx() twin draws over the same plot area in its own y range, and its
    // entries share this legend: its data must be avoided too.
    const Axes* twin = use == ScoreUse::ChooseCorner ? axes.twin() : nullptr;
    if (use == ScoreUse::ChooseCorner)
    {
        scores.corner = overlap_scores(axes, vp, BEST_CANDIDATES, w, h, margin);
        if (twin)
        {
            const auto hidden = overlap_scores(*twin, vp, BEST_CANDIDATES, w, h, margin);
            for (size_t i = 0; i < hidden.size(); ++i)
                scores.corner[i] += hidden[i];
        }
    }
    else
        // The legend box itself (no clearance: grazing is fine), and each
        // hidden marker counts more: it is a data point lost.
        scores.corner = overlap_scores(axes,
                                       vp,
                                       BEST_CANDIDATES,
                                       w,
                                       h,
                                       margin,
                                       4096,
                                       0.0f,
                                       CROWDED_MARKER_WEIGHT);
    scores.inputs = inputs;
    return scores.corner;
}

// Pick the corner whose legend rectangle covers the fewest data points.
// `current` (if a real corner) is kept unless another corner is clearly
// better, which stops the legend from jumping around on streaming data.
inline LegendPosition choose_best_corner(const Axes&    axes,
                                         const Rect&    vp,
                                         float          w,
                                         float          h,
                                         float          margin,
                                         LegendPosition current = LegendPosition::None)
{
    LegendPosition best       = BEST_CANDIDATES[0];
    size_t         best_score = static_cast<size_t>(-1);
    size_t         cur_score  = static_cast<size_t>(-1);
    const auto     scores     = corner_scores(axes, vp, w, h, margin, ScoreUse::ChooseCorner);
    for (size_t i = 0; i < BEST_CANDIDATES.size(); ++i)
    {
        const LegendPosition pos = BEST_CANDIDATES[i];
        const size_t         s   = scores[i];
        if (pos == current)
            cur_score = s;
        if (s < best_score)
        {
            best_score = s;
            best       = pos;
        }
    }
    if (cur_score != static_cast<size_t>(-1))
    {
        // Hysteresis: only move if it removes a meaningful amount of overlap.
        if (cur_score <= best_score + 2 || cur_score * 4 <= best_score * 5)
            return current;
    }
    return best;
}

// Rate limit for the automatic ("Best") corner.  The first choice is taken
// as is.  After that the legend stays where it is while `frozen` (the view is
// following live data, or a mouse button is held: a drag must not make the
// legend jump away under the pointer) and moves at most once per
// BEST_CORNER_MIN_INTERVAL_S.  `last_move_s` is the caller's per-legend
// timestamp of the last move.
inline constexpr double BEST_CORNER_MIN_INTERVAL_S = 5.0;

inline LegendPosition hold_best_corner(LegendPosition previous,
                                       LegendPosition candidate,
                                       bool           frozen,
                                       double         now_s,
                                       double&        last_move_s)
{
    if (previous == LegendPosition::None || previous == LegendPosition::Best)
    {
        last_move_s = now_s;
        return candidate;
    }
    if (candidate == previous)
        return previous;
    if (frozen || now_s - last_move_s < BEST_CORNER_MIN_INTERVAL_S)
        return previous;
    last_move_s = now_s;
    return candidate;
}

// Whether a plot's data keeps changing, as it does when a program streams into
// it or animates it.  Its legend then stays in its corner, whoever moves the
// view.  One change, or a few of a program that builds its plot, do not count.
struct StreamingData
{
    static constexpr double MAX_GAP_S   = 2.0;
    static constexpr int    MIN_CHANGES = 5;

    std::uint64_t data       = 0;
    double        changed_at = 0.0;
    int           changes    = 0;

    bool update(std::uint64_t now_data, double now_s)
    {
        if (now_s - changed_at > MAX_GAP_S)
            changes = 0;
        if (now_data != data)
        {
            data       = now_data;
            changed_at = now_s;
            ++changes;
        }
        return changes >= MIN_CHANGES;
    }
};

// A number that changes with the data of @p axes and its twin.
inline std::uint64_t data_generation(const AxesBase& axes)
{
    std::uint64_t sum = 0;
    for (const auto& s : axes.series())
        if (s)
            sum += s->change_generation();
    if (const auto* a2 = dynamic_cast<const Axes*>(&axes); a2 && a2->twin())
        for (const auto& s : a2->twin()->series())
            if (s)
                sum += s->change_generation();
    return sum;
}

// hold_best_corner(), and in addition the corner stays while nothing it is
// computed from changed since the last decision (`inputs`, see
// best_corner_inputs(); `last_inputs` is the caller's per-legend copy).  So
// once the rate limit has run out, a click in the Inspector, a selection or
// a hover does not move the legend: it moves only right after a change of
// view, plot size, legend size or data.  A decision put off, by a drag or by
// the rate limit, is not recorded, so the corner is looked at again after it.  `candidate()` scores
// the corners against the data, so it is called only when the legend may move.
template <typename Candidate>
LegendPosition hold_best_corner(LegendPosition previous,
                                Candidate&&    candidate,
                                bool           frozen,
                                double         now_s,
                                double&        last_move_s,
                                std::uint64_t  inputs,
                                std::uint64_t& last_inputs)
{
    const bool placed = previous != LegendPosition::None && previous != LegendPosition::Best;
    if (placed && inputs == last_inputs)
        return previous;
    if (placed && (frozen || now_s - last_move_s < BEST_CORNER_MIN_INTERVAL_S))
        return previous;
    if (!frozen)
        last_inputs = inputs;
    return hold_best_corner(previous, candidate(), frozen, now_s, last_move_s);
}

// Resolve a configured position to a concrete corner.  Best picks the corner
// with the least data overlap (with hysteresis against `previous`); None is
// returned unchanged (callers hide the legend).  Data overlap is only scored
// for 2D axes: a 3D view's projection changes with the camera, so Best maps
// to TopLeft there, clear of the view cube in the top-right corner.
inline LegendPosition resolve_position(const AxesBase& axes,
                                       const Rect&     vp,
                                       float           w,
                                       float           h,
                                       LegendPosition  requested,
                                       LegendPosition  previous = LegendPosition::None)
{
    if (requested != LegendPosition::Best)
        return requested;
    if (const auto* a2 = dynamic_cast<const Axes*>(&axes))
        return choose_best_corner(*a2, vp, w, h, MARGIN, previous);
    return LegendPosition::TopLeft;
}

// Region a legend lays itself out in: the plot area for the inside
// positions, the strip the figure layout reserved right of the axes
// (AxesBase::outside_legend_area(), minus OUTSIDE_GAP) for OutsideRight.
// Callers size the legend grid to this region and pass it to fits()/place().
inline Rect legend_area(const AxesBase& axes, LegendPosition pos)
{
    if (pos != LegendPosition::OutsideRight)
        return axes.viewport();
    Rect a = axes.outside_legend_area();
    a.x += OUTSIDE_GAP;
    a.w = std::max(0.0f, a.w - OUTSIDE_GAP);
    // Top-aligned with the plot area (the strip spans the layout cell).
    a.y = axes.viewport().y;
    a.h = axes.viewport().h;
    return a;
}

// Largest legend box (width, height) the grid layout may use inside
// legend_area(): the area minus the corner MARGIN on both sides for inside
// positions, the whole strip for OutsideRight.
inline float max_box_w(const Rect& area, LegendPosition pos)
{
    return pos == LegendPosition::OutsideRight ? area.w : area.w - 2.0f * MARGIN;
}
inline float max_box_h(const Rect& area, LegendPosition pos)
{
    return pos == LegendPosition::OutsideRight ? area.h : area.h - 2.0f * MARGIN;
}

// True if a w x h legend fits inside the viewport with the CLAMP_INSET
// border.  Legends that do not (e.g. tiny subplot cells where not even one
// row fits) are skipped rather than drawn over neighbouring plots.
inline bool fits(const Rect& vp, float w, float h, LegendPosition pos = LegendPosition::TopRight)
{
    if (pos == LegendPosition::OutsideRight)   // vp is the outside strip: no inset
        return w > 0.0f && w <= vp.w + 0.5f && h <= vp.h;
    return w <= vp.w - 2.0f * CLAMP_INSET && h <= vp.h - 2.0f * CLAMP_INSET;
}

// ── Plot-area protection for inside legends ─────────────────────────────────
// A dense inside legend (any position but OutsideRight) must leave most of
// its plot visible.  It never covers more than INSIDE_MAX_COVERAGE of the
// plot area, and a legend that is summarised anyway ("+N more") is also kept
// within INSIDE_MAX_HEIGHT of the plot height, so a single tall column cannot
// hide one side of every curve.  The box loses rows (it may gain columns
// when the height cap leaves room for them); entries that no longer fit fold
// into the "+N more" cell.  Labels keep their font size.  The cap never cuts
// a legend below INSIDE_MIN_ROWS rows (or the rows it had), so short legends
// in small subplots stay complete.  Explicit positions are kept: only the box
// shrinks.  A summarised legend is also kept within INSIDE_MAX_WIDTH of the
// plot width (but always gets one full column), so in a narrow pane it sits
// in one corner quadrant instead of a band across the whole plot.
inline constexpr float INSIDE_MAX_COVERAGE = 0.35f;
inline constexpr float INSIDE_MAX_HEIGHT   = 0.5f;
inline constexpr float INSIDE_MAX_WIDTH    = 0.5f;
inline constexpr int   INSIDE_MIN_ROWS     = 4;

// The static legend grid every legend drawer (window, GPU/PNG, SVG) uses:
// compute_static_grid() inside legend_area() @p area for position @p pos,
// then, for inside positions, the plot-area caps above.  Other arguments as
// compute_static_grid.
inline GridLayout compute_legend_grid(int            n,
                                      float          col_w,
                                      float          row_h,
                                      float          min_row_h,
                                      float          overflow_w,
                                      float          pad_x,
                                      float          pad_y,
                                      float          col_gap,
                                      const Rect&    area,
                                      LegendPosition pos)
{
    auto grid = [&](float max_w, float max_h)
    {
        return compute_static_grid(n,
                                   col_w,
                                   row_h,
                                   min_row_h,
                                   overflow_w,
                                   pad_x,
                                   pad_y,
                                   col_gap,
                                   max_w,
                                   max_h);
    };
    const float full_w = max_box_w(area, pos);
    GridLayout  g      = grid(full_w, max_box_h(area, pos));
    if (pos == LegendPosition::OutsideRight || g.rows <= 0 || !(g.width > 0.0f))
        return g;

    const float limit    = INSIDE_MAX_COVERAGE * area.w * area.h;
    const int   min_rows = std::min(INSIDE_MIN_ROWS, g.visible_rows);
    auto        min_h    = [&](const GridLayout& l)
    { return 2.0f * pad_y + static_cast<float>(std::min(min_rows, l.visible_rows)) * l.cell_h; };
    // The small slack keeps float error from dropping a row that exactly fits.
    constexpr float SLACK = 0.01f;

    // 1. A summarised (or oversized) legend stays within INSIDE_MAX_HEIGHT
    //    and INSIDE_MAX_WIDTH (one column always fits); spare width within
    //    that may take extra columns.
    const float max_h     = std::max(min_h(g), INSIDE_MAX_HEIGHT * area.h);
    const float one_col_w = 2.0f * pad_x + std::max(col_w, overflow_w);
    const float max_w     = std::min(full_w, std::max(one_col_w, INSIDE_MAX_WIDTH * area.w));
    if ((g.overflow > 0 || g.width * g.height > limit)
        && (g.height > max_h || g.width > max_w + SLACK))
        g = grid(max_w + SLACK, max_h + SLACK);

    // 2. Coverage cap: same width (no extra columns), fewer rows.
    if (g.width * g.height > limit)
    {
        const float cap_h = std::max(min_h(g), limit / g.width);
        if (cap_h < g.height)
            g = grid(g.width + SLACK, cap_h + SLACK);
    }
    return g;
}

// Fraction of @p area a legend box of @p g covers (0 for an empty area).
inline float grid_coverage(const GridLayout& g, const Rect& area)
{
    const float a = area.w * area.h;
    return a > 0.0f ? (g.width * g.height) / a : 0.0f;
}

// ── Wheel scrolling of a summarised interactive legend ──────────────────────
// The window legend shows `shown` consecutive entries starting at a scroll
// offset; the mouse wheel over the legend moves that offset by
// SCROLL_ENTRIES_PER_NOTCH entries per notch (wheel > 0 scrolls back toward
// the first entry), clamped so the box is always full.  The "+N more" cell
// then summarises the entries before and after the visible run.
inline constexpr float SCROLL_ENTRIES_PER_NOTCH = 3.0f;

// Largest scroll offset of @p n entries showing @p shown at a time.
inline int max_scroll(int n, int shown)
{
    return std::max(0, n - std::max(0, shown));
}

// New (fractional) scroll offset after a wheel movement of @p wheel notches.
inline float scroll_offset(float offset, float wheel, int n, int shown)
{
    const float next = offset - wheel * SCROLL_ENTRIES_PER_NOTCH;
    if (!std::isfinite(next))
        return 0.0f;
    return std::clamp(next, 0.0f, static_cast<float>(max_scroll(n, shown)));
}

// First visible entry for a (fractional) scroll offset.
inline int scroll_first(float offset, int n, int shown)
{
    const int first = std::isfinite(offset) ? static_cast<int>(std::lround(offset)) : 0;
    return std::clamp(first, 0, max_scroll(n, shown));
}

// Text of the window legend's overflow cell while entries [first, first +
// shown) of n are visible: "+N more" when the run starts at the first entry,
// else the entries above and below it (up arrow 15, down arrow 9), so the ones
// scrolled past are not counted as "more".  Never wider than
// overflow_text(n), which the cell is sized for.
inline std::string scrolled_overflow_text(int n, int first, int shown)
{
    first           = std::clamp(first, 0, max_scroll(n, shown));
    const int below = std::max(0, n - first - std::max(0, shown));
    if (first == 0)
        return overflow_text(below);
    std::string out = "\xE2\x86\x91" + std::to_string(first);   // U+2191 up arrow
    if (below > 0)
        out += " \xE2\x86\x93" + std::to_string(below);   // U+2193 down arrow
    return out;
}

// Indices of the entries a "+N more" cell summarises when entries
// [first, first + shown) are visible: those before the run, then those after.
inline std::vector<int> hidden_entry_indices(int n, int first, int shown)
{
    std::vector<int> out;
    first          = std::clamp(first, 0, max_scroll(n, shown));
    const int last = std::min(n, first + std::max(0, shown));
    out.reserve(static_cast<size_t>(std::max(0, n - (last - first))));
    for (int i = 0; i < first; ++i)
        out.push_back(i);
    for (int i = last; i < n; ++i)
        out.push_back(i);
    return out;
}

// Series that get a legend entry, in axes order: labeled and not hidden from
// the legend.  Works for 2D and 3D axes alike, so the window (ImGui) and the
// GPU / PNG export legends list the same entries.  Hidden series stay listed
// (dimmed) so they can be toggled back on.  A twinx() twin's entries follow
// its host's.  A plot with only strips of states names them on its y axis.
inline std::vector<Series*> legend_entries(const AxesBase& axes)
{
    std::vector<Series*> out;
    if (const auto* a2 = dynamic_cast<const Axes*>(&axes); a2 && only_state_strips(*a2))
        return out;
    auto add = [&out](const AxesBase& a)
    {
        for (const auto& s : a.series())
        {
            if (s && !s->label().empty() && s->show_in_legend())
                out.push_back(s.get());
        }
    };
    add(axes);
    // A twinx() twin's series join its host's legend.
    if (const auto* a2 = dynamic_cast<const Axes*>(&axes); a2 && a2->twin())
        add(*a2->twin());
    return out;
}

// Marks a legend entry plotted on the right Y axis (twinx() twin), as
// "temp_c (R)".
inline constexpr const char* RIGHT_AXIS_SUFFIX = " (R)";

// True when @p s is plotted on @p axes' twinx() twin (the right Y axis).
inline bool on_right_axis(const AxesBase& axes, const Series* s)
{
    const auto* a2 = dynamic_cast<const Axes*>(&axes);
    if (!a2 || !a2->twin() || !s)
        return false;
    for (const auto& sp : a2->twin()->series())
        if (sp.get() == s)
            return true;
    return false;
}

// Text of @p s's entry in @p axes' legend: its label, how far it is moved in
// time, and a mark when it is on the right Y axis.  The window, PNG and SVG / PDF
// legends all use it.
inline std::string entry_label(const AxesBase& axes, const Series& s)
{
    std::string text = s.label();
    if (const auto* plot = dynamic_cast<const Axes*>(&axes); plot && s.time_shift() != 0.0)
        text += ", " + time_shift_text(s.time_shift(), shift_unit(*plot));
    return on_right_axis(axes, &s) ? text + RIGHT_AXIS_SUFFIX : text;
}

// Two of the names start with the same LABEL_SHARED_START bytes
// ("/fmu/out/vehicle_status.x" and ".y"): a name too long for the legend is
// then cut in its middle, because the ends tell the series apart.
inline constexpr size_t LABEL_SHARED_START = 8;
inline bool             labels_start_alike(std::span<const std::string> labels)
{
    std::vector<std::string_view> starts;
    for (const std::string& label : labels)
        if (label.size() > LABEL_SHARED_START)
            starts.push_back(std::string_view(label).substr(0, LABEL_SHARED_START));
    std::sort(starts.begin(), starts.end());
    return std::adjacent_find(starts.begin(), starts.end()) != starts.end();
}

// Series coloured by a colormap show its middle in the legend, not their own
// colour, which is never drawn.  Nothing for the other series.
inline std::optional<Color> swatch_colormap_color(const Series& s)
{
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s);
        scatter && scatter->has_colormap())
        return scatter->cmap().sample(0.5f);
    if (const auto* surf = dynamic_cast<const SurfaceSeries*>(&s);
        surf && surf->colormap_type() != ColormapType::None)
        return surf->cmap().sample(0.5f);
    if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s); s3 && s3->has_colormap())
        return s3->cmap().sample(0.5f);
    return std::nullopt;
}

// Swatch colour of a series before it is adapted to the theme.
inline Color swatch_color(const Series& s)
{
    return swatch_colormap_color(s).value_or(s.color());
}

// Width of one legend column of grid `g` (compute_grid may have narrowed it
// below the requested col_w).  Labels must be fitted to this width minus the
// swatch / icon space so they stay inside the box.
inline float column_width(const GridLayout& g, float pad_x, float col_gap)
{
    if (g.cols <= 0)
        return 0.0f;
    const float inner = g.width - 2.0f * pad_x - static_cast<float>(g.cols - 1) * col_gap;
    return std::max(0.0f, inner / static_cast<float>(g.cols));
}

// Widest legend label of @p entries at @p font_px (Inter metrics, so window,
// PNG and SVG share one layout decision).
inline float max_label_width(std::span<Series* const> entries,
                             float                    font_px,
                             const AxesBase*          axes = nullptr)
{
    float label_w = 0.0f;
    for (const Series* s : entries)
        if (s)
            label_w =
                std::max(label_w,
                         inter_text_width(axes ? entry_label(*axes, *s) : s->label(), font_px));
    return label_w;
}

// Label size the figure layout assumes for a legend: the explicit
// LegendConfig::font_size, else the Label tier.
inline float layout_font_px(const LegendConfig& cfg)
{
    return cfg.font_size > 0.0f ? cfg.font_size : OUTSIDE_AUTO_FONT_PX;
}

// Text scale of the legend of @p axes (the UI scale on screen, 1 for exports).
inline float text_scale(const AxesBase* axes)
{
    return axes ? axes->text_scale() : 1.0f;
}

// layout_font_px() as @p axes is laid out.
inline float layout_font_px(const LegendConfig& cfg, const AxesBase* axes)
{
    return layout_font_px(cfg) * text_scale(axes);
}

namespace detail
{
// Strip width for a one-column outside legend of labels up to @p label_w wide
// (uncapped): gap + box + clamp inset.  @p label_w is scaled by @p scale (the
// text scale) already.
inline float outside_strip_width(const LegendConfig& cfg, float label_w, float scale = 1.0f)
{
    const float box_w = (2.0f * (cfg.padding + 2.0f) + OUTSIDE_SWATCH_W) * scale + label_w + 2.0f;
    return OUTSIDE_GAP + box_w + CLAMP_INSET;
}

// Strip width @p want limited to its share of a cell @p cell_w wide (see
// OUTSIDE_LONG_MAX_FRACTION).
inline float capped_strip_width(float want, float cell_w)
{
    const float cap = cell_w * OUTSIDE_MAX_FRACTION;
    if (want <= cap)
        return want;
    const float long_cap =
        std::min(cell_w * OUTSIDE_LONG_MAX_FRACTION, cell_w - OUTSIDE_MIN_PLOT_W);
    return std::min(want, std::max(cap, long_cap));
}
}   // namespace detail

// Width the figure layout reserves on the right of a layout cell of width
// @p cell_w for an OutsideRight legend of @p axes: the gap plus a one-column
// legend box sized from the labels (Inter metrics, so window, PNG and SVG
// share one layout), capped at OUTSIDE_MAX_FRACTION of the cell (more for long
// labels, see capped_strip_width).  0 when the
// legend is hidden, not OutsideRight, or the axes has no legend entries.
inline float outside_reserved_width(const AxesBase& axes, const LegendConfig& cfg, float cell_w)
{
    if (!cfg.visible || cfg.position != LegendPosition::OutsideRight || !(cell_w > 0.0f))
        return 0.0f;
    const auto entries = legend_entries(axes);
    if (entries.empty())
        return 0.0f;
    const float label_w = max_label_width(entries, layout_font_px(cfg, &axes), &axes);
    return detail::capped_strip_width(detail::outside_strip_width(cfg, label_w, axes.text_scale()),
                                      cell_w);
}

// ── Automatic outside placement for LegendPosition::Best ────────────────────
// A Best legend whose compact (inside) layout would cover more than
// AUTO_OUTSIDE_COVERAGE of its plot area, or would cover data in every
// corner, moves to the OutsideRight strip when
// the cell has room for it: the plot keeps AUTO_OUTSIDE_MIN_PLOT_W pixels (at
// least AUTO_OUTSIDE_TIGHT_PLOT_W) and the strip can show a swatch and a label.
// Otherwise the compact (possibly "+N more")
// inside legend is kept. Explicitly placed legends are never moved.
inline constexpr float AUTO_OUTSIDE_COVERAGE   = 0.4f;
inline constexpr float AUTO_OUTSIDE_MIN_PLOT_W = 200.0f;
// ...and likewise when even its clearest inside corner scores at least this
// much data overlap (best_inside_overlap units: 4 px of line or a tenth of
// a hidden marker each).
inline constexpr size_t AUTO_OUTSIDE_CROWDED = 20;
// The strip of a legend Best moved outside takes at most this share of the
// cell, but always room for AUTO_OUTSIDE_KEEP_LABEL_W of label, so short
// names ("Dash-Dot-Dot") are never cut in small figures.  Longer labels are
// cut, the full name is the row's tooltip.  An explicit OutsideRight legend
// keeps the wider caps (OUTSIDE_MAX_FRACTION / OUTSIDE_LONG_MAX_FRACTION).
inline constexpr float AUTO_OUTSIDE_MAX_FRACTION = 0.25f;
inline constexpr float AUTO_OUTSIDE_KEEP_LABEL_W = 96.0f;
// Names up to this width are shown in full where the plot keeps
// AUTO_OUTSIDE_ROOMY_PLOT_W pixels beside them.
inline constexpr float AUTO_OUTSIDE_FULL_LABEL_W = 150.0f;
inline constexpr float AUTO_OUTSIDE_ROOMY_PLOT_W = 320.0f;
// In a cell too narrow for both, the names are cut down to this width first,
// then the plot gets down to AUTO_OUTSIDE_TIGHT_PLOT_W: a legend that jumped
// onto the curves would hide them.
inline constexpr float AUTO_OUTSIDE_TIGHT_LABEL_W = 48.0f;
inline constexpr float AUTO_OUTSIDE_TIGHT_PLOT_W  = 140.0f;

namespace detail
{
// Strip that Best reserves for labels up to @p label_w wide in a cell
// @p cell_w wide: all they need, but at most AUTO_OUTSIDE_MAX_FRACTION of the
// cell or a swatch plus AUTO_OUTSIDE_KEEP_LABEL_W (AUTO_OUTSIDE_FULL_LABEL_W
// in a roomy cell) of label, and less in a narrow cell.
inline float auto_strip_width(const LegendConfig& cfg,
                              float               label_w,
                              float               cell_w,
                              float               scale = 1.0f)
{
    const auto strip_for = [&](float w)
    { return outside_strip_width(cfg, std::min(label_w, w * scale), scale); };
    const float keep = strip_for(AUTO_OUTSIDE_KEEP_LABEL_W);
    const float full =
        std::min(strip_for(AUTO_OUTSIDE_FULL_LABEL_W), cell_w - AUTO_OUTSIDE_ROOMY_PLOT_W);
    const float strip = std::min(outside_strip_width(cfg, label_w, scale),
                                 std::max({cell_w * AUTO_OUTSIDE_MAX_FRACTION, keep, full}));
    if (cell_w - strip >= AUTO_OUTSIDE_MIN_PLOT_W)
        return strip;
    return std::min(
        strip,
        std::max(cell_w - AUTO_OUTSIDE_MIN_PLOT_W, strip_for(AUTO_OUTSIDE_TIGHT_LABEL_W)));
}
}   // namespace detail

// Fraction of @p plot an inside legend of @p entries would cover, using the
// static (non-scrolling) grid every legend path sizes itself with and the
// layout font (layout_font_px).  1 when not even one row fits (the legend
// would be omitted), 0 for no entries / an empty plot.  Deliberately measured
// before the INSIDE_MAX_COVERAGE cap (compute_legend_grid): it is how much
// the full legend would need, which decides whether Best moves it outside.
// Size of the static inside legend grid for @p entries in @p plot (see
// inside_coverage).  False when not even one row fits.
inline bool inside_box_size(std::span<Series* const> entries,
                            const LegendConfig&      cfg,
                            const Rect&              plot,
                            float&                   w,
                            float&                   h,
                            const AxesBase*          axes = nullptr)
{
    const int n = static_cast<int>(entries.size());
    if (n <= 0 || !(plot.w > 0.0f) || !(plot.h > 0.0f))
        return false;
    const float scale   = text_scale(axes);
    const float font_px = layout_font_px(cfg, axes);
    const float pad_x   = (cfg.padding + 2.0f) * scale;
    const float pad_y   = cfg.padding * scale;
    const auto  g =
        compute_static_grid(n,
                            OUTSIDE_SWATCH_W * scale + max_label_width(entries, font_px, axes),
                            font_px + 6.0f * scale,
                            font_px + 2.0f,
                            inter_text_width(overflow_text(n), font_px),
                            pad_x,
                            pad_y,
                            COL_GAP,
                            max_box_w(plot, LegendPosition::TopRight),
                            max_box_h(plot, LegendPosition::TopRight));
    if (g.rows <= 0 || !fits(plot, g.width, g.height))
        return false;
    w = g.width;
    h = g.height;
    return true;
}

inline float inside_coverage(std::span<Series* const> entries,
                             const LegendConfig&      cfg,
                             const Rect&              plot,
                             const AxesBase*          axes = nullptr)
{
    if (entries.empty() || !(plot.w > 0.0f) || !(plot.h > 0.0f))
        return 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    if (!inside_box_size(entries, cfg, plot, w, h, axes))
        return 1.0f;
    return std::min(1.0f, (w * h) / (plot.w * plot.h));
}

// Overlap score of the clearest inside corner for a Best legend of 2D @p axes
// in @p plot; 0 for 3D axes or when nothing is plotted.  Unlike corner
// choice it scores the legend box itself (no clearance: grazing is fine) and
// counts each hidden scatter marker as CROWDED_MARKER_WEIGHT, since a marker
// under the legend is a data point lost while a line stays readable.
inline size_t best_inside_overlap(const AxesBase& axes, const LegendConfig& cfg, const Rect& plot)
{
    const auto* a2 = dynamic_cast<const Axes*>(&axes);
    if (!a2)
        return 0;
    const auto entries = legend_entries(axes);
    float      w       = 0.0f;
    float      h       = 0.0f;
    if (!inside_box_size(entries, cfg, plot, w, h, &axes))
        return 0;
    const auto scores = corner_scores(*a2, plot, w, h, MARGIN, ScoreUse::FitsInside);
    return *std::min_element(scores.begin(), scores.end());
}

// Whether a Best legend that is inside stays there whatever the view covers:
// the axes were laid out before and show a chosen view (pan, zoom).  Moving
// the legend out would shrink the plot under the pointer.  Automatic limits
// and a live window decide anew, so a fit looks at the data again.
inline bool keeps_side(const AxesBase& axes)
{
    const auto* a2 = dynamic_cast<const Axes*>(&axes);
    return a2 && a2->viewport().w > 0.0f && (a2->explicit_xlim() || a2->explicit_ylim())
           && !a2->is_presented_buffer_following();
}

// True when a Best legend of @p axes in layout cell @p cell should be placed
// outside (see AUTO_OUTSIDE_COVERAGE).  Pure function of the cell, the
// entries and the config (plus, for the data test, the previous layout), so
// it does not oscillate between frames.  @p column_strip: width another
// subplot's strip already takes from this cell (stacked plots line up), so
// the data test scores the plot as it will be drawn.  @p keep_inside skips
// the data test: see keeps_side().
inline bool auto_outside(const AxesBase&     axes,
                         const LegendConfig& cfg,
                         const Rect&         cell,
                         float               column_strip = 0.0f,
                         bool                keep_inside  = false)
{
    if (!cfg.visible || cfg.position != LegendPosition::Best || !(cell.w > 0.0f)
        || !(cell.h > 0.0f))
        return false;
    const auto entries = legend_entries(axes);
    if (entries.empty())
        return false;
    // Outside when the legend is large, or when every inside corner would
    // cover data.  The data test is sticky (an axes already given an outside
    // strip keeps it) so panning and zooming do not make the plot jump.
    Rect plot = cell;
    plot.w -= std::min(std::max(0.0f, column_strip), 0.5f * cell.w);
    const bool large = inside_coverage(entries, cfg, cell, &axes) > AUTO_OUTSIDE_COVERAGE;
    const bool crowded =
        !large
        && (axes.outside_legend_area().w > 0.0f
            || (!keep_inside && best_inside_overlap(axes, cfg, plot) >= AUTO_OUTSIDE_CROWDED));
    if (!large && !crowded)
        return false;
    const float scale   = axes.text_scale();
    const float label_w = max_label_width(entries, layout_font_px(cfg, &axes), &axes);
    const float strip   = detail::auto_strip_width(cfg, label_w, cell.w, scale);
    const float row_h   = layout_font_px(cfg, &axes) + 2.0f + 2.0f * cfg.padding * scale;
    return cell.w - strip >= AUTO_OUTSIDE_TIGHT_PLOT_W && cell.h >= row_h;
}

// Width the figure layout reserves right of layout cell @p cell for the
// legend of @p axes: outside_reserved_width() for OutsideRight, the same
// strip for a Best legend that auto_outside() moves out, else 0.
// @p column_strip: see auto_outside().
inline float reserved_width(const AxesBase&     axes,
                            const LegendConfig& cfg,
                            const Rect&         cell,
                            float               column_strip = 0.0f,
                            bool                keep_inside  = false)
{
    if (cfg.position == LegendPosition::OutsideRight)
        return outside_reserved_width(axes, cfg, cell.w);
    if (!auto_outside(axes, cfg, cell, column_strip, keep_inside))
        return 0.0f;
    LegendConfig outside = cfg;
    outside.position     = LegendPosition::OutsideRight;
    const float label_w  = max_label_width(legend_entries(axes), layout_font_px(cfg, &axes), &axes);
    return std::min(outside_reserved_width(axes, outside, cell.w),
                    detail::auto_strip_width(cfg, label_w, cell.w, axes.text_scale()));
}

// In a plot too narrow for a strip beside it, an automatic legend that covers
// more than this share of the plot, or has no room for its names, is shown in
// the window only while the pointer is over the plot.  Images keep it.
inline constexpr float SMALL_PLOT_W           = AUTO_OUTSIDE_MIN_PLOT_W + AUTO_OUTSIDE_KEEP_LABEL_W;
inline constexpr float SMALL_PLOT_MAX_COVER   = 0.25f;
inline constexpr float SMALL_PLOT_MIN_LABEL_W = 32.0f;
inline bool            on_hover_only(const Rect& plot,
                                     float       box_w,
                                     float       box_h,
                                     float       label_w,
                                     float       widest_label_w)
{
    return plot.w < SMALL_PLOT_W
           && (box_w * box_h > SMALL_PLOT_MAX_COVER * plot.w * plot.h
               || label_w < std::min(SMALL_PLOT_MIN_LABEL_W, widest_label_w));
}

// Position the legend drawers (window, GPU/PNG, SVG) use: OutsideRight for a
// Best legend the figure layout reserved a strip for (see reserved_width),
// else the configured position.
inline LegendPosition effective_position(const AxesBase& axes, const LegendConfig& cfg)
{
    if (cfg.position == LegendPosition::Best && axes.outside_legend_area().w > 0.0f)
        return LegendPosition::OutsideRight;
    return cfg.position;
}

// Final legend rectangle: the corner placement shifted by an optional user
// drag offset, then clamped to stay inside the viewport.  The size is clamped
// too, so the result never extends past the viewport (check fits() first to
// know whether the content was shrunk).
inline Rect place(const Rect&    vp,
                  LegendPosition corner,
                  float          w,
                  float          h,
                  float          dx = 0.0f,
                  float          dy = 0.0f)
{
    if (corner == LegendPosition::OutsideRight)
    {
        // vp is the outside strip (legend_area): fill it from its top-left.
        w      = std::min(w, std::max(0.0f, vp.w));
        h      = std::min(h, std::max(0.0f, vp.h));
        Rect r = detail::corner_rect(corner, vp, w, h, 0.0f);
        r.x    = std::max(vp.x, std::min(r.x + dx, vp.x + vp.w - w));
        r.y    = std::max(vp.y, std::min(r.y + dy, vp.y + vp.h - h));
        return r;
    }
    w      = std::min(w, std::max(0.0f, vp.w - 2.0f * CLAMP_INSET));
    h      = std::min(h, std::max(0.0f, vp.h - 2.0f * CLAMP_INSET));
    Rect r = detail::corner_rect(corner, vp, w, h, MARGIN);
    r.x += dx;
    r.y += dy;
    r.x = std::max(vp.x + CLAMP_INSET, std::min(r.x, vp.x + vp.w - w - CLAMP_INSET));
    r.y = std::max(vp.y + CLAMP_INSET, std::min(r.y, vp.y + vp.h - h - CLAMP_INSET));
    return r;
}

// ── Label ink on a custom legend background ─────────────────────────────────
// WCAG 2.1 relative luminance / contrast of opaque sRGB colours (alpha ignored).
inline float wcag_luminance(const Color& c)
{
    auto lin = [](float v)
    { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
}
inline float wcag_contrast(const Color& a, const Color& b)
{
    const float la = wcag_luminance(a), lb = wcag_luminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}
// Source-over of `fg` onto opaque `bg` (encoded sRGB, like ImGui); result opaque.
inline Color composite_over(const Color& fg, const Color& bg)
{
    const float t = std::clamp(fg.a, 0.0f, 1.0f);
    return Color{fg.r * t + bg.r * (1.0f - t),
                 fg.g * t + bg.g * (1.0f - t),
                 fg.b * t + bg.b * (1.0f - t),
                 1.0f};
}

inline constexpr float LABEL_MIN_CONTRAST = 4.5f;
inline constexpr Color LABEL_INK_DARK{0.075f, 0.085f, 0.105f, 1.0f};
inline constexpr Color LABEL_INK_LIGHT{0.960f, 0.968f, 0.980f, 1.0f};

// Label ink for a legend box filled with `box_bg` (possibly translucent) drawn
// over the opaque `canvas`: `ink` when it reaches 4.5:1 against that effective
// background, otherwise near-black or near-white, whichever contrasts more.
// `ink`'s alpha is kept so hidden-series dimming still applies.
inline Color label_ink(const Color& ink, const Color& box_bg, const Color& canvas)
{
    const Color eff = composite_over(box_bg, Color{canvas.r, canvas.g, canvas.b, 1.0f});
    if (wcag_contrast(composite_over(ink, eff), eff) >= LABEL_MIN_CONTRAST)
        return ink;
    const Color pick = wcag_contrast(LABEL_INK_DARK, eff) >= wcag_contrast(LABEL_INK_LIGHT, eff)
                           ? LABEL_INK_DARK
                           : LABEL_INK_LIGHT;
    return Color{pick.r, pick.g, pick.b, ink.a};
}

}   // namespace spectra::legend_layout
