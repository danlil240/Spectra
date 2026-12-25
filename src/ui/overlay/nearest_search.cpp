#include "nearest_search.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>
#include <system_error>
#include <utility>

#include "core/figure_layout.hpp"
#include "core/stored_samples.hpp"
#include "series_probe.hpp"

namespace spectra
{

namespace
{

constexpr std::size_t BLOCK = 1024;   // samples of one box

bool contains(const Rect& r, float x, float y)
{
    return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

// A line, scatter, stems or contour lines; nothing for another type.
NearestSource source_of(const Series& series)
{
    NearestSource s;
    s.series          = &series;
    s.id              = series.instance_id();
    s.x_offset        = series.x_offset();
    s.y_offset        = series.y_offset();
    std::size_t count = 0;
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
    {
        s.x        = x_samples(*line);
        s.y        = y_samples(*line);
        s.sorted   = line->x_is_sorted();
        s.segments = line->line_style() != LineStyle::None;
        s.endless  = endless_axis(*line);
        s.vertices = s.endless == Endless::No;
        count      = line->point_count();
    }
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
    {
        s.x      = x_samples(*scatter);
        s.y      = y_samples(*scatter);
        s.sorted = scatter->x_is_sorted();
        count    = scatter->point_count();
    }
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&series))
    {
        s.x        = detail::StoredSamples::x(*chunked);
        s.y        = detail::StoredSamples::y(*chunked);
        s.sorted   = chunked->x_is_sorted();
        s.segments = chunked->line_style() != LineStyle::None;
        count      = chunked->point_count();
    }
    else if (const auto* stem = dynamic_cast<const StemSeries*>(&series))
    {
        // Stem heads are the samples.
        s.x   = stem->stem_x();
        s.y   = stem->stem_y();
        count = std::min(s.x.size(), s.y.size());
    }
    else if (const auto* contour = dynamic_cast<const ContourSeries*>(&series))
    {
        s.x = contour->x_data();
        s.y = contour->y_data();
        s.x_offset += contour->x_origin();
        s.y_offset += contour->y_origin();
        s.vertices = false;
        s.segments = true;
        count      = std::min(s.x.size(), s.y.size());
    }
    if (count == 0)
        return {};
    s.x              = s.x.first(count);
    s.y              = s.y.first(count);
    const auto place = detail::StoredSamples::position(series);
    s.edition        = place.edition;
    s.first          = place.first;
    return s;
}

// Makes a source independent of its series, which must be alive.
void keep_samples(NearestSource& s)
{
    const auto columns = [&](const auto& of)
    {
        const std::size_t count = s.x.size();
        auto              copy =
            std::make_shared<detail::StoredSamples::Columns>(detail::StoredSamples::columns(of));
        s.x    = data::SampleView(copy->first).first(count);
        s.y    = data::SampleView(copy->second).first(count);
        s.keep = std::move(copy);
    };
    if (const auto* line = dynamic_cast<const LineSeries*>(s.series))
        columns(*line);
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(s.series))
        columns(*scatter);
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(s.series))
        columns(*chunked);
    else
        s.keep = detail::StoredSamples::share(*s.series);
}

template <typename... Ts>
void add_bits(std::vector<std::uint64_t>& key, Ts... values)
{
    // As bits, so that NaN equals itself.
    const auto bits = [](auto v) -> std::uint64_t
    {
        if constexpr (std::is_floating_point_v<decltype(v)>)
            return std::bit_cast<std::uint64_t>(static_cast<double>(v));
        else
            return static_cast<std::uint64_t>(v);
    };
    (key.push_back(bits(values)), ...);
}

void add_view(NearestQuery& q, const AxesBase& axes)
{
    const Rect& vp = axes.viewport();
    add_bits(q.view, axes.instance_id(), vp.x, vp.y, vp.w, vp.h);
}

void add_series(NearestQuery& q, const AxesBase& axes)
{
    add_bits(q.data, axes.instance_id(), axes.series().size());
    for (const auto& s : axes.series())
        if (s)
            add_bits(q.data, s->instance_id(), s->change_generation(), s->visible());
}

