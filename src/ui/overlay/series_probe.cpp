#include "series_probe.hpp"

#include "core/axis_scale.hpp"
#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "measure_math.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

namespace spectra::probe
{

namespace
{

// Random access to the x/y samples of a series.
struct ViewSamples
{
    data::SampleView xs;
    data::SampleView ys;

    size_t size() const { return std::min(xs.size(), ys.size()); }
    double x(size_t i) const { return xs[i]; }
    double y(size_t i) const { return ys[i]; }
};

// Random access to the samples of a chunked series, in full precision.
struct ChunkedSamples
{
    const ChunkedLineSeries& s;

    size_t size() const { return s.point_count(); }
    double x(size_t i) const { return s.x_at(i); }
    double y(size_t i) const { return s.y_at(i); }
};

// First index whose x is > lx (x sorted ascending).
template <typename Samples>
size_t upper_index(const Samples& d, double lx)
{
    size_t lo = 0;
    size_t hi = d.size();
    while (lo < hi)
    {
        const size_t mid = lo + (hi - lo) / 2;
        if (d.x(mid) <= lx)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

bool finite_xy(double x, double y)
{
    return std::isfinite(x) && std::isfinite(y);
}

// Y (local) at local x @p lx on the segment (x0, y0)-(x1, y1), interpolated in
// axis space so the value lies on the drawn line.  Returns t along the
// segment in axis space through @p t_out.
double lerp_axis_space(const ProbeScale& sc,
                       double            x0,
                       double            y0,
                       double            x1,
                       double            y1,
                       double            lx,
                       double&           t_out)
{
    const double ax0 = to_axis_space(sc.x, x0 + sc.xoff);
    const double ax1 = to_axis_space(sc.x, x1 + sc.xoff);
    const double alx = to_axis_space(sc.x, lx + sc.xoff);
    const double t   = ax1 != ax0 ? (alx - ax0) / (ax1 - ax0) : 1.0;
    t_out            = t;
    const double ay0 = to_axis_space(sc.y, y0 + sc.yoff);
    const double ay1 = to_axis_space(sc.y, y1 + sc.yoff);
    return from_axis_space(sc.y, ay0 + t * (ay1 - ay0)) - sc.yoff;
}

template <typename Samples>
ProbeSample sample_sorted(const Samples& d, double lx, ProbeMode mode, const ProbeScale& sc)
{
    ProbeSample  out;
    const size_t n = d.size();
    if (n == 0 || !std::isfinite(lx))
        return out;

    const size_t hi = upper_index(d, lx);   // x[hi - 1] <= lx < x[hi]
    if (hi == 0)
        return out;   // left of the first sample
    const size_t lo = hi - 1;
    if (hi == n)
    {
        // At or right of the last sample: only an exact hit counts.
        if (d.x(lo) == lx && finite_xy(d.x(lo), d.y(lo)))
        {
            out.valid = true;
            out.x     = d.x(lo);
            out.y     = d.y(lo);
            out.index = lo;
        }
        return out;
    }

    const double x0 = d.x(lo);
    const double x1 = d.x(hi);
    const double y0 = d.y(lo);
    const double y1 = d.y(hi);

    if (mode == ProbeMode::Nearest)
    {
        // Nearest finite sample of the two around lx (in axis space so log-X
        // picks the visually closer neighbor, stepping over NaN gaps).
        const bool ok0 = finite_xy(d.x(lo), d.y(lo));
        const bool ok1 = finite_xy(d.x(hi), d.y(hi));
        if (!ok0 && !ok1)
            return out;
        bool pick_hi = !ok0;
        if (ok0 && ok1)
        {
            const double ax0 = to_axis_space(sc.x, x0 + sc.xoff);
            const double ax1 = to_axis_space(sc.x, x1 + sc.xoff);
            const double alx = to_axis_space(sc.x, lx + sc.xoff);
            if (std::isfinite(ax0) && std::isfinite(ax1) && std::isfinite(alx))
                pick_hi = std::abs(ax1 - alx) < std::abs(alx - ax0);
            else
                pick_hi = (x1 - lx) < (lx - x0);
        }
        const size_t idx = pick_hi ? hi : lo;
        out.valid        = true;
        out.x            = d.x(idx);
        out.y            = d.y(idx);
        out.index        = idx;
        return out;
    }

    // An exact hit on a finite sample has a value even at the edge of a gap.
    if (x0 == lx && finite_xy(d.x(lo), d.y(lo)))
    {
        out.valid = true;
        out.x     = x0;
        out.y     = y0;
        out.index = lo;
        return out;
    }
    if (!std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(y0) || !std::isfinite(y1))
        return out;   // NaN break: the line is not drawn here
    out.valid = true;
    out.x     = lx;
    if (x1 == x0)
    {
        out.y     = y1;
        out.index = hi;
        return out;
    }
    double       t        = 0.0;
    const double interp_y = lerp_axis_space(sc, x0, y0, x1, y1, lx, t);
    if (!std::isfinite(interp_y))
    {
        out.valid = false;
        return out;
    }
    out.y            = interp_y;
    out.index        = t < 0.5 ? lo : hi;
    out.interpolated = true;
    return out;
}

// Shift a local sample into absolute coordinates.
ProbeSample to_absolute(ProbeSample s, double xoff, double yoff)
{
    if (s.valid)
    {
        s.x += xoff;
        s.y += yoff;
    }
    return s;
}

}   // namespace

ProbeSample sample_sorted_at_x(const data::SampleView& x,
                               const data::SampleView& y,
                               double                  lx,
                               ProbeMode               mode,
                               const ProbeScale&       scale)
{
    return sample_sorted(ViewSamples{x, y}, lx, mode, scale);
}

namespace
{
// True when the finite x values never change direction (all ascending or all
// descending; NaN gaps allowed), so each x lies on at most one segment run.
bool finite_x_monotonic(const data::SampleView& x)
{
    int    dir  = 0;
    double prev = 0.0;
    bool   have = false;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double v = x[i];
        if (!std::isfinite(v))
            continue;
        if (have && v != prev)
        {
            const int d = v > prev ? 1 : -1;
            if (dir != 0 && d != dir)
                return false;
            dir = d;
        }
        prev = v;
        have = true;
    }
    return true;
}
}   // namespace

ProbeSample sample_unsorted_at_x(const data::SampleView& x,
                                 const data::SampleView& y,
                                 double                  lx,
                                 ProbeMode               mode,
                                 const ProbeScale&       scale)
{
    ProbeSample  out;
    const size_t n = std::min(x.size(), y.size());
    if (n == 0 || !std::isfinite(lx))
        return out;

    // Rows in random x order: a segment spanning lx joins two unrelated rows
    // (y = x^2 read 38.0 at x = 6), so only a real sample is a fair answer.
    if (mode == ProbeMode::Interpolate && !finite_x_monotonic(x.first(n)))
        mode = ProbeMode::Nearest;

    if (mode == ProbeMode::Interpolate)
    {
        for (size_t i = 0; i + 1 < n; ++i)
        {
            const double x0 = x[i];
            const double x1 = x[i + 1];
            const double y0 = y[i];
            const double y1 = y[i + 1];
            if (!std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(y0)
                || !std::isfinite(y1))
            {
                // An exact hit on the finite end of a broken segment still has
                // a value (edge of a NaN gap).
                for (size_t k : {i, i + 1})
                {
                    if (x[k] == lx && finite_xy(x[k], y[k]))
                    {
                        out.valid = true;
                        out.x     = x[k];
                        out.y     = y[k];
                        out.index = k;
                        return out;
                    }
                }
                continue;
            }
            if (lx < std::min(x0, x1) || lx > std::max(x0, x1))
                continue;
            out.valid = true;
            out.x     = lx;
            if (x1 == x0)
            {
                out.y     = y0;
                out.index = i;
                return out;
            }
            double t         = 0.0;
            out.y            = lerp_axis_space(scale, x0, y0, x1, y1, lx, t);
            out.index        = t < 0.5 ? i : i + 1;
            out.interpolated = lx != x0 && lx != x1;
            if (lx == x0)
                out.y = y0;
            else if (lx == x1)
                out.y = y1;
            return out;
        }
        if (n == 1 && x[0] == lx && finite_xy(x[0], y[0]))
        {
            out.valid = true;
            out.x     = x[0];
            out.y     = y[0];
        }
        return out;
    }

    double xmin = std::numeric_limits<double>::infinity();
    double xmax = -std::numeric_limits<double>::infinity();
    double best = std::numeric_limits<double>::infinity();
    size_t bi   = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (!finite_xy(x[i], y[i]))
            continue;
        const double xi = x[i];
        xmin            = std::min(xmin, xi);
        xmax            = std::max(xmax, xi);
        const double d  = std::abs(xi - lx);
        if (d < best)
        {
            best = d;
            bi   = i;
        }
    }
    if (!std::isfinite(best) || lx < xmin || lx > xmax)
        return out;
    out.valid = true;
    out.x     = x[bi];
    out.y     = y[bi];
    out.index = bi;
    return out;
}

namespace
{
// What XIndex looks at in one frame.
constexpr size_t FRAME_SAMPLES = 1 << 18;

// sample_unsorted_at_x() of evenly spaced samples and of the ones around the
// nearest of them: what can be said of many samples at once.
ProbeSample sample_some_at_x(const data::SampleView& xs,
                             const data::SampleView& ys,
                             double                  lx,
                             ProbeMode               mode,
                             const ProbeScale&       scale)
{
    constexpr size_t COUNT = 16'384;

    const size_t        n    = std::min(xs.size(), ys.size());
    const size_t        step = std::max<size_t>(1, n / COUNT);
    std::vector<double> x;
    std::vector<double> y;
    x.reserve(n / step + 2);
    y.reserve(n / step + 2);
    const auto add = [&](size_t i)
    {
        x.push_back(xs[i]);
        y.push_back(ys[i]);
    };
    for (size_t i = 0; i < n; i += step)
        add(i);
    add(n - 1);
    const data::SampleView some_x = SampleChunk({}, x);
    ProbeSample out = sample_unsorted_at_x(some_x, SampleChunk({}, y), lx, ProbeMode::Nearest);
    if (!out.valid)
        return out;
    out.index = std::min(out.index * step, n - 1);

    // Only where x runs one way there is a value between two samples.
    const bool   between = mode == ProbeMode::Interpolate && finite_x_monotonic(some_x);
    const size_t begin   = out.index - std::min(out.index, step);
    const size_t end     = std::min(n, out.index + step + 1);
    ProbeSample  around  = sample_unsorted_at_x(xs.subview(begin, end - begin),
                                              ys.subview(begin, end - begin),
                                              lx,
                                              between ? mode : ProbeMode::Nearest,
                                              scale);
    around.index += begin;
    return around.valid || between ? around : out;
}
}   // namespace

void XIndex::begin_frame()
{
    left_       = FRAME_SAMPLES;
    incomplete_ = false;
    blocks_.drop_unused();
    blocks_.begin_search();
}

ProbeSample XIndex::at(const Series&           series,
                       const data::SampleView& xs,
                       const data::SampleView& ys,
                       double                  lx,
                       ProbeMode               mode,
                       const ProbeScale&       scale,
                       double                  tolerance)
{
    constexpr size_t BLOCK = 1024;
    constexpr double INF   = std::numeric_limits<double>::infinity();

    const size_t           n      = std::min(xs.size(), ys.size());
    const StreamPosition   place  = detail::StoredSamples::position(series);
    const size_t           skip   = place.first % BLOCK;   // samples of block 0 that are gone
    const size_t           count  = (skip + n + BLOCK - 1) / BLOCK;
    StreamBlocks<Block>&   known  = blocks_.of(series.instance_id(), place.edition);
    const std::span<Block> blocks = known.blocks(place.first / BLOCK, count);
    // Samples that are replaced in every frame would never be all looked at:
    // begin when they stay.
    if (known.fresh && n > FRAME_SAMPLES)
    {
        incomplete_ = true;
        return sample_some_at_x(xs, ys, lx, mode, scale);
    }
    const auto begin_of = [&](size_t b) { return std::max(b * BLOCK, skip) - skip; };
    const auto end_of   = [&](size_t b) { return std::min(n, (b + 1) * BLOCK + 1 - skip); };

    double lo   = INF;
    double hi   = -INF;
    bool   up   = false;
    bool   down = false;
    double last = std::numeric_limits<double>::quiet_NaN();
    for (size_t k = 0; k < count; ++k)
    {
        Block&       b   = blocks[k];
        const size_t end = end_of(k) + skip - k * BLOCK;
        if (b.end != end)
        {
            if (left_ < BLOCK)
            {
                incomplete_ = true;
                return sample_some_at_x(xs, ys, lx, mode, scale);
            }
            left_ -= BLOCK;
            b       = {.lo = INF, .hi = -INF, .end = end};
            b.first = std::numeric_limits<double>::quiet_NaN();
            b.last  = b.first;
            for (size_t i = begin_of(k); i < end_of(k); ++i)
            {
                const double x = xs[i];
                if (!std::isfinite(x))
                    continue;
                b.up |= x > b.last;
                b.down |= x < b.last;
                b.first = std::isnan(b.first) ? x : b.first;
                b.last  = x;
                if (std::isfinite(ys[i]))
                {
                    b.lo = std::min(b.lo, x);
                    b.hi = std::max(b.hi, x);
                }
            }
        }
        lo = std::min(lo, b.lo);
        hi = std::max(hi, b.hi);
        up |= b.up || b.first > last;
        down |= b.down || b.first < last;
        last = std::isnan(b.last) ? last : b.last;
    }

    ProbeSample out;
    if (!(lx >= lo && lx <= hi))
        return out;
    const auto read = [&](size_t k, ProbeMode how)
    {
        const size_t begin = begin_of(k);
        ProbeSample  r     = sample_unsorted_at_x(xs.subview(begin, end_of(k) - begin),
                                             ys.subview(begin, end_of(k) - begin),
                                             lx,
                                             how,
                                             scale);
        r.index += begin;
        return r;
    };
    const auto distance = [&](size_t k)
    {
        return blocks[k].lo > blocks[k].hi ? INF
                                           : std::max({blocks[k].lo - lx, lx - blocks[k].hi, 0.0});
    };
    // x runs one way: the first segment that spans lx (see
    // sample_unsorted_at_x()).
    if (mode == ProbeMode::Interpolate && !(up && down))
    {
        for (size_t k = 0; k < count && !out.valid; ++k)
            if (distance(k) == 0.0)
                out = read(k, mode);
        return out;
    }
    // The nearest sample.
    double     best = INF;
    const auto look = [&](size_t k)
    {
        for (size_t i = begin_of(k); i < end_of(k); ++i)
            if (const double d = std::abs(xs[i] - lx); d < best && finite_xy(xs[i], ys[i]))
            {
                best = d;
                out  = {.valid = true, .x = xs[i], .y = ys[i], .index = i};
            }
    };
    size_t nearest = 0;
    for (size_t k = 1; k < count; ++k)
        nearest = distance(k) < distance(nearest) ? k : nearest;
    look(nearest);
    size_t looked = BLOCK;
    for (size_t k = 0; k < count && best > tolerance; ++k)
    {
        if (!(distance(k) < best))
            continue;
        if (looked >= 200 * BLOCK)
            break;
        look(k);
        looked += BLOCK;
    }
    return out;
}

ProbeSample sample_chunked_at_x(const ChunkedLineSeries& s,
                                double                   lx,
                                ProbeMode                mode,
                                const ProbeScale&        scale)
{
    return sample_sorted(ChunkedSamples(s), lx, mode, scale);
}

ProbeSample sample_series_at_x(const Series& s,
                               double        abs_x,
                               ProbeMode     mode,
                               ScaleType     xscale,
                               ScaleType     yscale,
                               XIndex*       index,
                               double        tolerance)
{
    const double     xoff = s.x_offset();
    const double     yoff = s.y_offset();
    const double     lx   = abs_x - xoff;
    const ProbeScale sc{xscale, yscale, xoff, yoff};

    const auto unsorted = [&](const data::SampleView& x,
                              const data::SampleView& y,
                              ProbeMode               how,
                              const ProbeScale&       in)
    {
        return index && std::min(x.size(), y.size()) >= XIndex::MIN_SAMPLES
                   ? index->at(s, x, y, lx, how, in, tolerance)
                   : sample_unsorted_at_x(x, y, lx, how, in);
    };

    if (const auto* ls = dynamic_cast<const LineSeries*>(&s))
    {
        // Markers without a line connect nothing: read the nearest sample.
        const ProbeMode m = ls->line_style() == LineStyle::None ? ProbeMode::Nearest : mode;
        const auto      r = ls->x_is_sorted()
                                ? sample_sorted_at_x(x_samples(*ls), y_samples(*ls), lx, m, sc)
                                : unsorted(x_samples(*ls), y_samples(*ls), m, sc);
        return to_absolute(r, xoff, yoff);
    }
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        // A point cloud (unsorted x) has no "value at X"; only scatter series
        // sampled along x (time series drawn with markers) take part.
        if (!sc->x_is_sorted())
            return {};
        return to_absolute(
            sample_sorted_at_x(x_samples(*sc), y_samples(*sc), lx, ProbeMode::Nearest),
            xoff,
            yoff);
    }
    if (const auto* st = dynamic_cast<const StemSeries*>(&s))
    {
        const auto r = unsorted(st->stem_x(), st->stem_y(), ProbeMode::Nearest, {});
        return to_absolute(r, xoff, yoff);
    }
    if (const auto* cs = dynamic_cast<const ChunkedLineSeries*>(&s))
        return to_absolute(sample_chunked_at_x(*cs, lx, mode, sc), xoff, yoff);
    if (const auto* bs = dynamic_cast<const BarSeries*>(&s))
    {
        ProbeSample out;
        if (bs->orientation() != BarOrientation::Vertical)
            return out;
        const auto&  pos = bs->bar_positions();
        const auto&  h   = bs->bar_heights();
        const double hw  = static_cast<double>(bs->bar_width()) * 0.5;
        const size_t n   = std::min(pos.size(), h.size());
        for (size_t i = n; i-- > 0;)   // last drawn bar wins
        {
            if (lx >= pos[i] - hw && lx <= pos[i] + hw && std::isfinite(h[i]))
            {
                out.valid = true;
                out.x     = pos[i];
                out.y     = bs->bottoms().empty() ? h[i] : bs->bar_top(i);
                out.index = i;
                return to_absolute(out, xoff, yoff);
            }
        }
        return out;
    }
    if (const auto* hs = dynamic_cast<const HistogramSeries*>(&s))
    {
        ProbeSample out;
        const auto  bin = histogram_bin_at_x(*hs, lx);
        if (!bin)
            return out;
        const auto& e = hs->bin_edges();
        out.valid     = true;
        out.x         = (static_cast<double>(e[*bin]) + e[*bin + 1]) * 0.5;
        out.y         = hs->bin_counts()[*bin];
        out.index     = *bin;
        return to_absolute(out, xoff, yoff);
    }
    return {};
}

