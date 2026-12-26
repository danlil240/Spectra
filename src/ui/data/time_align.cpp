#include "ui/data/time_align.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>
#include <utility>

#include "core/stored_samples.hpp"
#include "math/data_transform.hpp"

namespace spectra::align
{

namespace
{

// Points of the grids of read_curves(): the whole curve, and its details.
constexpr double GRID_POINTS = 131072.0;
constexpr double FINE_POINTS = 1048576.0;
// A curve of few samples is matched between them too.
constexpr double LEAST_POINTS = 256.0;
// The part of the shorter curve that has to lie on the other one.
constexpr double LEAST_OVERLAP = 0.5;
// Of two shifts that fit equally well, the one where more of the curves is compared.
constexpr double OVERLAP_WEIGHT = 0.02;
// A shift that fits this little worse could be the right one as well.
constexpr double ALMOST = 0.03;

struct Samples
{
    data::SampleView x;
    data::SampleView y;
    std::size_t      count  = 0;
    double           offset = 0.0;
    bool             sorted = false;
    DrawStyle        style  = DrawStyle::Default;
};

Samples samples_of(const Series& series)
{
    Samples s;
    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&series))
    {
        s.x      = detail::StoredSamples::x(*chunked);
        s.y      = detail::StoredSamples::y(*chunked);
        s.sorted = chunked->x_is_sorted();
    }
    else if (const auto* states = dynamic_cast<const StateSeries*>(&series))
    {
        s.x      = states->columns().x();
        s.y      = states->columns().y();
        s.sorted = states->columns().x_sorted();
    }
    else
    {
        s.x = detail::stored_x(series);
        s.y = detail::stored_y(series);
        if (const auto* line = dynamic_cast<const LineSeries*>(&series))
        {
            s.sorted = line->x_is_sorted();
            s.style  = line->draw_style();
        }
        else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
            s.sorted = scatter->x_is_sorted();
    }
    s.count  = std::min(s.x.size(), s.y.size());
    s.offset = series.x_offset();
    return s;
}

// Calls @p f(x, y) for the samples with a finite x in order of x until it returns false.
template <typename F>
void in_order(const Samples& s, F&& f)
{
    if (s.sorted)
    {
        for (std::size_t i = 0; i < s.count; ++i)
            if (const double x = s.x[i]; std::isfinite(x) && !f(s.offset + x, s.y[i]))
                return;
        return;
    }
    std::vector<std::pair<double, double>> points;
    points.reserve(s.count);
    for (std::size_t i = 0; i < s.count; ++i)
        if (const double x = s.x[i]; std::isfinite(x))
            points.emplace_back(s.offset + x, s.y[i]);
    std::ranges::stable_sort(points, {}, &std::pair<double, double>::first);
    for (const auto& [x, y] : points)
        if (!f(x, y))
            return;
}

struct Span
{
    double      first = 0.0;
    double      last  = 0.0;
    std::size_t count = 0;   // samples with a value

    double length() const { return last - first; }
    double spacing() const { return length() / static_cast<double>(count - 1); }
};

Span span_of(const Samples& s)
{
    Span span;
    in_order(s,
             [&](double x, double y)
             {
                 if (std::isfinite(y))
                 {
                     span.first = span.count == 0 ? x : span.first;
                     span.last  = x;
                     ++span.count;
                 }
                 return true;
             });
    return span;
}

