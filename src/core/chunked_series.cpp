#include <spectra/chunked_series.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

#include "core/data_origin.hpp"
#include "data/chunked_array.hpp"
#include "data/decimation.hpp"
#include "data/lod_cache.hpp"
#include "data/mapped_file.hpp"

namespace spectra
{

struct ChunkedLineSeries::Impl
{
    data::ChunkedArray x;
    data::ChunkedArray y;
    data::LodCache     lod;

    bool        lod_enabled        = false;
    std::size_t memory_budget      = 0;   // 0 = unlimited
    float       line_width         = 2.0f;
    bool        lod_dirty          = true;
    uint64_t    lod_generation     = 0;
    std::size_t max_visible_points = 65536;
    float       prefetch_margin    = 0.1f;
    QueryStats  last_stats;
    DataBounds  bounds;
    bool        bounds_dirty = false;   // empty series: default bounds are exact
    double      picked_x     = 0.0;     // origins append_f64() picked, 0 = none
    double      picked_y     = 0.0;

    Impl() = default;

    // Fold values into the cached bounds (only valid while !bounds_dirty).
    static void consume(float v, bool& has, double& lo, double& hi, bool& has_pos, double& lo_pos)
    {
        if (!std::isfinite(v))
            return;
        const double d = static_cast<double>(v);
        if (!has)
        {
            lo = hi = d;
            has     = true;
        }
        else
        {
            lo = std::min(lo, d);
            hi = std::max(hi, d);
        }
        if (d > 0.0 && (!has_pos || d < lo_pos))
        {
            lo_pos  = d;
            has_pos = true;
        }
    }

    void consume_x(std::span<const float> v)
    {
        for (float f : v)
            consume(f,
                    bounds.has_x,
                    bounds.x_min,
                    bounds.x_max,
                    bounds.has_x_positive,
                    bounds.x_min_positive);
    }

    void consume_y(std::span<const float> v)
    {
        for (float f : v)
            consume(f,
                    bounds.has_y,
                    bounds.y_min,
                    bounds.y_max,
                    bounds.has_y_positive,
                    bounds.y_min_positive);
    }

    // Call after appending values; keeps the cache valid when it already was.
    void bounds_appended(std::span<const float> xv, std::span<const float> yv)
    {
        if (bounds_dirty)
            return;
        consume_x(xv);
        consume_y(yv);
    }