namespace
{
// The sample without a finite value that breaks the line at lx: the nearer of the
// two around it.  Invalid when there is none there, or lx is past an end.
template <typename Samples>
ProbeSample gap_in(const Samples& d, double lx)
{
    ProbeSample  out;
    const size_t n  = d.size();
    const size_t hi = upper_index(d, lx);
    if (hi == 0 || (hi == n && d.x(hi - 1) != lx))
        return out;
    const size_t lo     = hi - 1;
    const auto   is_gap = [&](size_t i) { return std::isfinite(d.x(i)) && !std::isfinite(d.y(i)); };
    size_t       at     = hi < n && d.x(hi) - lx < lx - d.x(lo) ? hi : lo;
    if (!is_gap(at))
        at = at == lo && hi < n ? hi : lo;
    if (!is_gap(at))
        return out;
    return {.valid = true, .x = d.x(at), .y = d.y(at), .index = at};
}

ProbeSample gap_at_x(const Series& s, double abs_x)
{
    const double lx = abs_x - s.x_offset();
    if (!std::isfinite(lx))
        return {};
    ProbeSample out;
    if (const auto* line = dynamic_cast<const LineSeries*>(&s); line && line->x_is_sorted())
        out = gap_in(ViewSamples{x_samples(*line), y_samples(*line)}, lx);
    else if (const auto* points = dynamic_cast<const ScatterSeries*>(&s);
             points && points->x_is_sorted())
        out = gap_in(ViewSamples{x_samples(*points), y_samples(*points)}, lx);
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        out = gap_in(ChunkedSamples{*chunked}, lx);
    return to_absolute(out, s.x_offset(), s.y_offset());
}
}   // namespace