void add_axes(NearestQuery& q, const Axes& axes)
{
    const AxisLimits xl = axes.x_limits();
    const AxisLimits yl = axes.y_limits();
    add_view(q, axes);
    add_bits(q.view, xl.min, xl.max, yl.min, yl.max);
    add_bits(q.view, static_cast<int>(axes.xscale()), static_cast<int>(axes.yscale()));
    add_series(q, axes);
}

void add_sources(NearestAxes& to, const Axes& axes)
{
    for (std::size_t i = 0; i < axes.series().size(); ++i)
    {
        const auto& series = axes.series()[i];
        if (!series || !series->visible())
            continue;
        NearestSource source = source_of(*series);
        if (source.x.empty())
            continue;
        source.series_index = static_cast<int>(i);
        to.sources.push_back(std::move(source));
    }
}

// The search in the 2D axes of a query.
class SampleSearch
{
   public:
    SampleSearch(const NearestQuery& query,
                 SampleBoxCache&     boxes,
                 SearchEffort&       effort,
                 NearestFound&       out)
        : cx_(query.x), cy_(query.y), snap_px_(query.snap_px), snap2_(snap_px_ * snap_px_),
          boxes_(boxes), effort_(effort), out_(out)
    {
        out_.segment.distance2 = std::nextafter(snap2_, 2.0f * snap2_ + 1.0f);
    }

    bool search(const NearestAxes& axes)
    {
        axes_              = &axes;
        const Rect& vp     = axes.map.viewport();
        const auto  data_x = [&](double px)
        {
            const double x = axes.map.to_data_x(px);
            return std::isnan(x) ? -SampleBox::INF : x;
        };
        cursor_x_      = data_x(cx_);
        window_        = vp.w > 0.0f;
        const double a = data_x(static_cast<double>(cx_) - snap_px_);
        const double b = data_x(static_cast<double>(cx_) + snap_px_);
        window_lo_     = std::min(a, b);
        window_hi_     = std::max(a, b);
        return std::ranges::all_of(axes.sources, [&](const NearestSource& s) { return search(s); });
    }