Grid grid_of(const Samples& s, const Span& span, double step)
{
    Grid              grid{.start = span.first, .step = step, .y = {}, .known = {}};
    const std::size_t n = static_cast<std::size_t>(std::floor(span.length() / step)) + 1;
    grid.y.assign(n, 0.0);
    grid.known.assign(n, 0);
    const double last = static_cast<double>(n - 1);
    // More samples than points: the mean around each point, so that no detail is left to
    // chance.  Else the line between the samples.
    const bool                 dense = span.spacing() < 0.5 * step;
    const bool                 steps = s.style != DrawStyle::Default;
    std::vector<std::uint32_t> count(dense ? n : 0, 0);
    double                     x0  = 0.0;
    double                     y0  = 0.0;
    bool                       gap = true;   // no value right before
    in_order(s,
             [&](double x, double y)
             {
                 if (!std::isfinite(y))
                 {
                     gap = true;
                     return true;
                 }
                 if (!gap && x > x0)
                 {
                     // Never past the ends: a cast of anything else is undefined.
                     const double from = std::clamp(std::ceil((x0 - span.first) / step), 0.0, last);
                     const double to   = std::clamp(std::floor((x - span.first) / step), 0.0, last);
                     for (double k = from; k <= to; k += 1.0)
                     {
                         const auto i = static_cast<std::size_t>(k);
                         if (dense && count[i] > 0)
                             continue;
                         const double part = (span.first + k * step - x0) / (x - x0);
                         grid.y[i]         = steps ? y0 : y0 + part * (y - y0);
                         grid.known[i]     = 1;
                     }
                 }
                 if (dense)
                 {
                     const auto i = static_cast<std::size_t>(
                         std::clamp(std::round((x - span.first) / step), 0.0, last));
                     grid.y[i]     = count[i] == 0 ? y : grid.y[i] + y;
                     grid.known[i] = 1;
                     ++count[i];
                 }
                 x0  = x;
                 y0  = y;
                 gap = false;
                 return true;
             });
    for (std::size_t i = 0; i < count.size(); ++i)
        if (count[i] > 1)
            grid.y[i] /= static_cast<double>(count[i]);
    return grid;
}

// Mean 0 and size 1, so that the sums below keep their digits; false for a flat curve.
bool normalize(Grid& grid)
{
    double n   = 0.0;
    double sum = 0.0;
    double top = 0.0;
    for (std::size_t i = 0; i < grid.y.size(); ++i)
        if (grid.known[i])
        {
            n += 1.0;
            sum += grid.y[i];
            top = std::max(top, std::abs(grid.y[i]));
        }
    if (n < 2.0)
        return false;
    const double mean    = sum / n;
    double       squares = 0.0;
    for (std::size_t i = 0; i < grid.y.size(); ++i)
        if (grid.known[i])
            squares += (grid.y[i] - mean) * (grid.y[i] - mean);
    const double size = std::sqrt(squares / n);
    if (!(size > 1e-12 * top) || !std::isfinite(size))
        return false;
    for (std::size_t i = 0; i < grid.y.size(); ++i)
        grid.y[i] = grid.known[i] ? (grid.y[i] - mean) / size : 0.0;
    return true;
}

// The sums over the points where both curves are known.
struct Sums
{
    double n = 0.0, a = 0.0, b = 0.0, aa = 0.0, bb = 0.0, ab = 0.0;

    // Pearson's correlation; nothing where one of them is flat.
    std::optional<double> correlation() const
    {
        const double va = aa / n - (a / n) * (a / n);
        const double vb = bb / n - (b / n) * (b / n);
        // The curves have the variance 1: a piece with next to none is their noise.
        constexpr double FLAT = 0.02;
        if (!(va > FLAT) || !(vb > FLAT))
            return std::nullopt;
        return std::clamp((ab / n - (a / n) * (b / n)) / std::sqrt(va * vb), -1.0, 1.0);
    }
};

// Point k of @p a on point k + lag of @p b.
Sums sums_at(const Grid& a, const Grid& b, std::ptrdiff_t lag)
{
    const auto na   = static_cast<std::ptrdiff_t>(a.y.size());
    const auto nb   = static_cast<std::ptrdiff_t>(b.y.size());
    const auto from = std::max<std::ptrdiff_t>(0, -lag);
    const auto to   = std::min(na, nb - lag);
    Sums       s;
    for (std::ptrdiff_t k = from; k < to; ++k)
    {
        const auto i = static_cast<std::size_t>(k);
        const auto j = static_cast<std::size_t>(k + lag);
        if (!a.known[i] || !b.known[j])
            continue;
        s.n += 1.0;
        s.a += a.y[i];
        s.b += b.y[j];
        s.aa += a.y[i] * a.y[i];
        s.bb += b.y[j] * b.y[j];
        s.ab += a.y[i] * b.y[j];
    }
    return s;
}