void sort_compare_rows(std::vector<CompareRow>& rows, CompareSort sort)
{
    if (sort == CompareSort::Legend)
    {
        std::stable_sort(rows.begin(),
                         rows.end(),
                         [](const CompareRow& a, const CompareRow& b)
                         { return a.series_index < b.series_index; });
        return;
    }
    std::stable_sort(rows.begin(),
                     rows.end(),
                     [](const CompareRow& a, const CompareRow& b)
                     {
                         const bool fa = std::isfinite(a.sample.y);
                         const bool fb = std::isfinite(b.sample.y);
                         if (fa != fb)
                             return fa;   // finite values first
                         if (!fa)
                             return a.series_index < b.series_index;
                         return a.sample.y > b.sample.y;
                     });
}

std::vector<CompareRow> compare_at_x(const Axes& axes,
                                     double      abs_x,
                                     ProbeMode   mode,
                                     CompareSort sort,
                                     XIndex*     index)
{
    // A quarter of a pixel.
    const double tolerance =
        0.25 * measure::pixel_resolution(axes.xscale(), axes.x_limits(), axes.viewport().w, abs_x);
    std::vector<CompareRow> rows;
    int                     idx = -1;
    for (const auto& sp : axes.series())
    {
        ++idx;
        if (!sp || !sp->visible() || sp->is_reference_line())
            continue;
        ProbeSample smp =
            sample_series_at_x(*sp, abs_x, mode, axes.xscale(), axes.yscale(), index, tolerance);
        // A curve with a gap here stays in the list (S3-22).
        if (!smp.valid)
            smp = gap_at_x(*sp, abs_x);
        if (!smp.valid)
            continue;
        rows.push_back({sp.get(), idx, smp});
    }
    sort_compare_rows(rows, sort);
    return rows;
}