   private:
    bool search(const NearestSource& s)
    {
        std::size_t begin = 0;
        std::size_t end   = s.x.size();
        // Of sorted samples only the ones around the snap window can be hit, and
        // one more on either side: for a segment that crosses it, and so that
        // the nearest one is known when it is farther away.
        if (s.sorted && end > 64 && window_)
        {
            const auto r =
                probe::sorted_window(s.x, window_lo_ - s.x_offset, window_hi_ - s.x_offset);
            begin = r.begin;
            end   = r.end;
        }
        const AxisMapping& map = axes_->map;
        const std::size_t  cost =
            (s.segments ? 3 : 1)
            * (is_log_scale(map.xscale()) || is_log_scale(map.yscale()) ? 3 : 1);
        if (end - begin < 16 * BLOCK)
        {
            if (!effort_.take((end - begin) * cost / 2 + 1))
                return false;
            scan(s, begin, end);
            return true;
        }

        // Many: only the blocks near the pointer.  `skip` samples of the first
        // block are gone; positions below count them.
        const std::size_t skip  = s.first % BLOCK;
        const std::size_t total = skip + s.x.size();
        const auto        all =
            boxes_.of(s.id, s.edition).blocks(s.first / BLOCK, (total + BLOCK - 1) / BLOCK);
        const std::size_t b0 = (skip + begin) / BLOCK;
        const std::size_t b1 = (skip + end - 1) / BLOCK + 1;
        if (!effort_.take((b1 - b0) * 2 * cost))
            return false;
        distance_.resize(b1 - b0);
        for (std::size_t b = b0; b < b1; ++b)
        {
            // With the first sample of the next block: the line between them is
            // in it.
            const std::size_t box_end = std::min(total, (b + 1) * BLOCK + 1);
            if (all[b].end != box_end - b * BLOCK)
            {
                if (!effort_.build(BLOCK / 4))
                    return false;
                all[b]     = box(s, std::max(b * BLOCK, skip) - skip, box_end - skip);
                all[b].end = box_end - b * BLOCK;
            }
            distance_[b - b0] = distance2_to_box(map, all[b], s.x_offset, s.y_offset, cx_, cy_);
        }
        const auto useful = [&](std::size_t b)
        {
            const double d = distance_[b - b0];
            return (s.vertices && d < out_.vertex.distance2)
                   || (s.segments && d <= snap2_ && d < out_.segment.distance2);
        };
        const auto scan_block = [&](std::size_t b)
        {
            if (!effort_.take(BLOCK * cost / 2))
                return false;
            const std::size_t from = std::max(b * BLOCK, skip + begin) - skip;
            const std::size_t to   = std::min((b + 1) * BLOCK + 1, skip + end) - skip;
            scan(s, from, to);
            return true;
        };
        // The nearest block first, then what is left of them, nearest first: then
        // few are scanned.  Of sorted samples many blocks contain the pointer:
        // there from the pointer outwards.
        const std::size_t at =
            s.sorted ? std::clamp(s.x.lower_bound(cursor_x_ - s.x_offset), begin, end - 1) : 0;
        const std::size_t middle = (skip + at) / BLOCK;
        const auto        before = [&](std::size_t a, std::size_t b)
        {
            const auto off = [&](std::size_t k) { return k > middle ? k - middle : middle - k; };
            return distance_[a - b0] != distance_[b - b0] ? distance_[a - b0] < distance_[b - b0]
                                                          : off(a) < off(b);
        };
        order_.clear();
        for (std::size_t b = b0; b < b1; ++b)
            order_.push_back(b);
        const auto first = std::ranges::min_element(order_, before);
        if (!useful(*first))
            return true;
        if (!scan_block(*first))
            return false;
        order_.erase(first);
        std::erase_if(order_, [&](std::size_t b) { return !useful(b); });
        if (!effort_.take(order_.size() * 2))
            return false;
        std::ranges::sort(order_, before);
        for (const std::size_t b : order_)
        {
            // So many sorted samples lie on top of each other: one on the same
            // pixel is as good as another.
            constexpr float SAME_PIXEL2 = 0.25f;
            if (s.sorted && s.vertices && out_.vertex.distance2 <= SAME_PIXEL2)
                return true;
            if (useful(b) && !scan_block(b))
                return false;
        }
        return true;
    }

    // At most BLOCK + 1 samples.
    static SampleBox box(const NearestSource& s, std::size_t begin, std::size_t end)
    {
        constexpr double INF = SampleBox::INF;
        double           x[BLOCK + 1];
        double           y[BLOCK + 1];
        const auto       read = [&](const data::SampleView& from, double* to)
        {
            from.for_each_run(begin,
                              end,
                              [&](auto run, std::size_t at)
                              { std::copy(run.begin(), run.end(), to + (at - begin)); });
        };
        read(s.x, x);
        read(s.y, y);
        // A gap of a line can be hit at any height.
        const bool        gaps = s.vertices && s.segments;
        const double      top  = gaps ? INF : -INF;
        const std::size_t n    = end - begin;
        double            x0 = INF, x1 = -INF, y0 = INF, y1 = -INF;
        for (std::size_t i = 0; i < n; ++i)
        {
            const bool   has_x = std::abs(x[i]) < INF;   // finite
            const bool   has_y = std::abs(y[i]) < INF;
            const bool   used  = has_x && (has_y || gaps);
            const double lo_x  = used ? x[i] : INF;
            const double hi_x  = used ? x[i] : -INF;
            const double lo_y  = has_y ? y[i] : -top;
            const double hi_y  = has_y ? y[i] : top;
            x0                 = lo_x < x0 ? lo_x : x0;
            x1                 = hi_x > x1 ? hi_x : x1;
            y0                 = used && lo_y < y0 ? lo_y : y0;
            y1                 = used && hi_y > y1 ? hi_y : y1;
        }
        SampleBox out;
        out.lo = {x0, y0, 0.0};
        out.hi = {x1, y1, 0.0};
        return out;
    }