    void recompute_bounds()
    {
        bounds = DataBounds{};
        for (std::size_t i = 0; i < x.chunk_count(); ++i)
            consume_x(x.chunk_data(i));
        for (std::size_t i = 0; i < y.chunk_count(); ++i)
            consume_y(y.chunk_data(i));
        bounds_dirty = false;
    }
    explicit Impl(std::size_t chunk_size) : x(chunk_size), y(chunk_size) {}
};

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

ChunkedLineSeries& ChunkedLineSeries::set_data(std::span<const float> x, std::span<const float> y)
{
    assert(x.size() == y.size());
    drop_picked_origin();
    impl_->x.clear();
    impl_->y.clear();
    impl_->x.append(x);
    impl_->y.append(y);
    impl_->lod_dirty    = true;
    impl_->bounds_dirty = true;
    dirty_              = true;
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

    drop_picked_origin();
    impl_->x.clear();
    impl_->y.clear();

    // De-interleave
    for (std::size_t i = 0; i < count; ++i)
    {
        impl_->x.push_back(interleaved[i * 2]);
        impl_->y.push_back(interleaved[i * 2 + 1]);
    }

    impl_->lod_dirty    = true;
    impl_->bounds_dirty = true;
    dirty_              = true;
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

    drop_picked_origin();
    impl_->x.clear();
    impl_->y.clear();
    impl_->x.append(x_span.subspan(0, actual));
    impl_->y.append(y_span.subspan(0, actual));

    impl_->lod_dirty    = true;
    impl_->bounds_dirty = true;
    dirty_              = true;
    return *this;
}

void ChunkedLineSeries::append(float x, float y)
{
    impl_->x.push_back(x);
    impl_->y.push_back(y);
    impl_->bounds_appended(std::span<const float>(&x, 1), std::span<const float>(&y, 1));
    impl_->lod_dirty = true;
    dirty_           = true;
    enforce_memory_budget();
}

void ChunkedLineSeries::append_f64(double x, double y)
{
    const bool   empty = impl_->x.empty();
    const double xoff  = x_offset_;
    const double yoff  = y_offset_;
    const auto   p     = detail::to_stored_point(x, y, empty, empty, x_offset_, y_offset_);
    if (x_offset_ != xoff)
        impl_->picked_x = x_offset_;
    if (y_offset_ != yoff)
        impl_->picked_y = y_offset_;
    append(p.x, p.y);
}

void ChunkedLineSeries::append_batch(std::span<const float> x, std::span<const float> y)
{
    assert(x.size() == y.size());
    impl_->x.append(x);
    impl_->y.append(y);
    impl_->bounds_appended(x, y);
    impl_->lod_dirty = true;
    dirty_           = true;
    enforce_memory_budget();
}

std::size_t ChunkedLineSeries::erase_before(float x_threshold)
{
    if (impl_->x.empty())
        return 0;

    // Binary search for the first element >= x_threshold.
    std::size_t lo = 0;
    std::size_t hi = impl_->x.size();
    while (lo < hi)
    {
        std::size_t mid = lo + (hi - lo) / 2;
        if (impl_->x[mid] < x_threshold)
            lo = mid + 1;
        else
            hi = mid;
    }

    if (lo == 0)
        return 0;

    impl_->x.erase_front(lo);
    impl_->y.erase_front(lo);
    impl_->lod_dirty    = true;
    impl_->bounds_dirty = true;
    dirty_              = true;
    return lo;
}

// ── Configuration ──

ChunkedLineSeries& ChunkedLineSeries::enable_lod(bool enable)
{
    impl_->lod_enabled = enable;
    if (enable)
        impl_->lod_dirty = true;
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
    // Rebuild arrays with new chunk size
    if (size == 0)
        size = data::ChunkedArray::DEFAULT_CHUNK_SIZE;

    if (impl_->x.chunk_size() == size)
        return *this;

    auto old_x = impl_->x.read_vec(0, impl_->x.size());
    auto old_y = impl_->y.read_vec(0, impl_->y.size());

    impl_->x = data::ChunkedArray(old_x, size);
    impl_->y = data::ChunkedArray(old_y, size);
    return *this;
}

std::size_t ChunkedLineSeries::chunk_size() const
{
    return impl_->x.chunk_size();
}

ChunkedLineSeries& ChunkedLineSeries::width(float w)
{
    impl_->line_width = w;
    dirty_            = true;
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
    return impl_->x.memory_bytes() + impl_->y.memory_bytes() + impl_->lod.memory_bytes();
}

ChunkedLineSeries::DataBounds ChunkedLineSeries::data_bounds() const
{
    if (impl_->bounds_dirty)
        impl_->recompute_bounds();
    return impl_->bounds;
}

std::size_t ChunkedLineSeries::storage_chunk_count() const
{
    return std::min(impl_->x.chunk_count(), impl_->y.chunk_count());
}

std::span<const float> ChunkedLineSeries::x_chunk(std::size_t index) const
{
    return index < impl_->x.chunk_count() ? impl_->x.chunk_data(index) : std::span<const float>{};
}

std::span<const float> ChunkedLineSeries::y_chunk(std::size_t index) const
{
    return index < impl_->y.chunk_count() ? impl_->y.chunk_data(index) : std::span<const float>{};
}

std::vector<float> ChunkedLineSeries::x_range(std::size_t offset, std::size_t count) const
{
    return impl_->x.read_vec(offset, count);
}

std::vector<float> ChunkedLineSeries::y_range(std::size_t offset, std::size_t count) const
{
    return impl_->y.read_vec(offset, count);
}

ChunkedLineSeries::VisibleData ChunkedLineSeries::visible_data(float       x_min,
                                                               float       x_max,
                                                               std::size_t max_points) const
{
    if (impl_->x.empty())
        return {};

    // Use the configured default when the caller passed the sentinel value
    const std::size_t effective_max =
        (max_points == USE_MAX_VISIBLE_POINTS) ? impl_->max_visible_points : max_points;

    // Try LoD cache first (requires full data for query)
    if (impl_->lod_enabled)
    {
        rebuild_lod_if_needed();
        if (!impl_->lod.empty())
        {
            auto all_x = impl_->x.read_vec(0, impl_->x.size());
            auto all_y = impl_->y.read_vec(0, impl_->y.size());

            auto result = impl_->lod.query_with_stats(all_x, all_y, x_min, x_max, effective_max);

            impl_->last_stats.lod_level_used  = result.stats.lod_level_used;
            impl_->last_stats.points_returned = result.stats.points_returned;
            impl_->last_stats.points_in_range = result.stats.points_in_range;
            impl_->last_stats.cache_hit       = result.stats.cache_hit;

            return {
                std::vector<float>(result.x.begin(), result.x.end()),
                std::vector<float>(result.y.begin(), result.y.end()),
                result.level,
            };
        }
    }

    // No LoD — binary search on ChunkedArray to find visible range without
    // copying the entire dataset.
    std::size_t n = impl_->x.size();

    // Binary search for lower bound (first element >= x_min)
    std::size_t lo = 0;
    std::size_t hi = n;
    while (lo < hi)
    {
        std::size_t mid = lo + (hi - lo) / 2;
        if (impl_->x[mid] < x_min)
            lo = mid + 1;
        else
            hi = mid;
    }
    std::size_t lo_idx = lo;

    // Binary search for upper bound (first element > x_max)
    lo = lo_idx;
    hi = n;
    while (lo < hi)
    {
        std::size_t mid = lo + (hi - lo) / 2;
        if (impl_->x[mid] <= x_max)
            lo = mid + 1;
        else
            hi = mid;
    }
    std::size_t hi_idx = lo;

    std::size_t visible_count = hi_idx - lo_idx;
    if (visible_count == 0)
    {
        impl_->last_stats = {};
        return {};
    }

    // Read only the visible range
    auto vis_x = impl_->x.read_vec(lo_idx, visible_count);
    auto vis_y = impl_->y.read_vec(lo_idx, visible_count);

    if (visible_count <= effective_max)
    {
        impl_->last_stats.lod_level_used  = 0;
        impl_->last_stats.points_returned = visible_count;
        impl_->last_stats.points_in_range = visible_count;
        impl_->last_stats.cache_hit       = false;
        return {
            std::move(vis_x),
            std::move(vis_y),
            0,
        };
    }

    // Decimate to fit budget
    // At least one bucket so a budget of 1 still yields a representative point.
    auto decimated =
        data::min_max_decimate(vis_x, vis_y, std::max<std::size_t>(1, effective_max / 2));
    VisibleData out;
    out.x.reserve(decimated.size());
    out.y.reserve(decimated.size());
    for (auto& [dx, dy] : decimated)
    {
        out.x.push_back(dx);
        out.y.push_back(dy);
    }
    out.lod_level = 0;   // Ad-hoc decimation, not a cached level

    impl_->last_stats.lod_level_used  = 0;
    impl_->last_stats.points_returned = out.x.size();
    impl_->last_stats.points_in_range = visible_count;
    impl_->last_stats.cache_hit       = false;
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

void ChunkedLineSeries::rebuild_lod_if_needed() const
{
    if (!impl_->lod_dirty)
        return;

    auto all_x = impl_->x.read_vec(0, impl_->x.size());
    auto all_y = impl_->y.read_vec(0, impl_->y.size());

    impl_->lod.build(all_x, all_y);
    impl_->lod_dirty = false;
}

void ChunkedLineSeries::enforce_memory_budget()
{
    if (impl_->memory_budget == 0)
        return;

    bool dropped = false;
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
        impl_->x.erase_front(drop);
        impl_->y.erase_front(drop);
        dropped = true;
    }

    if (dropped)
    {
        impl_->lod_dirty    = true;
        impl_->bounds_dirty = true;
        dirty_              = true;
    }
}

}   // namespace spectra
