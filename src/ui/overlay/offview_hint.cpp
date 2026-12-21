#include "ui/overlay/offview_hint.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <span>

#include <spectra/axes.hpp>

#include "ui/overlay/axis_mapping.hpp"

namespace spectra::offview
{
namespace
{

// Distance (in plot-area fractions) from (fx, fy) to the unit square.
double outside_distance(double fx, double fy)
{
    const double dx = std::max({0.0, -fx, fx - 1.0});
    const double dy = std::max({0.0, -fy, fy - 1.0});
    return std::hypot(dx, dy);
}

bool inside(double fx, double fy)
{
    return fx >= 0.0 && fx <= 1.0 && fy >= 0.0 && fy <= 1.0;
}

// Liang-Barsky: does the segment (x0, y0)-(x1, y1) touch the unit square?
bool segment_hits_view(double x0, double y0, double x1, double y1)
{
    double       t0 = 0.0, t1 = 1.0;
    const double dx = x1 - x0, dy = y1 - y0;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {x0, 1.0 - x0, y0, 1.0 - y0};
    for (int i = 0; i < 4; ++i)
    {
        if (p[i] == 0.0)
        {
            if (q[i] < 0.0)
                return false;
            continue;
        }
        const double r = q[i] / p[i];
        if (p[i] < 0.0)
            t0 = std::max(t0, r);
        else
            t1 = std::min(t1, r);
        if (t0 > t1)
            return false;
    }
    return true;
}

struct SeriesView
{
    std::span<const float> x;
    std::span<const float> y;
    bool                   sorted = false;
    bool                   line   = false;
};

bool series_view(const Series& s, SeriesView& out)
{
    if (const auto* ls = dynamic_cast<const LineSeries*>(&s))
    {
        out = {ls->x_data(), ls->y_data(), ls->x_is_sorted(), true};
        return true;
    }
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        out = {sc->x_data(), sc->y_data(), sc->x_is_sorted(), false};
        return true;
    }
    return false;
}

// Outcome for one series: in view, or the target to point at.
struct SeriesOutcome
{
    bool   has_data   = false;
    bool   in_view    = false;
    bool   has_target = false;
    double fx = 0.0, fy = 0.0;
};

SeriesOutcome search_series(const Series&      s,
                            const AxisMapping& map,
                            AxisLimits         xlim,
                            AxisLimits         ylim,
                            std::uint64_t&     examined)
{
    SeriesOutcome out;
    SeriesView    v;
    if (!series_view(s, v))
        return out;
    const size_t n = std::min(v.x.size(), v.y.size());
    if (n == 0)
        return out;
    const double xoff = s.x_offset();
    const double yoff = s.y_offset();

    // Plot-area fractions of sample i; false when it cannot be drawn.
    auto frac = [&](size_t i, double& fx, double& fy)
    {
        const double ax = static_cast<double>(v.x[i]) + xoff;
        const double ay = static_cast<double>(v.y[i]) + yoff;
        if (!std::isfinite(ax) || !std::isfinite(ay) || !map.x_drawable(ax) || !map.y_drawable(ay))
            return false;
        fx = map.x_fraction(ax);
        fy = map.y_fraction(ay);
        return std::isfinite(fx) && std::isfinite(fy);
    };

    double best_d  = std::numeric_limits<double>::infinity();
    auto   propose = [&](double fx, double fy)
    {
        out.has_data   = true;
        const double d = outside_distance(fx, fy);
        if (d < best_d)
        {
            best_d         = d;
            out.has_target = true;
            out.fx         = fx;
            out.fy         = fy;
        }
    };
    // A line piece between samples a and b (both drawable) crossing the view.
    auto segment_in_view = [&](size_t a, size_t b)
    {
        double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
        return v.line && frac(a, ax, ay) && frac(b, bx, by) && segment_hits_view(ax, ay, bx, by);
    };

    if (v.sorted)
    {
        // The samples whose x is inside the view, by binary search.
        const double lo = std::min(xlim.min, xlim.max);
        const double hi = std::max(xlim.min, xlim.max);
        const size_t b  = static_cast<size_t>(
            std::partition_point(v.x.begin(),
                                 v.x.begin() + static_cast<std::ptrdiff_t>(n),
                                 [&](float xv) { return static_cast<double>(xv) + xoff < lo; })
            - v.x.begin());
        const size_t e = static_cast<size_t>(
            std::partition_point(v.x.begin() + static_cast<std::ptrdiff_t>(b),
                                 v.x.begin() + static_cast<std::ptrdiff_t>(n),
                                 [&](float xv) { return static_cast<double>(xv) + xoff <= hi; })
            - v.x.begin());

        // Every sample here is inside the view in x, so only y decides; it
        // is compared in data space (the y mapping is monotonic), which keeps
        // the loop to a compare per sample.  Remember the nearest sample on
        // each side of the view for the arrow.
        const double ylo       = std::min(ylim.min, ylim.max);
        const double yhi       = std::max(ylim.min, ylim.max);
        const bool   log_y     = is_log_scale(map.yscale());
        int          prev_side = 0;   // +1 above, -1 below, 0 none / gap
        size_t       near_hi = n, near_lo = n;
        double       near_hi_y = std::numeric_limits<double>::infinity();
        double       near_lo_y = -std::numeric_limits<double>::infinity();
        for (size_t i = b; i < e; ++i)
        {
            const double yv = static_cast<double>(v.y[i]) + yoff;
            if (!std::isfinite(yv) || (log_y && yv <= 0.0))
            {
                prev_side = 0;   // a gap breaks the line
                continue;
            }
            const int side = yv > yhi ? 1 : (yv < ylo ? -1 : 0);
            // A sample in the view, or a line from above to below it (both
            // ends are inside the view's x range, so the piece crosses it).
            if (side == 0 || (v.line && prev_side != 0 && side != prev_side))
            {
                examined += i - b + 1;
                out.has_data = true;
                out.in_view  = true;
                return out;
            }
            if (side > 0 && yv < near_hi_y)
            {
                near_hi_y = yv;
                near_hi   = i;
            }
            else if (side < 0 && yv > near_lo_y)
            {
                near_lo_y = yv;
                near_lo   = i;
            }
            prev_side = side;
        }
        examined += e - b;
        for (size_t i : {near_hi, near_lo})
        {
            double fx = 0.0, fy = 0.0;
            if (i < n && frac(i, fx, fy))
                propose(fx, fy);
        }
        // The line pieces that enter or leave the visible x range.
        if (b > 0 && b < n && segment_in_view(b - 1, b))
        {
            out.has_data = true;
            out.in_view  = true;
            return out;
        }
        if (e > 0 && e < n && e > b && segment_in_view(e - 1, e))
        {
            out.has_data = true;
            out.in_view  = true;
            return out;
        }
        // Nothing in the visible x range: the nearest samples on each side.
        for (size_t i : {b > 0 ? b - 1 : n, e < n ? e : n})
        {
            if (i >= n)
                continue;
            ++examined;
            double fx = 0.0, fy = 0.0;
            if (frac(i, fx, fy))
                propose(fx, fy);
        }
        return out;
    }

    // Unsorted x: one pass (only when the view or data changed) that stops at
    // the first sample in the view.  A line may still cross the view between
    // samples; without sorted x that check would visit every segment, so when
    // the data bounds overlap the view the line counts as visible (no hint).
    double minx = std::numeric_limits<double>::infinity(), maxx = -minx;
    double miny = minx, maxy = -minx;
    for (size_t i = 0; i < n; ++i)
    {
        ++examined;
        double fx = 0.0, fy = 0.0;
        if (!frac(i, fx, fy))
            continue;
        if (inside(fx, fy))
        {
            out.has_data = true;
            out.in_view  = true;
            return out;
        }
        minx = std::min(minx, fx);
        maxx = std::max(maxx, fx);
        miny = std::min(miny, fy);
        maxy = std::max(maxy, fy);
        propose(fx, fy);
    }
    if (v.line && out.has_data && minx <= 1.0 && maxx >= 0.0 && miny <= 1.0 && maxy >= 0.0)
        out.in_view = true;
    return out;
}

void search_axes(const Axes& axes, Result& r, std::uint64_t& examined)
{
    const AxisMapping map(axes);
    const AxisLimits  xlim = axes.x_limits();
    const AxisLimits  ylim = axes.y_limits();
    for (const auto& sp : axes.series())
    {
        if (!sp || !sp->visible())
            continue;
        const SeriesOutcome o = search_series(*sp, map, xlim, ylim, examined);
        if (!o.has_data)
            continue;
        r.any_series = true;
        if (o.in_view)
        {
            r.any_in_view = true;
            return;
        }
        if (o.has_target)
            r.targets.push_back({sp.get(), sp->color(), o.fx, o.fy});
    }
}

void append_key(const Axes& axes, std::vector<std::uint64_t>& key)
{
    const AxisLimits xl = axes.x_limits();
    const AxisLimits yl = axes.y_limits();
    key.push_back(std::bit_cast<std::uint64_t>(xl.min));
    key.push_back(std::bit_cast<std::uint64_t>(xl.max));
    key.push_back(std::bit_cast<std::uint64_t>(yl.min));
    key.push_back(std::bit_cast<std::uint64_t>(yl.max));
    key.push_back(static_cast<std::uint64_t>(axes.xscale()) << 8
                  | static_cast<std::uint64_t>(axes.yscale()));
    for (const auto& sp : axes.series())
    {
        if (!sp)
            continue;
        key.push_back(sp->instance_id());
        key.push_back(sp->change_generation());
        key.push_back(sp->visible() ? 1u : 0u);
    }
}

}   // namespace

