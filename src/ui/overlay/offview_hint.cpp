#include "ui/overlay/offview_hint.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iterator>
#include <ranges>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <tuple>
#include <utility>

#include "core/series_columns.hpp"
#include "core/state_strips.hpp"
#include "core/stored_samples.hpp"
#include "data/block_bounds.hpp"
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

constexpr double INF     = std::numeric_limits<double>::infinity();
constexpr size_t BLOCK   = data::BlockBounds::BLOCK;
constexpr size_t NOWHERE = std::numeric_limits<size_t>::max();

// The samples of a line or scatter and the extents that it keeps of them.
struct SeriesView
{
    explicit SeriesView(const Series& s) : xoff(s.x_offset()), yoff(s.y_offset())
    {
        if (const auto* ls = dynamic_cast<const LineSeries*>(&s))
        {
            columns = &ls->columns();
            sorted  = ls->x_is_sorted();
            line    = true;
        }
        else if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
        {
            columns = &sc->columns();
            sorted  = sc->x_is_sorted();
        }
        else if (const auto* cs = dynamic_cast<const ChunkedLineSeries*>(&s))
        {
            chunked = cs;
            sorted  = cs->x_is_sorted();
            line    = true;
            x       = detail::StoredSamples::x(*cs);
            y       = detail::StoredSamples::y(*cs);
        }
        if (columns)
        {
            x = columns->x();
            y = columns->y();
        }
        n = std::min(x.size(), y.size());
        if (n > 0)
            first = detail::StoredSamples::position(s).first;
    }

    double x_at(size_t i) const { return x[i] + xoff; }
    double y_at(size_t i) const { return y[i] + yoff; }

    // The end of the block of samples that sample i is in.
    size_t block_end(size_t i) const { return i + BLOCK - (first + i) % BLOCK; }

    data::Bounds x_bounds(size_t begin, size_t end) const
    {
        return columns ? columns->x_bounds(xoff, begin, end)
                       : detail::StoredSamples::x_bounds(*chunked, begin, end);
    }
    data::Bounds y_bounds(size_t begin, size_t end) const
    {
        return columns ? columns->y_bounds(yoff, begin, end)
                       : detail::StoredSamples::y_bounds(*chunked, begin, end);
    }

    const detail::SeriesColumns* columns = nullptr;   // of a line or scatter
    const ChunkedLineSeries*     chunked = nullptr;
    data::SampleView             x;
    data::SampleView             y;
    size_t                       n      = 0;
    std::uint64_t                first  = 0;   // stream index of sample 0
    double                       xoff   = 0.0;
    double                       yoff   = 0.0;
    bool                         sorted = false;
    bool                         line   = false;
};

// What an axes shows.
struct View
{
    explicit View(const Axes& axes) : map(axes), xlim(axes.x_limits()), ylim(axes.y_limits()) {}

    // Plot-area fractions of (x, y); false when it cannot be drawn.
    bool fractions(double x, double y, double& fx, double& fy) const
    {
        if (!std::isfinite(x) || !std::isfinite(y) || !map.x_drawable(x) || !map.y_drawable(y))
            return false;
        fx = map.x_fraction(x);
        fy = map.y_fraction(y);
        return std::isfinite(fx) && std::isfinite(fy);
    }

    AxisMapping map;
    AxisLimits  xlim;
    AxisLimits  ylim;
};

int contains(const AxisLimits& range, double v)
{
    return static_cast<int>(v >= range.min) & static_cast<int>(v <= range.max);
}

// The values whose fractions lie in [-d, 1 + d], and a few more.
AxisLimits values_within(ScaleType scale, const AxisLimits& lim, double d)
{
    if (!std::isfinite(d))
        return {-INF, INF};
    const double a    = axis_mapping::fraction_to_data(scale, lim, -d);
    const double b    = axis_mapping::fraction_to_data(scale, lim, 1.0 + d);
    const double lo   = std::min(a, b);
    const double hi   = std::max(a, b);
    const double more = 1e-9 * (hi - lo) + 1e-12 * std::max(std::abs(lo), std::abs(hi));
    return {lo - more, hi + more};
}

// The search in one series for one view.  run() goes on where it stopped, for
// the same view and samples, until it is done.
class SeriesSearch
{
   public:
    // Looks at about @p left samples at most and takes them off.
    void run(const SeriesView& s, const View& v, size_t& left)
    {
        if (done)
            return;
        done = s.n == 0 || (s.sorted ? run_sorted(s, v, left) : run_unsorted(s, v, left));
        if (done)
            blocks_ = {};
    }