    // Only what is drawn inside the plot area can be read: a sample just past the
    // edge (above or below the Y range, say) is not on screen.
    bool in_view(float px, float py) const
    {
        constexpr float tol = 0.5f;
        const Rect&     vp  = axes_->map.viewport();
        return px >= vp.x - tol && px <= vp.x + vp.w + tol && py >= vp.y - tol
               && py <= vp.y + vp.h + tol;
    }

    NearestHit& set(NearestHit& hit, const NearestSource& s, std::size_t index, float dist2) const
    {
        hit              = {};
        hit.found        = true;
        hit.axes         = axes_->index;
        hit.series_index = s.series_index;
        hit.contour      = !s.vertices && s.endless == Endless::No;
        hit.point_index  = index;
        hit.distance2    = dist2;
        return hit;
    }

    // Samples [begin, end) and the segments between them.
    void scan(const NearestSource& s, std::size_t begin, std::size_t end)
    {
        const AxisMapping& map = axes_->map;
        // A line without ends goes from one side of the plot to the other.
        const Rect&  vp   = map.viewport();
        const double left = vp.x, right = left + vp.w, top = vp.y, bottom = top + vp.h;
        out_.samples_examined += end - begin;
        bool   prev = false;   // the sample before can be drawn, at:
        float  px = 0.0f, py = 0.0f;
        double prev_x = 0.0, prev_y = 0.0;
        for (std::size_t i = begin; i < end; ++i)
        {
            // Projected in axis space, exactly like the renderer: the sample found
            // is the one drawn under the pointer.
            const double x     = s.endless == Endless::AlongX ? map.to_data_x(i == 0 ? left : right)
                                                              : s.x[i] + s.x_offset;
            const double y     = s.endless == Endless::AlongY ? map.to_data_y(i == 0 ? top : bottom)
                                                              : s.y[i] + s.y_offset;
            const bool   has_x = std::isfinite(x) && map.x_drawable(x);
            const bool   drawn = has_x && std::isfinite(y) && map.y_drawable(y);
            const float  sx    = has_x ? static_cast<float>(map.to_screen_x(x)) : 0.0f;
            const float  sy    = drawn ? static_cast<float>(map.to_screen_y(y)) : 0.0f;
            if (has_x && !std::isfinite(y) && s.vertices && s.segments)
            {
                const float dx = sx - cx_;
                if (std::abs(dx) <= snap_px_ && dx * dx < out_.gap.distance2)
                {
                    NearestHit& hit = set(out_.gap, s, i, dx * dx);
                    hit.data_x      = x;
                    hit.data_y      = y;
                    hit.screen_x    = sx;
                    hit.screen_y    = cy_;
                }
            }
            if (drawn && s.vertices)
            {
                const float dx    = cx_ - sx;
                const float dy    = cy_ - sy;
                const float dist2 = dx * dx + dy * dy;
                if (dist2 < out_.vertex.distance2 && in_view(sx, sy))
                {
                    NearestHit& hit = set(out_.vertex, s, i, dist2);
                    hit.data_x      = x;
                    hit.data_y      = y;
                    hit.screen_x    = sx;
                    hit.screen_y    = sy;
                }
            }
            if (drawn && prev && s.segments)
                segment(s, i, px, py, sx, sy, prev_x, prev_y, x, y);
            prev   = drawn;
            px     = sx;
            py     = sy;
            prev_x = x;
            prev_y = y;
        }
    }