std::vector<CompareRow> compare_at_x_both_axes(const Axes& axes,
                                               double      abs_x,
                                               ProbeMode   mode,
                                               CompareSort sort,
                                               XIndex*     index)
{
    std::vector<CompareRow> rows = compare_at_x(axes, abs_x, mode, sort, index);
    if (const Axes* tw = axes.twin())
    {
        for (CompareRow& r : compare_at_x(*tw, abs_x, mode, sort, index))
        {
            r.right_axis = true;
            rows.push_back(r);
        }
    }
    return rows;
}

SegmentClosest closest_on_segment(double ax, double ay, double bx, double by, double px, double py)
{
    const double dx  = bx - ax;
    const double dy  = by - ay;
    const double len = dx * dx + dy * dy;
    double       t   = 0.0;
    if (len > 0.0)
        t = std::clamp(((px - ax) * dx + (py - ay) * dy) / len, 0.0, 1.0);
    const double cx = ax + t * dx - px;
    const double cy = ay + t * dy - py;
    return {t, cx * cx + cy * cy};
}

IndexRange sorted_window(const data::SampleView& x, double lo, double hi)
{
    size_t b = x.lower_bound(lo);
    size_t e = x.upper_bound(hi);
    if (b > 0)
        --b;
    if (e < x.size())
        ++e;
    return {b, std::max(b, e)};
}

