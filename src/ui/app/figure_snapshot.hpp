// figure_snapshot.hpp — Serialize a Figure into an IPC SnapshotFigureState.
//
// Used by the multiproc runtime (app_multiproc.cpp) to push figures to the
// backend, and by the window agent (spectra-window) to rebuild the statistical
// series from the snapshot; header-only so unit tests can exercise it directly.
//
// Snapshot order: one SnapshotAxisState per figure grid slot (2D or 3D), and
// one SnapshotSeriesState per supported series, slot by slot, with axes_index
// naming the slot.  The figure-wide series index used by STATE_DIFF ops is the
// position in that list (see for_each_snapshot_series()).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <utility>
#include <vector>

#include "core/contour.hpp"
#include "ipc/annotation_state.hpp"
#include "ipc/axes_format_state.hpp"
#include "ipc/colormap_state.hpp"
#include "ipc/message.hpp"

namespace spectra
{

// ─── Axes slots ─────────────────────────────────────────────────────────────

// Number of grid slots a figure occupies: 2D axes live in axes(), 3D axes in
// all_axes(), both indexed by grid slot (subplot index - 1).
inline size_t snapshot_axes_slot_count(const Figure& fig)
{
    return std::max(fig.axes().size(), fig.all_axes().size());
}

// The axes in grid slot `slot`, or nullptr for an empty slot.
inline const AxesBase* snapshot_axes_at(const Figure& fig, size_t slot)
{
    if (slot < fig.axes().size() && fig.axes()[slot])
        return fig.axes()[slot].get();
    if (slot < fig.all_axes().size() && fig.all_axes()[slot])
        return fig.all_axes()[slot].get();
    return nullptr;
}

// ─── Statistical series payloads ────────────────────────────────────────────
//
// Box, violin, histogram, bar, band and stem series travel as their *source* data so the
// window rebuilds the very same series object (fills, gradients, outliers and
// legend swatches included).  `data` holds a fixed header of style parameters
// followed by a count and the per-item payload, all as floats:
//
//   "bar"       [bar_width, baseline, orientation(0 vertical/1 horizontal), gradient,
//                n, positions[n], heights[n]]
//   "histogram" [bins, cumulative, density, gradient, n, values[n]]
//   "box"       [box_width, show_outliers, notched, gradient, n_boxes,
//                per box: x, median, q1, q3, whisker_low, whisker_high, count,
//                         n_outliers, outliers[n_outliers]]
//   "violin"    [violin_width, resolution, show_box, gradient, n_violins,
//                per violin: x, n, values[n]]
//   "band"      [fill_opacity, edge_width, show_edges, 0, n, x[n], lower[n], upper[n]]
//   "stem"      [baseline, stem_width, show_heads, 0, n, x[n], y[n]]
//   "image"     [interpolation(0 nearest/1 bilinear), origin(0 upper/1 lower), node_aligned,
//                show_values, value_decimals, has_extent, x0, x1, y0, y1,
//                n_xcat, n_ycat, n_levels, levels[n_levels] (one value = a level count:
//                about that many nice bands covering the data range, as contourf),
//                cols, rows, channels(1 scalar/4 RGBA), values[cols*rows*channels]]
//                categories = x category names then y category names
//   "contour"   [width, level_count, has_extent, has_coords, x0, x1, y0, y1,
//                n_levels, levels[n_levels], cols, rows,
//                (has_coords: x[cols], y[rows]), z[cols*rows]]
//                n_levels > 0 gives explicit levels, else about level_count nice ones
//
// Image and contour colormaps travel in the colormap fields (colormap_state.hpp).
//
// Bar, histogram, box and violin payloads may end with an optional fill-style
// trailer (StatFillStyle); a payload without it keeps the default style, and
// readers that predate it ignore it:
//
//   [STAT_STYLE_TAG, fill_alpha, edge_width, has_edge_color, r, g, b, a]

namespace snapshot_detail
{

// Upper bound on any count read back from a payload (an IPC peer is untrusted).
constexpr float MAX_PAYLOAD_COUNT = 16'777'216.0f;   // 2^24, exact in float

inline float flag(bool b)
{
    return b ? 1.0f : 0.0f;
}

// Marks the fill-style trailer ('S' 'T'); exact in float.
constexpr float  STAT_STYLE_TAG    = 21332.0f;
constexpr size_t STAT_STYLE_FLOATS = 8;

inline void append_fill_style(std::vector<float>& out, const StatFillStyle& st)
{
    const Color c = st.edge_color.value_or(Color{0.0f, 0.0f, 0.0f, 1.0f});
    out.insert(out.end(),
               {STAT_STYLE_TAG,
                st.fill_alpha,
                st.edge_width,
                flag(st.edge_color.has_value()),
                c.r,
                c.g,
                c.b,
                c.a});
}

// Bounds-checked reader over a float payload.
class PayloadReader
{
   public:
    explicit PayloadReader(std::span<const float> d) : d_(d) {}