    // Between sample index - 1 (a) and sample index (b).
    void segment(const NearestSource& s,
                 std::size_t          index,
                 float                ax,
                 float                ay,
                 float                bx,
                 float                by,
                 double               a_x,
                 double               a_y,
                 double               b_x,
                 double               b_y)
    {
        const auto c = probe::closest_on_segment(ax, ay, bx, by, cx_, cy_);
        if (!(c.dist2 < out_.segment.distance2 && c.dist2 <= snap2_))
            return;
        const auto sx = static_cast<float>(ax + c.t * (bx - ax));
        const auto sy = static_cast<float>(ay + c.t * (by - ay));
        if (!in_view(sx, sy))
            return;
        NearestHit& hit =
            set(out_.segment, s, c.t < 0.5 ? index - 1 : index, static_cast<float>(c.dist2));
        hit.screen_x = sx;
        hit.screen_y = sy;
        if (c.t <= 0.0 || c.t >= 1.0)
        {
            hit.data_x = c.t <= 0.0 ? a_x : b_x;
            hit.data_y = c.t <= 0.0 ? a_y : b_y;
        }
        else
        {
            // Interpolated in axis space (what the renderer draws).
            hit.data_x = axes_->map.to_data_x(sx);
            hit.data_y = axes_->map.to_data_y(sy);
        }
        if (b_x != a_x)
        {
            hit.dy_dx       = static_cast<float>((b_y - a_y) / (b_x - a_x));
            hit.dy_dx_valid = !hit.contour;
        }
    }

    const NearestAxes*       axes_ = nullptr;
    float                    cx_;
    float                    cy_;
    float                    snap_px_;
    float                    snap2_;
    double                   cursor_x_  = 0.0;   // in data units
    bool                     window_    = false;
    double                   window_lo_ = 0.0;
    double                   window_hi_ = 0.0;
    SampleBoxCache&          boxes_;
    SearchEffort&            effort_;
    NearestFound&            out_;
    std::vector<double>      distance_;   // of the blocks of one series
    std::vector<std::size_t> order_;
};

}   // namespace

NearestQuery make_nearest_query(const Figure&               figure,
                                float                       x,
                                float                       y,
                                float                       snap_px,
                                std::vector<ShapeVertices>* shapes)
{
    NearestQuery q;
    q.x       = x;
    q.y       = y;
    q.snap_px = snap_px;
    add_bits(q.view, figure.instance_id(), snap_px);

    // A twinx() twin (right Y axis) shares its host's plot area: its series are
    // searched on its own y scale.
    const std::vector<Axes*> all = axes_with_twins(figure);
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        const Axes& axes = *all[i];
        add_axes(q, axes);
        if (!contains(axes.viewport(), x, y))
            continue;
        NearestAxes& out = q.axes.emplace_back();
        out.index        = i;
        out.map          = AxisMapping(axes);
        add_sources(out, axes);
    }

    for (std::size_t i = 0; i < figure.all_axes().size(); ++i)
    {
        const auto* axes = dynamic_cast<const Axes3D*>(figure.all_axes()[i].get());
        if (!axes)
            continue;
        const Pick3DView view(*axes, x, y);
        add_view(q, *axes);
        for (const float m : view.mvp.m)
            add_bits(q.view, m);
        add_bits(q.view, view.origin.x, view.origin.y, view.origin.z);
        for (const AxisLimits& l : view.limits)
            add_bits(q.view, l.min, l.max);
        add_series(q, *axes);
        if (view.inside)
            q.axes3d.push_back({i, view, pick_3d_sources(*axes, shapes)});
    }
    return q;
}

NearestQuery make_nearest_query(const Axes&   axes,
                                float         x,
                                float         y,
                                float         snap_px,
                                const Series* only)
{
    NearestQuery q;
    q.x       = x;
    q.y       = y;
    q.snap_px = snap_px;
    add_bits(q.view, snap_px, only ? only->instance_id() : 0);
    const auto add = [&](const Axes& side)
    {
        add_axes(q, side);
        NearestAxes& out = q.axes.emplace_back();
        out.index        = q.axes.size() - 1;
        out.map          = AxisMapping(side);
        add_sources(out, side);
        std::erase_if(out.sources,
                      [&](const NearestSource& s)
                      {
                          return only ? s.series != only
                                      : dynamic_cast<const LineSeries*>(s.series) == nullptr
                                            && dynamic_cast<const ScatterSeries*>(s.series)
                                                   == nullptr;
                      });
        for (NearestSource& s : out.sources)
        {
            s.segments = false;
            s.sorted   = s.sorted && !only;
        }
    };
    add(axes);
    if (axes.twin() && !only)
        add(*axes.twin());
    return q;
}