std::optional<size_t> bar_at(const BarSeries& bars, double x, double y)
{
    const auto&  pos  = bars.bar_positions();
    const auto&  h    = bars.bar_heights();
    const double hw   = static_cast<double>(bars.bar_width()) * 0.5;
    const bool   vert = bars.orientation() == BarOrientation::Vertical;
    // Along the bar: x for vertical bars, y for horizontal ones.
    const double along  = vert ? x : y;
    const double across = vert ? y : x;
    const size_t n      = std::min(pos.size(), h.size());
    for (size_t i = n; i-- > 0;)   // last drawn bar wins
    {
        if (!std::isfinite(h[i]))
            continue;
        if (along < pos[i] - hw || along > pos[i] + hw)
            continue;
        const auto [v0, v1] = std::minmax({bars.bar_base(i), bars.bar_top(i)});
        if (across >= v0 && across <= v1)
            return i;
    }
    return std::nullopt;
}

std::optional<size_t> histogram_bin_at_x(const HistogramSeries& hist, double x)
{
    const auto& e = hist.bin_edges();
    const auto& c = hist.bin_counts();
    if (e.size() < 2 || c.size() + 1 != e.size() || !std::isfinite(x))
        return std::nullopt;
    if (x < e.front() || x > e.back())
        return std::nullopt;
    const auto it =
        std::upper_bound(e.begin(),
                         e.end(),
                         x,
                         [](double v, float edge) { return v < static_cast<double>(edge); });
    size_t bin = static_cast<size_t>(it - e.begin());
    bin        = bin == 0 ? 0 : bin - 1;
    return std::min(bin, c.size() - 1);
}