    bool read(float& out)
    {
        if (pos_ >= d_.size())
            return false;
        out = d_[pos_++];
        return true;
    }
    // A non-negative integral count whose items (`item_floats` floats each)
    // fit in the remaining payload.
    bool read_count(size_t& out, size_t item_floats)
    {
        float f = 0.0f;
        if (!read(f) || !std::isfinite(f) || f < 0.0f || f > MAX_PAYLOAD_COUNT
            || f != std::floor(f))
            return false;
        out = static_cast<size_t>(f);
        return out * item_floats <= remaining();
    }
    bool read_span(size_t n, std::span<const float>& out)
    {
        if (n > remaining())
            return false;
        out = d_.subspan(pos_, n);
        pos_ += n;
        return true;
    }
    size_t remaining() const { return d_.size() - pos_; }

   private:
    std::span<const float> d_;
    size_t                 pos_ = 0;
};

// Read the optional fill-style trailer; `st` keeps the defaults when there is
// none.  A malformed trailer is ignored the same way.
inline void read_fill_style(PayloadReader& rd, StatFillStyle& st)
{
    float v[STAT_STYLE_FLOATS]{};
    if (rd.remaining() < STAT_STYLE_FLOATS)
        return;
    for (float& f : v)
        rd.read(f);
    if (v[0] != STAT_STYLE_TAG)
        return;
    for (float f : v)
    {
        if (!std::isfinite(f))
            return;
    }
    st.fill_alpha = StatFillStyle::sanitize_alpha(v[1]);
    st.edge_width = StatFillStyle::sanitize_width(v[2]);
    if (v[3] != 0.0f)
        st.edge_color = Color{std::clamp(v[4], 0.0f, 1.0f),
                              std::clamp(v[5], 0.0f, 1.0f),
                              std::clamp(v[6], 0.0f, 1.0f),
                              std::clamp(v[7], 0.0f, 1.0f)};
}

// Read `n` floats that must all be finite.
inline bool read_finite(PayloadReader& rd, float* out, size_t n)
{
    for (size_t i = 0; i < n; ++i)
    {
        if (!rd.read(out[i]) || !std::isfinite(out[i]))
            return false;
    }
    return true;
}

// "image" payload (see the layout above); p holds its first four floats.
inline Series* add_image_from_payload(Axes&                           ax,
                                      const ipc::SnapshotSeriesState& ss,
                                      const float                     p[4],
                                      PayloadReader&                  rd)
{
    float h[8]{};   // decimals, has_extent, x0, x1, y0, y1, n_xcat, n_ycat
    if (!read_finite(rd, h, 8))
        return nullptr;
    size_t                 n_levels = 0;
    std::span<const float> levels;
    if (!rd.read_count(n_levels, 1) || !rd.read_span(n_levels, levels))
        return nullptr;
    size_t cols = 0, rows = 0;
    float  channels_f = 0.0f;
    if (!rd.read_count(cols, 0) || !rd.read_count(rows, 0) || cols == 0 || rows == 0
        || !rd.read(channels_f) || (channels_f != 1.0f && channels_f != 3.0f && channels_f != 4.0f))
        return nullptr;
    const auto             channels = static_cast<size_t>(channels_f);
    std::span<const float> values;
    if (cols * rows * channels > rd.remaining() || !rd.read_span(cols * rows * channels, values))
        return nullptr;

    // Placement first: the default extent depends on node_aligned.
    auto& s = ax.imshow({}, 0, 0);
    s.interpolation(p[0] != 0.0f ? ImageInterpolation::Bilinear : ImageInterpolation::Nearest);
    s.origin(p[1] != 0.0f ? ImageOrigin::Lower : ImageOrigin::Upper);
    s.node_aligned(p[2] != 0.0f);
    if (channels == 1)
        s.set_data(values, cols, rows);
    else
        s.set_rgba(values, cols, rows, static_cast<int>(channels));
    if (h[1] != 0.0f)
        s.extent(h[2], h[3], h[4], h[5]);
    if (n_levels == 1 && channels == 1 && std::isfinite(levels[0]))
    {
        float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
        for (float v : values)
        {
            if (std::isfinite(v))
            {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
        if (lo <= hi)
            s.levels(contour::auto_levels(lo,
                                          hi,
                                          static_cast<int>(std::clamp(levels[0], 1.0f, 256.0f)),
                                          true));
    }
    else if (n_levels >= 2)
    {
        std::vector<float> lv(levels.begin(), levels.end());
        if (std::all_of(lv.begin(), lv.end(), [](float v) { return std::isfinite(v); })
            && std::is_sorted(lv.begin(), lv.end()))
            s.levels(std::move(lv));
    }
    s.show_values(p[3] != 0.0f, static_cast<int>(std::clamp(h[0], 0.0f, 10.0f)));
    const bool cats_ok =
        h[6] >= 0.0f && h[7] >= 0.0f
        && static_cast<size_t>(h[6]) + static_cast<size_t>(h[7]) == ss.categories.size();
    if (cats_ok && !ss.categories.empty())
    {
        const auto nx = static_cast<std::ptrdiff_t>(h[6]);
        if (nx > 0)
            s.x_categories({ss.categories.begin(), ss.categories.begin() + nx});
        if (static_cast<size_t>(nx) < ss.categories.size())
            s.y_categories({ss.categories.begin() + nx, ss.categories.end()});
    }
    return &s;
}

// "contour" payload (see the layout above); p holds its first four floats.
inline Series* add_contour_from_payload(Axes& ax, const float p[4], PayloadReader& rd)
{
    float e[4]{};   // x0, x1, y0, y1
    if (!read_finite(rd, e, 4))
        return nullptr;
    size_t                 n_levels = 0;
    std::span<const float> levels;
    if (!rd.read_count(n_levels, 1) || !rd.read_span(n_levels, levels))
        return nullptr;
    const bool has_coords = p[3] != 0.0f;
    size_t     cols = 0, rows = 0;
    if (!rd.read_count(cols, 0) || !rd.read_count(rows, 0) || cols < 2 || rows < 2)
        return nullptr;
    std::span<const float> xs, ys, z;
    if (has_coords && (!rd.read_span(cols, xs) || !rd.read_span(rows, ys)))
        return nullptr;
    if (cols * rows > rd.remaining() || !rd.read_span(cols * rows, z))
        return nullptr;

    const int count = static_cast<int>(std::clamp(p[1], 1.0f, 256.0f));
    auto&     s     = ax.contour(z, cols, rows, count);
    s.width(std::clamp(p[0], 0.1f, 50.0f));
    if (has_coords)
        s.set_coordinates(xs, ys);
    else if (p[2] != 0.0f)
        s.extent(e[0], e[1], e[2], e[3]);
    if (n_levels > 0
        && std::all_of(levels.begin(), levels.end(), [](float v) { return std::isfinite(v); }))
        s.levels(std::vector<float>(levels.begin(), levels.end()));
    return &s;
}

}   // namespace snapshot_detail

// Series type name used on the wire, or "" for a series the snapshot does not
// carry.
inline const char* snapshot_series_type(const Series& s)
{
    // A chunked line is sent as a plain line with all its samples.
    if (dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ChunkedLineSeries*>(&s))
        return "line";
    if (dynamic_cast<const ScatterSeries*>(&s))
        return "scatter";
    if (dynamic_cast<const BoxPlotSeries*>(&s))
        return "box";
    if (dynamic_cast<const ViolinSeries*>(&s))
        return "violin";
    if (dynamic_cast<const HistogramSeries*>(&s))
        return "histogram";
    if (dynamic_cast<const BarSeries*>(&s))
        return "bar";
    if (dynamic_cast<const BandSeries*>(&s))
        return "band";
    if (dynamic_cast<const StemSeries*>(&s))
        return "stem";
    if (dynamic_cast<const LineSeries3D*>(&s))
        return "line3d";
    if (dynamic_cast<const ScatterSeries3D*>(&s))
        return "scatter3d";
    if (dynamic_cast<const SurfaceSeries*>(&s))
        return "surface";
    if (dynamic_cast<const ImageSeries*>(&s))
        return "image";
    if (dynamic_cast<const ContourSeries*>(&s))
        return "contour";
    return "";
}

// What a series the snapshot does not carry is called in the warning
// figure_to_snapshot() logs.  The float payload cannot hold mesh indices,
// shape text or plugin bytes exactly.
inline const char* snapshot_unsent_series_kind(const Series& s)
{
    if (dynamic_cast<const MeshSeries*>(&s))
        return "mesh";
    if (dynamic_cast<const ShapeSeries*>(&s))
        return "shapes";
    if (dynamic_cast<const ShapeSeries3D*>(&s))
        return "3D shapes";
    if (dynamic_cast<const CustomSeries*>(&s))
        return "plugin series";
    return "unknown series type";
}

inline bool is_stats_series_type(const std::string& t)
{
    return t == "box" || t == "violin" || t == "histogram" || t == "bar" || t == "band"
           || t == "stem" || t == "image" || t == "contour";
}

// Fill ss.data / ss.point_count for `s`.  Returns false for an unsupported type.
inline bool encode_snapshot_series_data(const Series& s, ipc::SnapshotSeriesState& ss)
{
    using snapshot_detail::append_fill_style;
    using snapshot_detail::flag;
    ss.data.clear();
    ss.point_count = 0;

    auto interleave2 = [&](std::span<const float> xd, std::span<const float> yd)
    {
        const size_t n = std::min(xd.size(), yd.size());
        ss.data.reserve(n * 2);
        for (size_t i = 0; i < n; ++i)
        {
            ss.data.push_back(xd[i]);
            ss.data.push_back(yd[i]);
        }
        ss.point_count = static_cast<uint32_t>(n);
    };
    auto interleave3 =
        [&](std::span<const float> xd, std::span<const float> yd, std::span<const float> zd)
    {
        const size_t n = std::min({xd.size(), yd.size(), zd.size()});
        ss.data.reserve(n * 3);
        for (size_t i = 0; i < n; ++i)
        {
            ss.data.push_back(xd[i]);
            ss.data.push_back(yd[i]);
            ss.data.push_back(zd[i]);
        }
        ss.point_count = static_cast<uint32_t>(n);
    };

    if (auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        interleave2(line->x_data(), line->y_data());
        return true;
    }
    if (auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        const size_t n = chunked->point_count();
        interleave2(chunked->x_range(0, n), chunked->y_range(0, n));
        return true;
    }
    if (auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
    {
        interleave2(scatter->x_data(), scatter->y_data());
        return true;
    }
    if (auto* box = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        const auto&  pos   = box->positions();
        const auto&  stats = box->stats();
        const size_t n     = std::min(pos.size(), stats.size());
        ss.data            = {box->box_width(),
                              flag(box->show_outliers()),
                              flag(box->notched()),
                              flag(box->gradient()),
                              static_cast<float>(n)};
        for (size_t i = 0; i < n; ++i)
        {
            const auto& st = stats[i];
            ss.data.insert(ss.data.end(),
                           {pos[i],
                            st.median,
                            st.q1,
                            st.q3,
                            st.whisker_low,
                            st.whisker_high,
                            static_cast<float>(st.count),
                            static_cast<float>(st.outliers.size())});
            ss.data.insert(ss.data.end(), st.outliers.begin(), st.outliers.end());
        }
        ss.point_count = static_cast<uint32_t>(n);
        append_fill_style(ss.data, box->fill_style());
        return true;
    }
    if (auto* violin = dynamic_cast<const ViolinSeries*>(&s))
    {
        const auto& vs = violin->violins();
        ss.data        = {violin->violin_width(),
                          static_cast<float>(violin->resolution()),
                          flag(violin->show_box()),
                          flag(violin->gradient()),
                          static_cast<float>(vs.size())};
        for (const auto& v : vs)
        {
            ss.data.push_back(v.x_position);
            ss.data.push_back(static_cast<float>(v.values.size()));
            ss.data.insert(ss.data.end(), v.values.begin(), v.values.end());
        }
        ss.point_count = static_cast<uint32_t>(vs.size());
        append_fill_style(ss.data, violin->fill_style());
        return true;
    }
    if (auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        const auto& raw = hist->raw_values();
        ss.data         = {static_cast<float>(hist->bins()),
                           flag(hist->cumulative()),
                           flag(hist->density()),
                           flag(hist->gradient()),
                           static_cast<float>(raw.size())};
        ss.data.insert(ss.data.end(), raw.begin(), raw.end());
        ss.point_count = static_cast<uint32_t>(raw.size());
        append_fill_style(ss.data, hist->fill_style());
        return true;
    }
    if (auto* bar = dynamic_cast<const BarSeries*>(&s))
    {
        const auto&  pos = bar->bar_positions();
        const auto&  h   = bar->bar_heights();
        const size_t n   = std::min(pos.size(), h.size());
        const auto   nd  = static_cast<std::ptrdiff_t>(n);
        ss.data          = {bar->bar_width(),
                            bar->baseline(),
                            flag(bar->orientation() == BarOrientation::Horizontal),
                            flag(bar->gradient()),
                            static_cast<float>(n)};
        ss.data.insert(ss.data.end(), pos.begin(), pos.begin() + nd);
        ss.data.insert(ss.data.end(), h.begin(), h.begin() + nd);
        ss.point_count = static_cast<uint32_t>(n);
        append_fill_style(ss.data, bar->fill_style());
        return true;
    }
    if (auto* band = dynamic_cast<const BandSeries*>(&s))
    {
        const auto   x  = band->x_values();
        const auto   lo = band->lower_values();
        const auto   hi = band->upper_values();
        const size_t n  = std::min({x.size(), lo.size(), hi.size()});
        const auto   nd = static_cast<std::ptrdiff_t>(n);
        ss.data         = {band->fill_opacity(),
                           band->edge_width(),
                           flag(band->show_edges()),
                           0.0f,
                           static_cast<float>(n)};
        ss.data.insert(ss.data.end(), x.begin(), x.begin() + nd);
        ss.data.insert(ss.data.end(), lo.begin(), lo.begin() + nd);
        ss.data.insert(ss.data.end(), hi.begin(), hi.begin() + nd);
        ss.point_count = static_cast<uint32_t>(n);
        return true;
    }
    if (auto* stem = dynamic_cast<const StemSeries*>(&s))
    {
        const auto&  x  = stem->stem_x();
        const auto&  y  = stem->stem_y();
        const size_t n  = std::min(x.size(), y.size());
        const auto   nd = static_cast<std::ptrdiff_t>(n);
        ss.data         = {stem->baseline(),
                           stem->stem_width(),
                           flag(stem->show_heads()),
                           0.0f,
                           static_cast<float>(n)};
        ss.data.insert(ss.data.end(), x.begin(), x.begin() + nd);
        ss.data.insert(ss.data.end(), y.begin(), y.begin() + nd);
        ss.point_count = static_cast<uint32_t>(n);
        return true;
    }
    if (auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
    {
        interleave3(l3->x_data(), l3->y_data(), l3->z_data());
        return true;
    }
    if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        interleave3(s3->x_data(), s3->y_data(), s3->z_data());
        return true;
    }
    if (auto* img = dynamic_cast<const ImageSeries*>(&s))
    {
        const auto& lv = img->levels();
        ss.data        = {img->interpolation() == ImageInterpolation::Bilinear ? 1.0f : 0.0f,
                   img->origin() == ImageOrigin::Lower ? 1.0f : 0.0f,
                   flag(img->node_aligned()),
                   flag(img->show_values()),
                   static_cast<float>(img->value_decimals()),
                   1.0f,
                   static_cast<float>(img->x0()),
                   static_cast<float>(img->x1()),
                   static_cast<float>(img->y0()),
                   static_cast<float>(img->y1()),
                   static_cast<float>(img->x_categories().size()),
                   static_cast<float>(img->y_categories().size()),
                   static_cast<float>(lv.size())};
        ss.data.insert(ss.data.end(), lv.begin(), lv.end());
        const auto values = img->data();
        ss.data.insert(ss.data.end(),
                       {static_cast<float>(img->cols()),
                        static_cast<float>(img->rows()),
                        static_cast<float>(img->channels())});
        ss.data.insert(ss.data.end(), values.begin(), values.end());
        ss.point_count = static_cast<uint32_t>(img->cols() * img->rows());
        return true;
    }
    if (auto* con = dynamic_cast<const ContourSeries*>(&s))
    {
        // The levels actually contoured and the node coordinates, so the
        // window draws the same lines whatever produced them.
        const auto& lv     = con->level_values();
        const auto  xs     = con->x_coords();
        const auto  ys     = con->y_coords();
        const auto  z      = con->z_data();
        const bool  coords = xs.size() == con->cols() && ys.size() == con->rows()
                            && z.size() == xs.size() * ys.size();
        ss.data = {con->width(),
                   static_cast<float>(lv.size()),
                   0.0f,
                   flag(coords),
                   0.0f,
                   0.0f,
                   0.0f,
                   0.0f,
                   static_cast<float>(lv.size())};
        ss.data.insert(ss.data.end(), lv.begin(), lv.end());
        if (!coords)
        {
            ss.data.insert(ss.data.end(), {0.0f, 0.0f});
            return true;
        }
        ss.data.insert(ss.data.end(),
                       {static_cast<float>(con->cols()), static_cast<float>(con->rows())});
        ss.data.insert(ss.data.end(), xs.begin(), xs.end());
        ss.data.insert(ss.data.end(), ys.begin(), ys.end());
        ss.data.insert(ss.data.end(), z.begin(), z.end());
        ss.point_count = static_cast<uint32_t>(z.size());
        return true;
    }
    if (auto* surf = dynamic_cast<const SurfaceSeries*>(&s))
    {
        // Raveled meshgrid: one (x, y, z) triple per grid node, row-major in y,
        // which is what the window unravels back into grid vectors.
        const auto   xg = surf->x_grid();
        const auto   yg = surf->y_grid();
        const auto   zv = surf->z_values();
        const size_t nx = xg.size();
        const size_t ny = yg.size();
        if (zv.size() < nx * ny)
            return true;   // inconsistent grid: send an empty surface
        ss.data.reserve(nx * ny * 3);
        for (size_t r = 0; r < ny; ++r)
        {
            for (size_t c = 0; c < nx; ++c)
            {
                ss.data.push_back(xg[c]);
                ss.data.push_back(yg[r]);
                ss.data.push_back(zv[r * nx + c]);
            }
        }
        ss.point_count = static_cast<uint32_t>(nx * ny);
        return true;
    }
    return false;
}

// Rebuild a statistical series on `ax` from a snapshot payload.  Returns the
// new series, or nullptr when the type is not a stats type or the payload is
// malformed (nothing is added then).
inline Series* add_stats_series_from_snapshot(Axes& ax, const ipc::SnapshotSeriesState& ss)
{
    if (!is_stats_series_type(ss.type))
        return nullptr;

    snapshot_detail::PayloadReader rd(ss.data);
    float                          p[4]{};
    for (float& v : p)
    {
        if (!rd.read(v) || !std::isfinite(v))
            return nullptr;
    }
    const bool b1 = p[1] != 0.0f;
    const bool b2 = p[2] != 0.0f;
    const bool b3 = p[3] != 0.0f;

    if (ss.type == "bar")
    {
        size_t                 n = 0;
        std::span<const float> pos;
        std::span<const float> h;
        if (!rd.read_count(n, 2) || !rd.read_span(n, pos) || !rd.read_span(n, h))
            return nullptr;
        auto& s = ax.bar(pos, h);
        s.bar_width(p[0]).baseline(p[1]);
        s.orientation(b2 ? BarOrientation::Horizontal : BarOrientation::Vertical);
        s.gradient(b3);
        if (!ss.categories.empty())
            s.categories(ss.categories);
        StatFillStyle fs;
        snapshot_detail::read_fill_style(rd, fs);
        s.fill_style(fs);
        return &s;
    }
    if (ss.type == "histogram")
    {
        size_t                 n = 0;
        std::span<const float> values;
        if (!rd.read_count(n, 1) || !rd.read_span(n, values))
            return nullptr;
        const int bins = static_cast<int>(std::clamp(p[0], 1.0f, 100'000.0f));
        auto&     s    = ax.histogram(values, bins);
        s.cumulative(b1).density(b2).gradient(b3);
        StatFillStyle fs;
        snapshot_detail::read_fill_style(rd, fs);
        s.fill_style(fs);
        return &s;
    }
    if (ss.type == "band")
    {
        size_t                 n = 0;
        std::span<const float> x;
        std::span<const float> lo;
        std::span<const float> hi;
        if (!rd.read_count(n, 3) || !rd.read_span(n, x) || !rd.read_span(n, lo)
            || !rd.read_span(n, hi))
            return nullptr;
        auto& s = ax.band(x, lo, hi);
        s.fill_opacity(p[0]).edge_width(p[1]).show_edges(b2);
        return &s;
    }
    if (ss.type == "stem")
    {
        size_t                 n = 0;
        std::span<const float> x;
        std::span<const float> y;
        if (!rd.read_count(n, 2) || !rd.read_span(n, x) || !rd.read_span(n, y))
            return nullptr;
        auto& s = ax.stem(x, y);
        s.baseline(p[0]).stem_width(std::max(p[1], 0.0f)).show_heads(b2);
        return &s;
    }
    if (ss.type == "image")
        return snapshot_detail::add_image_from_payload(ax, ss, p, rd);
    if (ss.type == "contour")
        return snapshot_detail::add_contour_from_payload(ax, p, rd);
    if (ss.type == "box")
    {
        size_t n = 0;
        if (!rd.read_count(n, 8))
            return nullptr;
        std::vector<float>        positions;
        std::vector<BoxPlotStats> stats;
        positions.reserve(n);
        stats.reserve(n);
        for (size_t i = 0; i < n; ++i)
        {
            float        x     = 0.0f;
            float        count = 0.0f;
            BoxPlotStats st;
            if (!rd.read(x) || !rd.read(st.median) || !rd.read(st.q1) || !rd.read(st.q3)
                || !rd.read(st.whisker_low) || !rd.read(st.whisker_high) || !rd.read(count))
                return nullptr;
            size_t                 n_out = 0;
            std::span<const float> outliers;
            if (!rd.read_count(n_out, 1) || !rd.read_span(n_out, outliers))
                return nullptr;
            st.count = (std::isfinite(count) && count >= 1.0f && count <= 1e15f)
                           ? static_cast<std::size_t>(count)
                           : 0;
            st.outliers.assign(outliers.begin(), outliers.end());
            positions.push_back(x);
            stats.push_back(std::move(st));
        }
        StatFillStyle fs;
        snapshot_detail::read_fill_style(rd, fs);
        auto& s = ax.box_plot();
        s.box_width(p[0]).show_outliers(b1).notched(b2).gradient(b3).fill_style(fs);
        for (size_t i = 0; i < n; ++i)
            s.add_box(positions[i], std::move(stats[i]));
        return &s;
    }

    // "violin"
    size_t n = 0;
    if (!rd.read_count(n, 2))
        return nullptr;
    std::vector<std::pair<float, std::span<const float>>> violins;
    violins.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        float                  x     = 0.0f;
        size_t                 count = 0;
        std::span<const float> values;
        if (!rd.read(x) || !rd.read_count(count, 1) || !rd.read_span(count, values))
            return nullptr;
        violins.emplace_back(x, values);
    }
    StatFillStyle fs;
    snapshot_detail::read_fill_style(rd, fs);
    auto& s = ax.violin();
    s.fill_style(fs);
    s.violin_width(p[0])
        .resolution(static_cast<int>(std::clamp(p[1], 2.0f, 10'000.0f)))
        .show_box(b2)
        .gradient(b3);
    for (const auto& [x, values] : violins)
        s.add_violin(x, values);
    return &s;
}

// Grid slots whose 2D axes has a twinx() twin, in order.  The snapshot lists
// the twins after the grid slots, in this order.
inline std::vector<size_t> snapshot_twin_hosts(const Figure& fig)
{
    std::vector<size_t> out;
    for (size_t i = 0; i < fig.axes().size(); ++i)
        if (fig.axes()[i] && fig.axes()[i]->twin())
            out.push_back(i);
    return out;
}

// ─── Series enumeration ─────────────────────────────────────────────────────

// Visit every series the snapshot carries, in snapshot order:
// fn(uint32_t axes_slot, uint32_t figure_wide_index, const Series&).
template <typename Fn>
inline void for_each_snapshot_series(const Figure& fig, Fn&& fn)
{
    uint32_t     global = 0;
    const size_t slots  = snapshot_axes_slot_count(fig);
    auto         visit  = [&](const AxesBase* ax, size_t index)
    {
        if (!ax)
            return;
        for (const auto& s_ptr : ax->series())
        {
            if (!s_ptr || snapshot_series_type(*s_ptr)[0] == '\0')
                continue;
            fn(static_cast<uint32_t>(index), global++, *s_ptr);
        }
    };
    for (size_t slot = 0; slot < slots; ++slot)
        visit(snapshot_axes_at(fig, slot), slot);
    // twinx() twins follow the grid slots (snapshot_twin_hosts()).
    size_t index = slots;
    for (size_t host : snapshot_twin_hosts(fig))
        visit(fig.axes()[host]->twin(), index++);
}

// ─── Serialize a Figure into a SnapshotFigureState ──────────────────────────
// The snapshot state of one grid-slot axes (2D or 3D; null = an empty slot,
// a blank 2D axes).
inline ipc::SnapshotAxisState axes_snapshot_state(const AxesBase* base)
{
    ipc::SnapshotAxisState sa;
    if (auto* ax = dynamic_cast<const Axes*>(base))
    {
        sa.x_min   = ax->x_limits().min;
        sa.x_max   = ax->x_limits().max;
        sa.y_min   = ax->y_limits().min;
        sa.y_max   = ax->y_limits().max;
        sa.x_label = ax->xlabel();
        sa.y_label = ax->ylabel();
        ipc::axis_format_to_state(*ax, sa);
        ipc::capture_axis_ticks(*ax, sa);
        for (const auto& ann : ax->annotations())
        {
            if (ann)
                sa.annotations.push_back(ipc::annotation_to_state(*ann));
        }
    }
    else if (auto* ax3 = dynamic_cast<const Axes3D*>(base))
    {
        sa.is_3d            = true;
        sa.x_min            = ax3->x_limits().min;
        sa.x_max            = ax3->x_limits().max;
        sa.y_min            = ax3->y_limits().min;
        sa.y_max            = ax3->y_limits().max;
        sa.z_min            = ax3->z_limits().min;
        sa.z_max            = ax3->z_limits().max;
        sa.x_label          = ax3->xlabel();
        sa.y_label          = ax3->ylabel();
        sa.light_mode       = static_cast<uint8_t>(ax3->light_mode());
        sa.fog              = ax3->fog();
        sa.light_angles_set = true;
        sa.light_azimuth    = ax3->light_azimuth();
        sa.light_elevation  = ax3->light_elevation();
    }
    if (base)
    {
        sa.grid_visible     = base->grid_enabled();
        sa.title            = base->title();
        sa.colorbar_visible = base->colorbar_visible();
        sa.colorbar_label   = base->colorbar_label();
    }
    return sa;
}

// The snapshot state of the twinx() twin @p tw of axes @p host (its own y
// axis; the x axis is the host's).
inline ipc::SnapshotAxisState twin_snapshot_state(const Axes& tw, int32_t host)
{
    ipc::SnapshotAxisState sa;
    sa.twin_of = host;
    sa.x_min   = tw.x_limits().min;
    sa.x_max   = tw.x_limits().max;
    sa.y_min   = tw.y_limits().min;
    sa.y_max   = tw.y_limits().max;
    sa.y_label = tw.ylabel();
    ipc::axis_format_to_state(tw, sa);
    ipc::capture_axis_ticks(tw, sa);
    for (const auto& ann : tw.annotations())
    {
        if (ann)
            sa.annotations.push_back(ipc::annotation_to_state(*ann));
    }
    sa.grid_visible = false;
    return sa;
}

// The snapshot state of one series (axes_index left 0).
inline ipc::SnapshotSeriesState series_snapshot_state(const Series& s)
{
    ipc::SnapshotSeriesState ss;
    ss.type         = snapshot_series_type(s);
    ss.name         = s.label();
    ss.color_r      = s.color().r;
    ss.color_g      = s.color().g;
    ss.color_b      = s.color().b;
    ss.color_a      = s.color().a;
    ss.color_index  = s.auto_color_index();                     // window resolves from its palette
    ss.color_letter = static_cast<uint8_t>(s.color_letter());   // ... or letter shade
    ss.visible      = s.visible();
    ss.opacity      = s.opacity();
    // x_data()/y_data() are relative to these double origins when the
    // series was fed double data with large values (e.g. timestamps).
    ss.x_origin     = s.x_offset();
    ss.y_origin     = s.y_offset();
    ss.marker_size  = s.marker_size();
    ss.line_style   = static_cast<uint8_t>(s.line_style());
    ss.marker_style = static_cast<uint8_t>(s.marker_style());

    if (auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        ss.line_width = line->width();
        ss.draw_style = ipc::draw_style_to_wire(line->draw_style());
        ss.dense_mode = ipc::dense_mode_to_wire(line->dense_mode());
    }
    else if (auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        ss.line_width = chunked->width();
    else if (auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        ss.marker_size = scatter->size();
    else if (auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
    {
        ss.line_width  = l3->width();
        ss.depth_shade = l3->depth_shade() ? 1 : 0;
    }
    else if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        ss.marker_size = s3->size();
        ss.depth_shade = s3->depth_shade() ? 1 : 0;
    }
    else if (auto* surf = dynamic_cast<const SurfaceSeries*>(&s))
    {
        ss.show_edges     = surf->show_edges();
        ss.contour_levels = surf->contour_projection() ? surf->contour_levels() : 0;
        const Color& ec   = surf->edge_color();
        ss.edge_color     = {ec.r, ec.g, ec.b, ec.a};
    }

    // Surface / colormapped scatter: colormap, range, per-point values.
    ipc::series_colormap_to_state(s, ss);

    encode_snapshot_series_data(s, ss);
    if (auto* bar = dynamic_cast<const BarSeries*>(&s))
        ss.categories = bar->categories();
    else if (auto* img = dynamic_cast<const ImageSeries*>(&s))
    {
        ss.categories = img->x_categories();
        ss.categories.insert(ss.categories.end(),
                             img->y_categories().begin(),
                             img->y_categories().end());
    }
    return ss;
}

// The figure-level snapshot state of @p fig (no axes, no series).
inline ipc::SnapshotFigureState figure_snapshot_header(const Figure& fig, uint64_t figure_id)
{
    ipc::SnapshotFigureState snap;
    snap.figure_id       = figure_id;
    snap.title           = fig.tab_title();   // empty = caller / window picks "Figure N"
    snap.width           = fig.width();
    snap.height          = fig.height();
    snap.grid_rows       = fig.grid_rows();
    snap.grid_cols       = fig.grid_cols();
    snap.legend_position = ipc::legend_position_to_wire(fig.legend().position);
    // A built-in plot style travels by name (the window re-applies it).
    if (fig.style_sheet() && style::find(fig.style_name()))
        snap.style = fig.style_name();
    ipc::figure_layout_to_state(fig, snap);
    return snap;
}

inline ipc::SnapshotFigureState figure_to_snapshot(const Figure& fig, uint64_t figure_id)
{
    ipc::SnapshotFigureState snap = figure_snapshot_header(fig, figure_id);

    // One axes entry per grid slot so axes_index == subplot index - 1 on both
    // sides; an empty slot (gap in the grid) becomes a blank 2D axes.
    const size_t slots = snapshot_axes_slot_count(fig);
    for (size_t slot = 0; slot < slots; ++slot)
        snap.axes.push_back(axes_snapshot_state(snapshot_axes_at(fig, slot)));
    for (size_t host : snapshot_twin_hosts(fig))
        snap.axes.push_back(
            twin_snapshot_state(*fig.axes()[host]->twin(), static_cast<int32_t>(host)));

    for_each_snapshot_series(fig,
                             [&](uint32_t slot, uint32_t /*global*/, const Series& s)
                             {
                                 ipc::SnapshotSeriesState ss = series_snapshot_state(s);
                                 ss.axes_index               = slot;
                                 snap.series.push_back(std::move(ss));
                             });

    // Series the snapshot cannot carry are not shown by the window: name them.
    std::string not_sent;
    size_t      not_sent_count = 0;
    auto        note_unsent    = [&](const AxesBase* ax)
    {
        if (!ax)
            return;
        for (const auto& s_ptr : ax->series())
        {
            if (!s_ptr || snapshot_series_type(*s_ptr)[0] != '\0')
                continue;
            if (!not_sent.empty())
                not_sent += ", ";
            not_sent += "'" + s_ptr->label() + "' (" + snapshot_unsent_series_kind(*s_ptr) + ")";
            ++not_sent_count;
        }
    };
    for (size_t slot = 0; slot < slots; ++slot)
        note_unsent(snapshot_axes_at(fig, slot));
    for (size_t host : snapshot_twin_hosts(fig))
        note_unsent(fig.axes()[host]->twin());
    if (not_sent_count > 0)
        SPECTRA_LOG_WARN("ipc",
                         "figure {}: {} series not shown in multi-process windows (not "
                         "supported there yet): {}",
                         figure_id,
                         not_sent_count,
                         not_sent);

    return snap;
}

}   // namespace spectra