bool search_nearest(const NearestQuery& query,
                    SampleBoxCache&     boxes,
                    SearchEffort&       effort,
                    NearestFound&       out)
{
    out = {};
    boxes.begin_search();
    SampleSearch search(query, boxes, effort, out);
    if (!std::ranges::all_of(query.axes, [&](const NearestAxes& a) { return search.search(a); }))
        return false;
    for (const NearestAxes3D& a : query.axes3d)
        if (!pick_3d(a.view, a.sources, boxes, effort, out.picks.emplace_back()))
            return false;
    boxes.drop_unused();
    return true;
}

// ─── NearestSearch ───────────────────────────────────────────────────────────

void NearestSearch::Job::run()
{
    SearchEffort effort(stop);
    done = search_nearest(query, boxes, effort, found);
    used = effort.used();
    finished.store(true, std::memory_order_release);
}

void NearestSearch::collect()
{
    if (job_->thread.joinable())
        job_->thread.join();
    const std::unique_ptr<Job> job = std::move(job_);
    boxes_.merge(std::move(job->boxes));
    if (!job->done)
        return;
    // With the boxes made, this thread may be fast enough from now on.
    if (job->used <= effort_)
        long_view_.clear();
    answer(std::move(job->query), std::move(job->found));
}

void NearestSearch::cancel()
{
    changing_ = false;
    if (!job_)
        return;
    job_->stop.store(true, std::memory_order_relaxed);
    collect();
}

const NearestFound* NearestSearch::answer(NearestQuery&& query, NearestFound&& found)
{
    known_ = true;
    query_ = std::move(query);
    found_ = std::move(found);
    // Only the key is needed from here on.
    query_.axes.clear();
    query_.axes3d.clear();
    ++answers_;
    return &found_;
}

bool NearestSearch::start(NearestQuery& query)
{
    for (NearestAxes& a : query.axes)
        for (NearestSource& s : a.sources)
            keep_samples(s);
    for (NearestAxes3D& a : query.axes3d)
        for (Pick3DSource& s : a.sources)
            keep_samples(s);
    job_        = std::make_unique<Job>();
    job_->query = std::move(query);
    job_->boxes = std::move(boxes_);
    boxes_      = {};
    try
    {
        job_->thread = std::thread(
            [job = job_.get(), wake = wake_]()
            {
                job->run();
                wake();
            });
    }
    catch (const std::system_error&)
    {
        // No thread to be had: here, then.
        job_->run();
        return true;
    }
    return false;
}

const NearestFound* NearestSearch::find(NearestQuery query, bool now)
{
    const bool changing = std::exchange(last_data_, query.data) != query.data;
    changing_           = false;
    if (job_)
    {
        // The running one is of no use for another place, view or data.
        if (!job_->query.same(query))
            job_->stop.store(true, std::memory_order_relaxed);
        if (!now && !job_->finished.load(std::memory_order_acquire))
            return nullptr;
        collect();
    }
    if (known_ && query_.same(query))
        return &found_;

    std::vector<std::uint64_t> view = query.view;
    view.insert(view.end(), query.data.begin(), query.data.end());
    NearestFound found;
    if (now || !wake_ || view != long_view_)
    {
        SearchEffort effort = now || !wake_ ? SearchEffort() : SearchEffort(effort_);
        if (search_nearest(query, boxes_, effort, found))
            return answer(std::move(query), std::move(found));
    }
    long_view_ = std::move(view);
    // While samples come in, a result would be late and the copies cost time:
    // wait for a frame without a change.
    changing_ = changing;
    if (changing_ || !start(query))
        return nullptr;
    collect();
    return &found_;
}

}   // namespace spectra