std::optional<size_t> histogram_bin_at(const HistogramSeries& hist, double x, double y)
{
    const auto bin = histogram_bin_at_x(hist, x);
    if (!bin)
        return std::nullopt;
    const double h = hist.bin_counts()[*bin];
    if (y < std::min(0.0, h) || y > std::max(0.0, h))
        return std::nullopt;
    return bin;
}

std::optional<size_t> box_at(const BoxPlotSeries& boxes, double x, double y)
{
    const double hw = static_cast<double>(boxes.box_width()) * 0.5;
    for (size_t i = boxes.positions().size(); i-- > 0;)   // last drawn box wins
    {
        const BoxPlotStats& s   = boxes.stats()[i];
        const double        off = std::abs(x - boxes.positions()[i]);
        if ((off <= hw && y >= s.q1 && y <= s.q3)
            || (off <= hw * 0.5 && y >= s.whisker_low && y <= s.whisker_high))
            return i;
    }
    return std::nullopt;
}

namespace
{
// Calls fn(corners) for each triangle of a fill ({x, y, alpha} per vertex), the
// last one first, until it returns true.
template <typename Fn>
bool any_triangle(std::span<const float> verts, Fn&& fn)
{
    for (size_t t = verts.size() / 9; t-- > 0;)
        if (fn(verts.subspan(t * 9, 9)))
            return true;
    return false;
}

bool in_triangle(std::span<const float> v, double x, double y)
{
    const auto side = [&](size_t a, size_t b)
    {
        return (static_cast<double>(v[b]) - v[a]) * (y - v[a + 1])
               - (static_cast<double>(v[b + 1]) - v[a + 1]) * (x - v[a]);
    };
    const double p = side(0, 3), q = side(3, 6), r = side(6, 0);
    return (p >= 0.0 && q >= 0.0 && r >= 0.0) || (p <= 0.0 && q <= 0.0 && r <= 0.0);
}
}   // namespace