using Complex = std::complex<double>;

// The spectra of a curve, of its squares and of where it is known.
struct Spectra
{
    std::vector<Complex> y, squares, known;

    Spectra(const Grid& grid, std::size_t size) : y(size), squares(size), known(size)
    {
        for (std::size_t i = 0; i < grid.y.size(); ++i)
        {
            y[i]       = grid.y[i];
            squares[i] = grid.y[i] * grid.y[i];
            known[i]   = grid.known[i] ? 1.0 : 0.0;
        }
        for (auto* v : {&y, &squares, &known})
            fft_radix2(*v);
    }
};

// Sum over k of a[k] * b[k + lag] for every lag, those below 0 at the end; from the
// spectra of a and b.
std::vector<double> cross(const std::vector<Complex>& a, const std::vector<Complex>& b)
{
    std::vector<Complex> product(a.size());
    // The inverse transform as the conjugate of the forward one.
    for (std::size_t i = 0; i < a.size(); ++i)
        product[i] = std::conj(std::conj(a[i]) * b[i]);
    fft_radix2(product);
    std::vector<double> out(a.size());
    for (std::size_t i = 0; i < a.size(); ++i)
        out[i] = product[i].real() / static_cast<double>(a.size());
    return out;
}

double known_points(const Grid& grid)
{
    return static_cast<double>(std::count(grid.known.begin(), grid.known.end(), 1));
}

// The top of the parabola through three points one apart, from the middle one.
double top_between(double before, double at, double after)
{
    const double bend = before - 2.0 * at + after;
    return bend < 0.0 ? std::clamp(0.5 * (before - after) / bend, -0.5, 0.5) : 0.0;
}

}   // namespace

bool is_curve(const Series& series)
{
    return !series.is_reference_line()
           && (dynamic_cast<const LineSeries*>(&series)
               || dynamic_cast<const ScatterSeries*>(&series)
               || dynamic_cast<const ChunkedLineSeries*>(&series))
           && samples_of(series).count > 0;
}

std::optional<std::pair<double, double>> x_range(const Series& series)
{
    const Samples s    = samples_of(series);
    double        low  = std::numeric_limits<double>::infinity();
    double        high = -low;
    // In order: the ends are enough.
    for (std::size_t i = 0; i < s.count && !(s.sorted && low <= high); ++i)
        if (const double x = s.x[i]; std::isfinite(x))
        {
            low  = std::min(low, x);
            high = std::max(high, x);
        }
    for (std::size_t i = s.count; s.sorted && i-- > 0;)
        if (const double x = s.x[i]; std::isfinite(x))
        {
            high = std::max(high, x);
            break;
        }
    if (!(low <= high))
        return std::nullopt;
    return std::pair{s.offset + low, s.offset + high};
}

std::optional<double> first_x(const Series& series)
{
    std::optional<double> found;
    in_order(samples_of(series),
             [&](double x, double y)
             {
                 if (std::isfinite(y))
                     found = x;
                 return !found;
             });
    return found;
}