    bool done     = false;
    bool has_data = false;
    bool in_view  = false;
    bool outside  = false;   // certain, also before it is done: nothing is in view
    // The nearest sample so far, if it is at a finite distance.
    double distance = INF;
    double fx = 0.0, fy = 0.0;
    double x = 0.0, y = 0.0;

   private:
    struct Block
    {
        size_t begin = 0;
        size_t end   = 0;
        double fx0 = 0.0, fx1 = 0.0, fy0 = 0.0, fy1 = 0.0;   // no sample is beyond these
        double distance = 0.0;                               // nor nearer than this
    };

    static bool take(size_t samples, size_t& left)
    {
        if (left < samples)
            return false;
        left -= samples;
        return true;
    }

    bool found_in_view()
    {
        has_data = true;
        in_view  = true;
        return true;
    }

    void propose(const SeriesView& s, const View& v, size_t i)
    {
        double px = 0.0, py = 0.0;
        if (!v.fractions(s.x_at(i), s.y_at(i), px, py))
            return;
        has_data       = true;
        const double d = outside_distance(px, py);
        if (d < distance || (d == distance && i < index_))
        {
            distance = d;
            index_   = i;
            fx       = px;
            fy       = py;
            x        = s.x_at(i);
            y        = s.y_at(i);
        }
    }

    // The nearest y above (below) the view, and the block that it is in.
    struct Side
    {
        double y     = 0.0;
        size_t begin = NOWHERE;
    };

    bool run_sorted(const SeriesView& s, const View& v, size_t& left)
    {
        // The samples whose x is inside the view.
        const double lo      = std::min(v.xlim.min, v.xlim.max);
        const double hi      = std::max(v.xlim.min, v.xlim.max);
        const auto   samples = std::views::iota(size_t{0}, s.n);
        const size_t b =
            *std::ranges::partition_point(samples, [&](size_t i) { return s.x_at(i) < lo; });
        const size_t e =
            *std::ranges::partition_point(samples.begin() + static_cast<std::ptrdiff_t>(b),
                                          samples.end(),
                                          [&](size_t i) { return s.x_at(i) <= hi; });

        // Of these only y decides.  It is compared in data space, as the y
        // mapping is monotonic.
        const double ylo   = std::min(v.ylim.min, v.ylim.max);
        const double yhi   = std::max(v.ylim.min, v.ylim.max);
        const bool   log_y = is_log_scale(v.map.yscale());
        // +1 above the view, -1 below, 0 inside; GAP is not drawn.
        constexpr int GAP     = 2;
        const auto    side_of = [&](double y)
        {
            if (!std::isfinite(y) || (log_y && y <= 0.0))
                return GAP;
            return y > yhi ? 1 : (y < ylo ? -1 : 0);
        };
        const auto note = [&](double y, int side, size_t begin)
        {
            if (side == 1 && (above_.begin == NOWHERE || y < above_.y))
                above_ = {y, begin};
            if (side == -1 && (below_.begin == NOWHERE || y > below_.y))
                below_ = {y, begin};
        };
        // A line that goes from above the view to below it crosses it, as both
        // ends are inside the x range.
        const auto passes = [&](int from, int to)
        { return s.line && from != GAP && to != GAP && from != to; };

        for (size_t at = std::max(b, next_); at < e; at = next_)
        {
            const size_t end   = std::min(e, s.block_end(at));
            int          prev  = at > b ? side_of(s.y_at(at - 1)) : GAP;
            bool         known = false;   // on which side of the view the block is
            if (end - at == BLOCK)
            {
                const data::Bounds y   = s.y_bounds(at, end);
                const bool         any = log_y ? y.has_positive : y.has;
                const double       min = (log_y ? y.min_positive : y.min) + s.yoff;
                const double       max = y.max + s.yoff;
                known                  = !any || min > yhi || max < ylo;
                if (any && known)
                {
                    if (passes(prev, side_of(s.y_at(at))))
                        return found_in_view();
                    note(min > yhi ? min : max, min > yhi ? 1 : -1, at);
                }
            }
            if (!known)
            {
                if (!take(end - at, left))
                    return false;
                for (size_t i = at; i < end; ++i)
                {
                    const double y    = s.y_at(i);
                    const int    side = side_of(y);
                    if (side == 0 || passes(prev, side))
                    {
                        left += end - i - 1;   // not looked at
                        return found_in_view();
                    }
                    note(y, side, at);
                    prev = side;
                }
            }
            next_ = end;
        }
        // The first samples with these y.
        for (const Side& side : {above_, below_})
        {
            if (side.begin == NOWHERE)
                continue;
            size_t i = side.begin;
            while (s.y_at(i) != side.y)
                ++i;
            left -= std::min(left, i - side.begin + 1);
            propose_first(s, v, i);
        }
        // The line pieces that enter or leave the visible x range.
        const auto segment_in_view = [&](size_t i, size_t k)
        {
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            return s.line && v.fractions(s.x_at(i), s.y_at(i), ax, ay)
                   && v.fractions(s.x_at(k), s.y_at(k), bx, by)
                   && segment_hits_view(ax, ay, bx, by);
        };
        if ((b > 0 && b < s.n && segment_in_view(b - 1, b))
            || (e > b && e < s.n && segment_in_view(e - 1, e)))
            return found_in_view();
        // The nearest samples beside it.
        for (const size_t i : {b > 0 ? b - 1 : s.n, e})
            if (i < s.n)
                propose_first(s, v, i);
        outside = true;
        return true;
    }