std::optional<size_t> violin_at(const ViolinSeries& violins, double x, double y)
{
    std::optional<size_t> hit;
    any_triangle(violins.fill_verts(),
                 [&](std::span<const float> tri)
                 {
                     if (!in_triangle(tri, x, y))
                         return false;
                     // The triangles of a violin start on its axis, those of the
                     // small box in it do not.
                     const auto& all = violins.violins();
                     for (size_t i = all.size(); i-- > 0 && !hit;)
                         if (all[i].x_position == tri[0])
                             hit = i;
                     return hit.has_value();
                 });
    return hit;
}

bool band_at(const BandSeries& band,
             double            x,
             double            y,
             size_t&           index,
             double&           lower,
             double&           upper)
{
    const auto xs = band.x_values();
    const auto lo = band.lower_values();
    const auto hi = band.upper_values();
    for (size_t i = 0; i + 1 < xs.size(); ++i)
    {
        const double x0 = xs[i];
        const double x1 = xs[i + 1];
        if (!(x >= std::min(x0, x1) && x <= std::max(x0, x1)) || x0 == x1)
            continue;
        const double t = (x - x0) / (x1 - x0);
        lower          = std::lerp(static_cast<double>(lo[i]), static_cast<double>(lo[i + 1]), t);
        upper          = std::lerp(static_cast<double>(hi[i]), static_cast<double>(hi[i + 1]), t);
        index          = i;
        if (y >= std::min(lower, upper) && y <= std::max(lower, upper))   // false for a gap
            return true;
    }
    return false;
}

void visit_samples(const Series& s, double lo, double hi, const SampleFn& fn)
{
    const double xoff  = s.x_offset();
    const double yoff  = s.y_offset();
    const auto   visit = [&](size_t begin, size_t end, auto&& x, auto&& y)
    {
        for (size_t i = begin; i < end; ++i)
            if (!fn(i, x(i) + xoff, y(i) + yoff))
                return;
    };
    const auto visit_columns =
        [&](const data::SampleView& xs, const data::SampleView& ys, bool sorted)
    {
        const size_t n = std::min(xs.size(), ys.size());
        IndexRange   r{0, n};
        if (sorted && n > 0)
            r = sorted_window(xs.first(n), lo - xoff, hi - xoff);
        visit(r.begin, r.end, [&](size_t i) { return xs[i]; }, [&](size_t i) { return ys[i]; });
    };

    if (const auto* ls = dynamic_cast<const LineSeries*>(&s))
    {
        visit_columns(x_samples(*ls), y_samples(*ls), ls->x_is_sorted());
    }
    else if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        visit_columns(x_samples(*sc), y_samples(*sc), sc->x_is_sorted());
    }
    else if (const auto* cs = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        const size_t n     = cs->point_count();
        const size_t begin = cs->lower_index(lo - xoff);
        size_t       end   = cs->lower_index(hi - xoff);
        while (end < n && cs->x_at(end) <= hi - xoff)   // equal x at the end
            ++end;
        visit(
            begin > 0 ? begin - 1 : 0,
            std::min(end + 1, n),
            [&](size_t i) { return cs->x_at(i); },
            [&](size_t i) { return cs->y_at(i); });
    }
    else if (const auto* st = dynamic_cast<const StemSeries*>(&s))
    {
        visit_columns(st->stem_x(), st->stem_y(), false);
    }
    else if (const auto* bs = dynamic_cast<const BarSeries*>(&s))
    {
        if (bs->orientation() == BarOrientation::Vertical)
            visit_columns(bs->bar_positions(), bs->bar_heights(), false);
        else
            visit_columns(bs->bar_heights(), bs->bar_positions(), false);
    }
    else if (const auto* hs = dynamic_cast<const HistogramSeries*>(&s))
    {
        const auto& e = hs->bin_edges();
        const auto& c = hs->bin_counts();
        if (c.size() + 1 == e.size())
            visit(
                0,
                c.size(),
                [&](size_t i) { return (static_cast<double>(e[i]) + e[i + 1]) * 0.5; },
                [&](size_t i) { return static_cast<double>(c[i]); });
    }
}