std::optional<double> first_crossing(const Series& series, double level, Edge edge)
{
    std::optional<double> found;
    const Samples         s    = samples_of(series);
    double                x0   = 0.0;
    double                y0   = std::numeric_limits<double>::quiet_NaN();   // no sample yet
    bool                  gap  = false;
    const double          sign = edge == Edge::Rise ? 1.0 : -1.0;
    level -= series.y_offset();
    in_order(s,
             [&](double x, double y)
             {
                 if (!std::isfinite(y))
                 {
                     gap = true;
                     return true;
                 }
                 if (sign * y0 < sign * level && sign * y >= sign * level)
                 {
                     if (gap || s.style == DrawStyle::StepsPost)
                         found = x;
                     else if (s.style == DrawStyle::StepsPre)
                         found = x0;
                     else if (s.style == DrawStyle::StepsMid)
                         found = 0.5 * (x0 + x);
                     else
                         found = x0 + (level - y0) / (y - y0) * (x - x0);
                 }
                 x0  = x;
                 y0  = y;
                 gap = false;
                 return !found;
             });
    return found;
}

std::optional<std::pair<double, double>> value_range(const Series& series)
{
    const Samples s    = samples_of(series);
    double        low  = std::numeric_limits<double>::infinity();
    double        high = -low;
    for (std::size_t i = 0; i < s.count; ++i)
        if (const double y = s.y[i]; std::isfinite(y))
        {
            low  = std::min(low, y);
            high = std::max(high, y);
        }
    if (!(low <= high))
        return std::nullopt;
    return std::pair{series.y_offset() + low, series.y_offset() + high};
}

Curves read_curves(const Series& moving, const Series& fixed)
{
    Curves        out;
    const Samples a  = samples_of(moving);
    const Samples b  = samples_of(fixed);
    const Span    sa = span_of(a);
    const Span    sb = span_of(b);
    if (sa.count < 2 || sb.count < 2 || !(sa.length() > 0.0) || !(sb.length() > 0.0))
        return out;
    const double longer  = std::max(sa.length(), sb.length());
    const double shorter = std::min(sa.length(), sb.length());
    const double detail  = std::min({sa.spacing(), sb.spacing(), shorter / LEAST_POINTS});
    const double step    = std::max(detail, longer / GRID_POINTS);
    out.moving           = grid_of(a, sa, step);
    out.fixed            = grid_of(b, sb, step);
    const double fine    = std::max(detail, longer / FINE_POINTS);
    if (fine < 0.75 * step)
    {
        out.fine_moving = grid_of(a, sa, fine);
        out.fine_fixed  = grid_of(b, sb, fine);
    }
    return out;
}