    // Of equally near ones the one that was proposed first counts.
    void propose_first(const SeriesView& s, const View& v, size_t i)
    {
        index_ = 0;
        propose(s, v, i);
    }

    // The ways in which a block reaches the view, or a side of it: a line in
    // unsorted order counts as visible when its extent overlaps the view, as
    // the pieces are too many to look at each.
    static bool reaches(int way, double fx0, double fx1, double fy0, double fy1)
    {
        return way == 0 ? fx0 <= 1.0 : way == 1 ? fx1 >= 0.0 : way == 2 ? fy0 <= 1.0 : fy1 >= 0.0;
    }

    bool run_unsorted(const SeriesView& s, const View& v, size_t& left)
    {
        if (next_ == 0 && !started_)
            start_unsorted(s, v);
        // Line: every way must be taken by a sample that is drawn.
        while (s.line && !outside && next_ < blocks_.size())
        {
            const Block& b    = blocks_[next_];
            const auto   open = [&](int way)
            { return !reached_[way] && reaches(way, b.fx0, b.fx1, b.fy0, b.fy1); };
            if (open(0) || open(1) || open(2) || open(3))
            {
                if (!take(b.end - b.begin, left))
                    return false;
                for (size_t i = b.begin; i < b.end && !all_reached(); ++i)
                {
                    double px = 0.0, py = 0.0;
                    if (v.fractions(s.x_at(i), s.y_at(i), px, py))
                        for (int way = 0; way < 4; ++way)
                            reached_[way] = reached_[way] || reaches(way, px, px, py, py);
                }
            }
            if (all_reached())
                return found_in_view();
            if (++next_ == blocks_.size())
                outside = true;
        }
        if (!by_distance_)
        {
            std::ranges::stable_sort(blocks_, {}, &Block::distance);
            by_distance_ = true;
            next_        = 0;
            // Without a line between them, only a sample can be in view.
            outside = outside || blocks_.empty() || blocks_.front().distance > 0.0;
        }
        // The nearest sample: only of the blocks that can have a nearer one, or
        // an earlier one that is as near.
        for (; next_ < blocks_.size(); ++next_)
        {
            const Block& b = blocks_[next_];
            if (b.distance > distance)
                break;
            if (b.distance == distance && b.begin > index_)
                continue;
            if (!take(b.end - b.begin, left))
                return false;
            scan(s, v, b);
            if (distance == 0.0)
                return found_in_view();
        }
        outside = true;
        return true;
    }

    bool all_reached() const { return reached_[0] && reached_[1] && reached_[2] && reached_[3]; }