Result find(const Axes& axes, std::uint64_t* samples_examined)
{
    Result        r;
    std::uint64_t examined = 0;
    search_axes(axes, r, examined);
    if (!r.any_in_view && axes.twin())
        search_axes(*axes.twin(), r, examined);
    if (r.any_in_view)
        r.targets.clear();
    if (samples_examined)
        *samples_examined = examined;
    return r;
}

const Result& OffViewTracker::get(const Axes& axes)
{
    std::vector<std::uint64_t> key;
    append_key(axes, key);
    if (axes.twin())
        append_key(*axes.twin(), key);

    ++use_counter_;
    Entry* entry = nullptr;
    for (Entry& e : entries_)
        if (e.axes_id == axes.instance_id())
            entry = &e;
    if (!entry)
    {
        // Keep the cache small: drop the least recently used entry.
        if (entries_.size() >= 32)
        {
            auto lru = std::min_element(entries_.begin(),
                                        entries_.end(),
                                        [](const Entry& a, const Entry& b)
                                        { return a.last_used < b.last_used; });
            entries_.erase(lru);
        }
        entries_.push_back({});
        entry          = &entries_.back();
        entry->axes_id = axes.instance_id();
    }
    entry->last_used = use_counter_;
    if (entry->key != key || entry->key.empty())
    {
        entry->key    = std::move(key);
        entry->result = find(axes, &last_samples_);
        ++recomputes_;
    }
    return entry->result;
}

}   // namespace spectra::offview