std::optional<Match> best_match(const Curves& curves, const std::atomic<bool>* cancel)
{
    const auto stop = [cancel] { return cancel && cancel->load(std::memory_order_relaxed); };
    Grid       a    = curves.moving;
    Grid       b    = curves.fixed;
    if (a.y.empty() || b.y.empty() || !normalize(a) || !normalize(b))
        return std::nullopt;

    // The correlation at every lag, from sums that are cross-correlations themselves.
    std::size_t size = 1;
    while (size < a.y.size() + b.y.size())
        size *= 2;
    const Spectra sa(a, size);
    const Spectra sb(b, size);
    if (stop())
        return std::nullopt;
    const std::vector<double> n     = cross(sa.known, sb.known);
    const std::vector<double> sum_a = cross(sa.y, sb.known);
    const std::vector<double> sum_b = cross(sa.known, sb.y);
    const std::vector<double> aa    = cross(sa.squares, sb.known);
    const std::vector<double> bb    = cross(sa.known, sb.squares);
    const std::vector<double> ab    = cross(sa.y, sb.y);
    if (stop())
        return std::nullopt;

    const auto       first   = -static_cast<std::ptrdiff_t>(a.y.size()) + 1;
    const auto       last    = static_cast<std::ptrdiff_t>(b.y.size()) - 1;
    const double     shorter = std::min(known_points(a), known_points(b));
    constexpr double NONE    = -2.0;
    // By lag - first.
    std::vector<double> r(static_cast<std::size_t>(last - first + 1), NONE);
    std::ptrdiff_t      best       = first;
    double              best_score = NONE;
    for (std::ptrdiff_t lag = first; lag <= last; ++lag)
    {
        const auto   i       = static_cast<std::size_t>(lag < 0 ? lag + std::ssize(n) : lag);
        const double overlap = std::round(n[i]);
        if (overlap < std::max(2.0, LEAST_OVERLAP * shorter))
            continue;
        const auto value =
            Sums{.n = overlap, .a = sum_a[i], .b = sum_b[i], .aa = aa[i], .bb = bb[i], .ab = ab[i]}
                .correlation();
        if (!value)
            continue;
        r[static_cast<std::size_t>(lag - first)] = *value;
        const double score = *value + OVERLAP_WEIGHT * std::min(1.0, overlap / shorter);
        if (score > best_score)
        {
            best_score = score;
            best       = lag;
        }
    }
    if (best_score == NONE)
        return std::nullopt;

    const auto at = [&](std::ptrdiff_t lag)
    { return lag < first || lag > last ? NONE : r[static_cast<std::size_t>(lag - first)]; };
    Match      match;
    const auto shift_of = [&](double lag) { return b.start - a.start + lag * a.step; };
    const auto top_of   = [&](std::ptrdiff_t lag)
    {
        const bool inside = at(lag - 1) != NONE && at(lag + 1) != NONE;
        return static_cast<double>(lag)
               + (inside ? top_between(at(lag - 1), at(lag), at(lag + 1)) : 0.0);
    };
    match.quality = at(best);
    match.shift   = shift_of(top_of(best));

    // Down both sides of the peak; what fits as well beyond is another one.
    std::ptrdiff_t left  = best;
    std::ptrdiff_t right = best;
    const double   foot  = match.quality - 2.0 * ALMOST;
    while (left > first && at(left) > foot)
        --left;
    while (right < last && at(right) > foot)
        ++right;
    match.vague = static_cast<double>(right - left)
                  > 0.25 * static_cast<double>(std::min(a.y.size(), b.y.size()));
    // The nearest one: a signal that repeats has many.
    std::ptrdiff_t second = best;
    for (std::ptrdiff_t lag = first; lag <= last; ++lag)
        if ((lag < left || lag > right) && at(lag) > match.quality - ALMOST
            && at(lag) >= at(lag - 1) && at(lag) >= at(lag + 1)
            && (second == best || std::abs(lag - best) < std::abs(second - best)))
            second = lag;
    if (second != best)
        match.other = shift_of(top_of(second));

    // The same peak in all detail.
    Grid fa = curves.fine_moving;
    Grid fb = curves.fine_fixed;
    if (fa.y.empty() || fb.y.empty() || !normalize(fa) || !normalize(fb))
        return match;
    const double        middle = (match.shift - (fb.start - fa.start)) / fa.step;
    const auto          reach  = static_cast<std::ptrdiff_t>(std::ceil(1.5 * a.step / fa.step));
    const auto          center = static_cast<std::ptrdiff_t>(std::llround(middle));
    std::ptrdiff_t      top    = center;
    std::vector<double> fine;
    for (std::ptrdiff_t lag = center - reach; lag <= center + reach; ++lag)
    {
        if (stop())
            return std::nullopt;
        const Sums sums = sums_at(fa, fb, lag);
        fine.push_back(sums.n >= 2.0 ? sums.correlation().value_or(NONE) : NONE);
        if (fine.back() > fine[static_cast<std::size_t>(top - (center - reach))])
            top = lag;
    }
    const auto i = static_cast<std::size_t>(top - (center - reach));
    if (fine[i] == NONE)
        return match;
    const bool inside = i > 0 && i + 1 < fine.size() && fine[i - 1] != NONE && fine[i + 1] != NONE;
    match.quality     = fine[i];
    match.shift       = fb.start - fa.start
                  + (static_cast<double>(top)
                     + (inside ? top_between(fine[i - 1], fine[i], fine[i + 1]) : 0.0))
                        * fa.step;
    return match;
}

}   // namespace spectra::align