    void start_unsorted(const SeriesView& s, const View& v)
    {
        started_         = true;
        const bool log_x = is_log_scale(v.map.xscale());
        const bool log_y = is_log_scale(v.map.yscale());
        for (size_t begin = 0, end = 0; begin < s.n; begin = end)
        {
            end                  = std::min(s.n, s.block_end(begin));
            const data::Bounds x = s.x_bounds(begin, end);
            const data::Bounds y = s.y_bounds(begin, end);
            if (!(log_x ? x.has_positive : x.has) || !(log_y ? y.has_positive : y.has))
                continue;
            Block      b{.begin = begin, .end = end};
            const auto x_of = [&](double value) { return v.map.x_fraction(value + s.xoff); };
            const auto y_of = [&](double value) { return v.map.y_fraction(value + s.yoff); };
            std::tie(b.fx0, b.fx1) =
                std::minmax({x_of(log_x ? x.min_positive : x.min), x_of(x.max)});
            std::tie(b.fy0, b.fy1) =
                std::minmax({y_of(log_y ? y.min_positive : y.min), y_of(y.max)});
            b.distance = std::hypot(std::max({0.0, -b.fx1, b.fx0 - 1.0}),
                                    std::max({0.0, -b.fy1, b.fy0 - 1.0}));
            blocks_.push_back(b);
        }
        for (int way = 0; s.line && way < 4; ++way)
            outside = outside
                      || std::ranges::none_of(blocks_,
                                              [&](const Block& b)
                                              { return reaches(way, b.fx0, b.fx1, b.fy0, b.fy1); });
    }

    void scan(const SeriesView& s, const View& v, const Block& b)
    {
        std::array<double, BLOCK> xs;
        std::array<double, BLOCK> ys;
        const auto                read = [&](const data::SampleView& from, auto& to, double offset)
        {
            from.for_each_run(b.begin,
                              b.end,
                              [&](auto run, size_t at)
                              {
                                  std::ranges::transform(
                                      run,
                                      to.begin() + static_cast<std::ptrdiff_t>(at - b.begin),
                                      [&](double value) { return value + offset; });
                              });
        };
        read(s.x, xs, s.xoff);
        read(s.y, ys, s.yoff);
        // First without a branch, as for points in random order it is not
        // predictable.
        std::array<std::uint32_t, BLOCK> candidates;
        size_t                           count = 0;
        const AxisLimits                 in_x  = near_x_;
        const AxisLimits                 in_y  = near_y_;
        for (size_t k = 0; k < b.end - b.begin; ++k)
        {
            candidates[count] = static_cast<std::uint32_t>(k);
            count += static_cast<size_t>(contains(in_x, xs[k]) & contains(in_y, ys[k]));
        }
        for (size_t c = 0; c < count; ++c)
        {
            const size_t k = candidates[c];
            if (contains(near_x_, xs[k]) != 0 && contains(near_y_, ys[k]) != 0)
                propose(s, v, b.begin + k);
            // The part of the plane where a nearer one can be.
            if (distance < 0.9 * near_)
            {
                near_   = distance;
                near_x_ = values_within(v.map.xscale(), v.xlim, near_);
                near_y_ = values_within(v.map.yscale(), v.ylim, near_);
            }
        }
    }

    size_t next_  = 0;   // sorted: sample; else block
    size_t index_ = NOWHERE;
    // Sorted x.
    Side above_;
    Side below_;
    // Unsorted x.
    std::vector<Block>  blocks_;
    bool                started_     = false;
    bool                by_distance_ = false;
    std::array<bool, 4> reached_{};
    double              near_ = INF;
    AxisLimits          near_x_{-INF, INF};
    AxisLimits          near_y_{-INF, INF};
};

// The strips of states of a plot that has nothing else: they are drawn at any y,
// so only x counts.
void search_strips(const Axes& axes, Result& out)
{
    for (const Axes* a : {&axes, static_cast<const Axes*>(axes.twin())})
    {
        if (!a)
            continue;
        const View   view(*a);
        const double lo  = std::min(view.xlim.min, view.xlim.max);
        const double hi  = std::max(view.xlim.min, view.xlim.max);
        const double mid = axis_mapping::fraction_to_data(view.map.yscale(), view.ylim, 0.5);
        for (const auto& series : a->series())
        {
            const auto* states = dynamic_cast<const StateSeries*>(series.get());
            if (!states || !states->visible() || states->runs().empty())
                continue;
            out.any_series    = true;
            const auto   runs = states->runs();
            const double off  = states->x_offset();
            // The first band that ends inside or right of the view, and the one before.
            const auto after =
                std::ranges::partition_point(runs,
                                             [&](const StateRun& r) { return r.end + off < lo; });
            if (after != runs.end() && after->begin + off <= hi)
            {
                out = {.any_series = true, .any_in_view = true, .targets = {}};
                return;
            }
            Target     target{.series = states, .color = states->color(), .twin = a != &axes};
            double     nearest = INF;
            const auto propose = [&](double x)
            {
                double fx = 0.0, fy = 0.0;
                if (!view.fractions(x, mid, fx, fy) || outside_distance(fx, fy) >= nearest)
                    return;
                nearest   = outside_distance(fx, fy);
                target.fx = fx;
                target.fy = fy;
                target.x  = x;
                target.y  = mid;
            };
            if (after != runs.end())
                propose(after->begin + off);
            if (after != runs.begin())
                propose(std::prev(after)->end + off);
            if (std::isfinite(nearest))
                out.targets.push_back(target);
        }
    }
}

