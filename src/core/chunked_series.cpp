#include <spectra/chunked_series.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include "core/data_origin.hpp"
#include "core/stored_samples.hpp"
#include "data/block_bounds.hpp"
#include "data/column.hpp"
#include "data/line_breaks.hpp"
#include "data/mapped_file.hpp"
#include "data/minmax_levels.hpp"

namespace spectra
{

struct ChunkedLineSeries::Impl
{
    data::Column x;
    data::Column y;

    // Derived from the columns; each catches up when it is asked.
    data::MinMaxLevels levels;   // of y, while lod_enabled
    data::LineBreaks   breaks;
    data::BlockBounds  x_bounds;
    data::BlockBounds  y_bounds;

    bool        lod_enabled        = true;
    std::size_t memory_budget      = 0;   // 0 = unlimited
    float       line_width         = 2.0f;
    std::size_t max_visible_points = 65536;
    float       prefetch_margin    = 0.1f;
    QueryStats  last_stats;
    double      picked_x = 0.0;   // origins append_f64() picked, 0 = none
    double      picked_y = 0.0;

    std::uint64_t ascends_from = 0;   // stream index: from there to sorted_to x is sorted
    std::size_t   sorted_to    = 0;
    std::uint64_t edition      = 0;   // of the samples; they are only replaced by clear()

    void clear()
    {
        ++edition;
        x.clear();
        y.clear();
        levels.clear();
        breaks.clear();
        x_bounds.clear();
        y_bounds.clear();
        ascends_from = 0;
        sorted_to    = 0;
    }

    std::size_t erase_front(std::size_t count)
    {
        count = x.erase_front(count);
        y.erase_front(count);
        sorted_to -= std::min(sorted_to, count);
        return count;
    }

    // Looks at the samples that came since the last time.
    bool sorted()
    {
        constexpr double LOWEST = -std::numeric_limits<double>::infinity();
        double           last   = sorted_to > 0 ? x[sorted_to - 1] : LOWEST;
        x.for_each_run(sorted_to,
                       x.size(),
                       [&](auto run, std::size_t at)
                       {
                           for (std::size_t i = 0; i < run.size(); ++i)
                           {
                               const double v = run[i];
                               if (v >= last || (std::isnan(last) && !std::isnan(v)))
                               {
                                   last = v;
                                   continue;
                               }
                               ascends_from = x.first_index() + at + i + (std::isnan(v) ? 1 : 0);
                               last         = v;
                           }
                       });
        sorted_to = x.size();
        return x.first_index() >= ascends_from;
    }