bool area_in_box(const Series& s, double x_lo, double x_hi, double y_lo, double y_hi)
{
    x_lo -= s.x_offset();
    x_hi -= s.x_offset();
    y_lo -= s.y_offset();
    y_hi -= s.y_offset();
    const auto reaches = [](double from, double to, double lo, double hi)   // false when one is NaN
    { return std::min(from, to) <= hi && std::max(from, to) >= lo; };

    // A corner of the triangle in the box, or one of the box in it, or an edge that
    // crosses the box.
    const auto in_box = [&](std::span<const float> v)
    {
        if (!reaches(std::min({v[0], v[3], v[6]}), std::max({v[0], v[3], v[6]}), x_lo, x_hi)
            || !reaches(std::min({v[1], v[4], v[7]}), std::max({v[1], v[4], v[7]}), y_lo, y_hi))
            return false;
        // Apart when all corners of the box lie on the outer side of one edge.
        const double turn =
            (static_cast<double>(v[3]) - v[0]) * (static_cast<double>(v[7]) - v[1])
            - (static_cast<double>(v[4]) - v[1]) * (static_cast<double>(v[6]) - v[0]);
        for (size_t a = 0; a < 9; a += 3)
        {
            const size_t b       = (a + 3) % 9;
            const double ex      = static_cast<double>(v[b]) - v[a];
            const double ey      = static_cast<double>(v[b + 1]) - v[a + 1];
            const auto   outside = [&](double x, double y)
            { return (ex * (y - v[a + 1]) - ey * (x - v[a])) * turn < 0.0; };
            if (outside(x_lo, y_lo) && outside(x_lo, y_hi) && outside(x_hi, y_lo)
                && outside(x_hi, y_hi))
                return false;
        }
        return true;
    };

    if (const auto* st = dynamic_cast<const StemSeries*>(&s))
    {
        const auto&  x = st->stem_x();
        const auto&  y = st->stem_y();
        const size_t n = std::min(x.size(), y.size());
        for (size_t i = 0; i < n; ++i)
            if (std::isfinite(y[i]) && reaches(x[i], x[i], x_lo, x_hi)
                && reaches(st->baseline(), y[i], y_lo, y_hi))
                return true;
    }
    else if (const auto* bs = dynamic_cast<const BarSeries*>(&s))
    {
        const bool   vert = bs->orientation() == BarOrientation::Vertical;
        const auto&  pos  = bs->bar_positions();
        const auto&  h    = bs->bar_heights();
        const double hw   = static_cast<double>(bs->bar_width()) * 0.5;
        const size_t n    = std::min(pos.size(), h.size());
        for (size_t i = 0; i < n; ++i)
            if (std::isfinite(h[i])
                && reaches(pos[i] - hw, pos[i] + hw, vert ? x_lo : y_lo, vert ? x_hi : y_hi)
                && reaches(bs->bar_base(i), bs->bar_top(i), vert ? y_lo : x_lo, vert ? y_hi : x_hi))
                return true;
    }
    else if (const auto* hs = dynamic_cast<const HistogramSeries*>(&s))
    {
        const auto& e = hs->bin_edges();
        const auto& c = hs->bin_counts();
        for (size_t i = 0; i < c.size() && i + 1 < e.size(); ++i)
            if (c[i] > 0.0f && reaches(e[i], e[i + 1], x_lo, x_hi)
                && reaches(0.0, c[i], y_lo, y_hi))
                return true;
    }
    else if (const auto* bp = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        const double hw = static_cast<double>(bp->box_width()) * 0.5;
        for (size_t i = 0; i < bp->positions().size(); ++i)
        {
            const double        x  = bp->positions()[i];
            const BoxPlotStats& st = bp->stats()[i];
            if ((reaches(x - hw, x + hw, x_lo, x_hi) && reaches(st.q1, st.q3, y_lo, y_hi))
                || (reaches(x - hw * 0.5, x + hw * 0.5, x_lo, x_hi)
                    && reaches(st.whisker_low, st.whisker_high, y_lo, y_hi)))
                return true;
        }
    }
    else if (const auto* vs = dynamic_cast<const ViolinSeries*>(&s))
        return any_triangle(vs->fill_verts(), in_box);
    else if (const auto* band = dynamic_cast<const BandSeries*>(&s))
        return any_triangle(band->fill_verts(), in_box);
    return false;
}

std::optional<float> contour_level_for_point(const ContourSeries& contour, size_t point_index)
{
    for (const auto& r : contour.level_ranges())
    {
        if (point_index >= r.first_point && point_index < r.first_point + r.point_count)
            return r.level;
    }
    return std::nullopt;
}

}   // namespace spectra::probe