// Goes on with the searches of @p axes and of its twin.  True when @p out is
// certain: at the end, or as nothing is in view for sure.  @p done: at the end.
bool search(const Axes&                axes,
            std::vector<SeriesSearch>& searches,
            size_t&                    left,
            Result&                    out,
            bool&                      done)
{
    done = true;
    if (only_state_strips(axes))
    {
        search_strips(axes, out);
        return true;
    }
    bool   certain = true;
    size_t count   = 0;
    for (const Axes* a : {&axes, static_cast<const Axes*>(axes.twin())})
    {
        if (!a)
            continue;
        const View view(*a);
        for (const auto& series : a->series())
        {
            if (!series || !series->visible())
                continue;
            if (count == searches.size())
                searches.emplace_back();
            SeriesSearch& s = searches[count++];
            s.run(SeriesView(*series), view, left);
            if (s.in_view)
            {
                out  = {.any_series = true, .any_in_view = true, .targets = {}};
                done = true;
                return true;
            }
            done    = done && s.done;
            certain = certain && (s.done || (s.outside && s.has_data));
            if (!s.has_data)
                continue;
            out.any_series = true;
            if (std::isfinite(s.distance))
                out.targets.push_back(
                    {series.get(), series->color(), s.fx, s.fy, s.x, s.y, a != &axes});
        }
    }
    return certain;
}

// The targets of another view, or of older samples, in this view.
void follow(const Axes& axes, Result& r)
{
    std::erase_if(r.targets,
                  [&](Target& t)
                  {
                      const Series* s = t.series;
                      const Axes*   a = t.twin ? axes.twin() : &axes;
                      return !s || !s->visible() || !a || !View(*a).fractions(t.x, t.y, t.fx, t.fy);
                  });
    if (std::ranges::any_of(r.targets, [](const Target& t) { return inside(t.fx, t.fy); }))
        r = {.any_series = true, .any_in_view = true, .targets = {}};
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
    constexpr size_t          ALL = std::numeric_limits<size_t>::max();
    Result                    r;
    std::vector<SeriesSearch> searches;
    size_t                    left = ALL;
    bool                      done = false;
    search(axes, searches, left, r, done);
    if (samples_examined)
        *samples_examined = ALL - left;
    return r;
}

struct OffViewTracker::Entry
{
    std::uint64_t              axes_id = 0;   // Instance ID (0: none); never reused
    std::vector<std::uint64_t> key;
    Result                     result;
    std::vector<SeriesSearch>  searches;
    bool                       done      = false;
    std::uint64_t              last_used = 0;
};

OffViewTracker::OffViewTracker()  = default;
OffViewTracker::~OffViewTracker() = default;

void OffViewTracker::clear()
{
    entries_.clear();
}

void OffViewTracker::begin_frame()
{
    left_       = FRAME_SAMPLES;
    unfinished_ = false;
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
            entries_.erase(std::ranges::min_element(entries_, {}, &Entry::last_used));
        entries_.push_back({});
        entry          = &entries_.back();
        entry->axes_id = axes.instance_id();
    }
    entry->last_used = use_counter_;
    if (entry->key != key)
    {
        entry->key  = std::move(key);
        entry->done = false;
        entry->searches.clear();
        ++recomputes_;
    }
    if (entry->done)
        return entry->result;

    // Each axes gets on, also after others that start over in every frame.
    left_             = std::max(left_, FRAME_SAMPLES / 8);
    const size_t left = left_;
    Result       found;
    if (search(axes, entry->searches, left_, found, entry->done))
        entry->result = std::move(found);
    else
        follow(axes, entry->result);
    last_samples_ = left - left_;
    if (entry->done)
        entry->searches.clear();
    else
        unfinished_ = true;
    return entry->result;
}

}   // namespace spectra::offview