    // First point in [from, size) for which `before` is false.
    template <typename Before>
    std::size_t partition(std::size_t from, Before&& before) const
    {
        std::size_t lo = from;
        std::size_t hi = x.size();
        while (lo < hi)
        {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (before(x[mid]))
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    }

    // Points of [lo, hi), which are `width` wide in x, to draw with a budget;
    // `ends` keeps lo and hi - 1.
    std::vector<std::size_t> select(std::size_t lo,
                                    std::size_t hi,
                                    double      width,
                                    std::size_t max,
                                    bool        ends);
};

std::vector<std::size_t> ChunkedLineSeries::Impl::select(std::size_t lo,
                                                         std::size_t hi,
                                                         double      width,
                                                         std::size_t max,
                                                         bool        ends)
{
    std::vector<std::size_t> out;
    last_stats                 = {};
    last_stats.points_in_range = hi - lo;
    if (hi - lo <= max)
    {
        out.resize(hi - lo);
        for (std::size_t i = lo; i < hi; ++i)
            out[i - lo] = i;
        last_stats.points_returned = out.size();
        return out;
    }

    if (lod_enabled)
        levels.update(y);
    breaks.update(x, y);

    // Buckets of 2^shift points, two points each, aligned to the stream index:
    // they stay the same points while data is appended and the view moves.
    const std::uint64_t base    = y.first_index();
    const std::uint64_t begin   = base + lo;
    const std::uint64_t end     = base + hi;
    const std::size_t   budget  = ends ? max - std::min<std::size_t>(max, 2) : max;
    unsigned            shift   = 1;
    const auto          buckets = [&] { return ((end - 1) >> shift) - (begin >> shift) + 1; };
    while (buckets() > 1 && 2 * buckets() > budget)
        ++shift;
    // Breaks of the line that are wide enough to see at this resolution.
    // Narrower ones are samples missing here and there: drawing those would
    // tear the line apart in every bucket.
    const auto visible_breaks = [&]
    { return breaks.wider_than(width / static_cast<double>(buckets()), begin, end, buckets()); };
    std::vector<std::uint64_t> wide = visible_breaks();
    while (buckets() > 1 && 2 * buckets() + wide.size() > budget)
    {
        ++shift;
        wide = visible_breaks();
    }

    out.reserve(2 * buckets() + wide.size() + 2);
    if (ends)
        out.push_back(lo);
    const auto add = [&](std::uint64_t i)
    {
        const auto at = static_cast<std::size_t>(i - base);
        if (out.empty() || out.back() != at)
            out.push_back(at);
    };
    auto       next_break = wide.begin();
    const auto add_sample = [&](std::uint64_t i)
    {
        while (next_break != wide.end() && *next_break < i)
            add(*next_break++);
        add(i);
    };
    for (std::uint64_t b = begin >> shift; b <= (end - 1) >> shift; ++b)
    {
        const data::MinMax m =
            levels.find(y, std::max(begin, b << shift), std::min(end, (b + 1) << shift));
        add_sample(std::min(m.lo, m.hi));
        add_sample(std::max(m.lo, m.hi));
    }
    if (ends)
        add_sample(end - 1);

    if (levels.level_count() > 0 && shift >= data::MinMaxLevels::FIRST_SHIFT)
    {
        last_stats.lod_level_used = shift - data::MinMaxLevels::FIRST_SHIFT + 1;
        last_stats.cache_hit      = true;
    }
    last_stats.points_returned = out.size();
    return out;
}

ChunkedLineSeries::ChunkedLineSeries() : impl_(std::make_unique<Impl>()) {}

ChunkedLineSeries::~ChunkedLineSeries() = default;

// ── Data ingestion ──

// Before float data replaces the samples: it is not relative to an origin that
// an append picked.  Offsets the program set stay.
void ChunkedLineSeries::drop_picked_origin()
{
    if (impl_->picked_x != 0.0 && x_offset_ == impl_->picked_x)
        x_offset_ = 0.0;
    if (impl_->picked_y != 0.0 && y_offset_ == impl_->picked_y)
        y_offset_ = 0.0;
    impl_->picked_x = 0.0;
    impl_->picked_y = 0.0;
}

// New data comes in place of all samples.
void ChunkedLineSeries::data_replaced()
{
    drop_picked_origin();
    impl_->clear();
    dirty_ = true;
}

ChunkedLineSeries& ChunkedLineSeries::set_data(std::span<const float> x, std::span<const float> y)
{
    assert(x.size() == y.size());
    data_replaced();
    impl_->x.append(x);
    impl_->y.append(y);
    impl_->sorted();   // now, not when the pointer moves over it
    return *this;
}

ChunkedLineSeries& ChunkedLineSeries::load_binary(const std::string& path,
                                                  std::size_t        offset_bytes,
                                                  std::size_t        count)
{
    data::MappedFile file(path);
    if (!file.is_open())
        return *this;

    std::size_t avail_bytes = (file.size() > offset_bytes) ? file.size() - offset_bytes : 0;
    std::size_t avail_pairs = avail_bytes / (2 * sizeof(float));
    if (count == 0 || count > avail_pairs)
        count = avail_pairs;

    if (count == 0)
        return *this;

    // Use the zero-copy span when the offset is float-aligned; otherwise copy
    // the bytes out (reading through a misaligned float* is UB).
    std::vector<float>     unaligned_copy;
    std::span<const float> interleaved = file.subspan_float(offset_bytes, count * 2);
    if (interleaved.size() < count * 2)
    {
        unaligned_copy = file.copy_floats(offset_bytes, count * 2);
        interleaved    = unaligned_copy;
    }
    if (interleaved.size() < count * 2)
        return *this;

    data_replaced();

    // De-interleave
    for (std::size_t i = 0; i < count; ++i)
    {
        impl_->x.push_back(interleaved[i * 2]);
        impl_->y.push_back(interleaved[i * 2 + 1]);
    }
    impl_->sorted();

    return *this;
}

ChunkedLineSeries& ChunkedLineSeries::load_binary_columns(const std::string& path,
                                                          std::size_t        x_offset_bytes,
                                                          std::size_t        y_offset_bytes,
                                                          std::size_t        count)
{
    data::MappedFile file(path);
    if (!file.is_open())
        return *this;

    // Fall back to copying when an offset is not float-aligned (a misaligned
    // float* read is UB).
    std::vector<float>     x_copy;
    std::vector<float>     y_copy;
    std::span<const float> x_span = file.subspan_float(x_offset_bytes, count);
    std::span<const float> y_span = file.subspan_float(y_offset_bytes, count);
    if (x_span.empty())
    {
        x_copy = file.copy_floats(x_offset_bytes, count);
        x_span = x_copy;
    }
    if (y_span.empty())
    {
        y_copy = file.copy_floats(y_offset_bytes, count);
        y_span = y_copy;
    }

    std::size_t actual = std::min(x_span.size(), y_span.size());
    if (actual == 0)
        return *this;

    data_replaced();
    impl_->x.append(x_span.subspan(0, actual));
    impl_->y.append(y_span.subspan(0, actual));
    impl_->sorted();

    return *this;
}

void ChunkedLineSeries::data_appended()
{
    dirty_ = true;
    impl_->sorted();
    enforce_memory_budget();
}

void ChunkedLineSeries::append(float x, float y)
{
    impl_->x.push_back(x);
    impl_->y.push_back(y);
    data_appended();
}

void ChunkedLineSeries::push_absolute(double x, double y)
{
    const double xoff = x_offset_;
    const double yoff = y_offset_;
    detail::pick_stream_origins(x,
                                y,
                                impl_->x.has_values(),
                                impl_->y.has_values(),
                                x_offset_,
                                y_offset_);
    if (x_offset_ != xoff)
        impl_->picked_x = x_offset_;
    if (y_offset_ != yoff)
        impl_->picked_y = y_offset_;
    impl_->x.push_back(x - x_offset_);
    impl_->y.push_back(y - y_offset_);
}

void ChunkedLineSeries::append_f64(double x, double y)
{
    push_absolute(x, y);
    data_appended();
}

void ChunkedLineSeries::append_batch(std::span<const float> x, std::span<const float> y)
{
    assert(x.size() == y.size());
    impl_->x.append(x);
    impl_->y.append(y);
    data_appended();
}

void ChunkedLineSeries::append_batch(std::span<const double> x, std::span<const double> y)
{
    assert(x.size() == y.size());
    for (std::size_t i = 0; i < x.size(); ++i)
        push_absolute(x[i], y[i]);
    data_appended();
}

void detail::StoredSamples::append(ChunkedLineSeries& s, const Values& x, const Values& y)
{
    const auto add = [](data::Column& column, const Values& v)
    {
        if (v.doubles.empty())
            column.append(v.floats);
        else
            column.append(v.doubles);
    };
    add(s.impl_->x, x);
    add(s.impl_->y, y);
    s.data_appended();
}

detail::StoredSamples::Columns detail::StoredSamples::columns(const ChunkedLineSeries& s)
{
    return {s.impl_->x, s.impl_->y};
}

StreamPosition detail::StoredSamples::position(const ChunkedLineSeries& s)
{
    return {s.impl_->edition, s.impl_->x.first_index()};
}

data::SampleView detail::StoredSamples::x(const ChunkedLineSeries& s)
{
    return s.impl_->x;
}

data::SampleView detail::StoredSamples::y(const ChunkedLineSeries& s)
{
    return s.impl_->y;
}

data::Bounds detail::StoredSamples::x_bounds(const ChunkedLineSeries& s,
                                             std::size_t              lo,
                                             std::size_t              hi)
{
    return s.impl_->x_bounds.range(s.impl_->x, s.x_offset_, lo, hi);
}

data::Bounds detail::StoredSamples::y_bounds(const ChunkedLineSeries& s,
                                             std::size_t              lo,
                                             std::size_t              hi)
{
    return s.impl_->y_bounds.range(s.impl_->y, s.y_offset_, lo, hi);
}

std::size_t ChunkedLineSeries::erase_before(float x_threshold)
{
    return erase_first(lower_index(x_threshold));
}

std::size_t ChunkedLineSeries::erase_before_f64(double x_threshold)
{
    return erase_first(lower_index(x_threshold - x_offset_));
}

std::size_t ChunkedLineSeries::erase_first(std::size_t count)
{
    if (count == 0)
        return 0;
    impl_->erase_front(count);
    dirty_ = true;
    return count;
}

// ── Configuration ──

ChunkedLineSeries& ChunkedLineSeries::enable_lod(bool enable)
{
    impl_->lod_enabled = enable;
    if (!enable)
        impl_->levels.clear();
    return *this;
}

bool ChunkedLineSeries::lod_enabled() const
{
    return impl_->lod_enabled;
}

ChunkedLineSeries& ChunkedLineSeries::set_memory_budget(std::size_t bytes)
{
    impl_->memory_budget = bytes;
    enforce_memory_budget();
    return *this;
}

std::size_t ChunkedLineSeries::memory_budget() const
{
    return impl_->memory_budget;
}

ChunkedLineSeries& ChunkedLineSeries::set_chunk_size(std::size_t size)
{
    if (size == 0)
        size = data::Column::DEFAULT_CHUNK_SIZE;
    impl_->x.set_chunk_size(size);
    impl_->y.set_chunk_size(size);
    return *this;
}

std::size_t ChunkedLineSeries::chunk_size() const
{
    return impl_->x.chunk_size();
}

ChunkedLineSeries& ChunkedLineSeries::width(float w)
{
    impl_->line_width = w;
    dirty_.restyle();
    return *this;
}

float ChunkedLineSeries::width() const
{
    return impl_->line_width;
}

// ── Data access ──

std::size_t ChunkedLineSeries::point_count() const
{
    return impl_->x.size();
}

std::size_t ChunkedLineSeries::memory_bytes() const
{
    return impl_->x.memory_bytes() + impl_->y.memory_bytes() + impl_->levels.memory_bytes()
           + impl_->breaks.memory_bytes();
}

ChunkedLineSeries::DataBounds ChunkedLineSeries::data_bounds() const
{
    const data::Bounds& x = impl_->x_bounds.update(impl_->x, x_offset_);
    const data::Bounds& y = impl_->y_bounds.update(impl_->y, y_offset_);
    return {.has_x          = x.has,
            .has_y          = y.has,
            .x_min          = x.min,
            .x_max          = x.max,
            .y_min          = y.min,
            .y_max          = y.max,
            .has_x_positive = x.has_positive,
            .has_y_positive = y.has_positive,
            .x_min_positive = x.min_positive,
            .y_min_positive = y.min_positive};
}

std::size_t ChunkedLineSeries::storage_chunk_count() const
{
    return impl_->x.chunk_count();
}

ChunkedLineSeries::ChunkView ChunkedLineSeries::x_chunk(std::size_t index) const
{
    const auto c = impl_->x.chunk(index);
    return {c.floats, c.doubles};
}

ChunkedLineSeries::ChunkView ChunkedLineSeries::y_chunk(std::size_t index) const
{
    const auto c = impl_->y.chunk(index);
    return {c.floats, c.doubles};
}

std::vector<float> ChunkedLineSeries::x_range(std::size_t offset, std::size_t count) const
{
    return impl_->x.read_floats(offset, count);
}

std::vector<float> ChunkedLineSeries::y_range(std::size_t offset, std::size_t count) const
{
    return impl_->y.read_floats(offset, count);
}

double ChunkedLineSeries::x_at(std::size_t index) const
{
    return impl_->x[index];
}

double ChunkedLineSeries::y_at(std::size_t index) const
{
    return impl_->y[index];
}

bool ChunkedLineSeries::has_doubles() const
{
    return impl_->x.has_doubles() || impl_->y.has_doubles();
}

bool ChunkedLineSeries::x_is_sorted() const
{
    return impl_->sorted();
}

std::size_t ChunkedLineSeries::lower_index(double x) const
{
    return impl_->partition(0, [x](double v) { return v < x; });
}

// How wide points [lo, hi) are in x.
double ChunkedLineSeries::shown_width(std::size_t lo, std::size_t hi) const
{
    if (hi <= lo)
        return 0.0;
    if (impl_->sorted())
        return impl_->x[hi - 1] - impl_->x[lo];
    const DataBounds bounds = data_bounds();
    return bounds.has_x ? bounds.x_max - bounds.x_min : 0.0;
}

std::vector<std::size_t> ChunkedLineSeries::visible_points(double      x_min,
                                                           double      x_max,
                                                           std::size_t max_points) const
{
    std::size_t lo = 0;
    std::size_t hi = impl_->x.size();
    if (impl_->sorted())
    {
        const double from = x_min - x_offset_;
        const double to   = x_max - x_offset_;
        lo                = impl_->partition(0, [from](double v) { return v < from; });
        hi                = impl_->partition(lo, [to](double v) { return v <= to; });
        lo -= lo > 0 ? 1 : 0;
        hi += hi < impl_->x.size() ? 1 : 0;
    }
    return impl_->select(lo, hi, shown_width(lo, hi), max_points, true);
}

ChunkedLineSeries::VisibleData ChunkedLineSeries::visible_data(float       x_min,
                                                               float       x_max,
                                                               std::size_t max_points) const
{
    // Use the configured default when the caller passed the sentinel value
    if (max_points == USE_MAX_VISIBLE_POINTS)
        max_points = impl_->max_visible_points;

    std::size_t lo = 0;
    std::size_t hi = impl_->x.size();
    if (impl_->sorted())
    {
        const double from = x_min;
        const double to   = x_max;
        lo                = impl_->partition(0, [from](double v) { return v < from; });
        hi                = impl_->partition(lo, [to](double v) { return v <= to; });
    }

    const auto  points = impl_->select(lo, hi, shown_width(lo, hi), max_points, false);
    VisibleData out;
    out.x.reserve(points.size());
    out.y.reserve(points.size());
    for (const std::size_t i : points)
    {
        out.x.push_back(static_cast<float>(impl_->x[i]));
        out.y.push_back(static_cast<float>(impl_->y[i]));
    }
    out.lod_level = impl_->last_stats.lod_level_used;
    return out;
}

// ── Quality vs speed controls ──

ChunkedLineSeries& ChunkedLineSeries::set_max_visible_points(std::size_t n)
{
    impl_->max_visible_points = n;
    return *this;
}

std::size_t ChunkedLineSeries::max_visible_points() const
{
    return impl_->max_visible_points;
}

ChunkedLineSeries& ChunkedLineSeries::set_prefetch_margin(float fraction)
{
    impl_->prefetch_margin = fraction;
    return *this;
}

float ChunkedLineSeries::prefetch_margin() const
{
    return impl_->prefetch_margin;
}

ChunkedLineSeries::QueryStats ChunkedLineSeries::last_query_stats() const
{
    return impl_->last_stats;
}

// ── Fluent setters ──

ChunkedLineSeries& ChunkedLineSeries::format(std::string_view fmt)
{
    Series::apply_format_string(fmt);
    return *this;
}

// ── Private ──

void ChunkedLineSeries::enforce_memory_budget()
{
    if (impl_->memory_budget == 0)
        return;

    // Never drop the last (partially filled) chunk: memory is accounted per
    // allocated chunk, so a budget smaller than one chunk per array would
    // otherwise wipe the whole series on every append.
    while (impl_->x.memory_bytes() + impl_->y.memory_bytes() > impl_->memory_budget
           && impl_->x.chunk_count() > 1)
    {
        // Release the front chunk (only its live elements are erased).
        std::size_t drop = impl_->x.front_chunk_count();
        if (drop == 0)
            break;
        impl_->erase_front(drop);
        dirty_ = true;
    }
}

}   // namespace spectra
