#include "core/series_columns.hpp"

#include <atomic>
#include <cmath>
#include <spectra/series.hpp>

#include "core/data_origin.hpp"

namespace spectra
{

namespace detail
{

namespace
{
// Where the last run of x that never goes down begins: after the last gap and the
// last step back.
template <typename T>
std::uint64_t last_ascent(std::span<const T> x)
{
    for (std::size_t i = x.size(); i > 0; --i)
    {
        if (std::isnan(x[i - 1]))
            return i;
        if (i > 1 && x[i - 1] < x[i - 2])
            return i - 1;
    }
    return 0;
}
}   // namespace

SeriesColumns::SeriesColumns(const SeriesColumns& other)
{
    *this = other;
}

SeriesColumns& SeriesColumns::operator=(const SeriesColumns& other)
{
    if (this == &other)
        return *this;
    x_.column       = other.x_.column;
    y_.column       = other.y_.column;
    depth_          = other.depth_;
    x_.picked       = other.x_.picked;
    y_.picked       = other.y_.picked;
    x_ascends_from_ = other.x_ascends_from_;
    changed(x_);
    changed(y_);
    return *this;
}

void SeriesColumns::Axis::forget_derived()
{
    bounds.clear();
    std::vector<float>().swap(copy);
    copy_begin = column.first_index();
}

std::uint64_t SeriesColumns::new_edition()
{
    static std::atomic<std::uint64_t> last{0};
    return ++last;
}

void SeriesColumns::changed(Axis& axis)
{
    axis.forget_derived();
    edition_ = new_edition();
}

// x may be samples of this series: they are gone after assign().
void SeriesColumns::set_x(std::span<const float> x)
{
    x_ascends_from_ = last_ascent(x);
    x_.column.assign(x);
    x_replaced();
}

void SeriesColumns::set_x(std::span<const double> x, double origin)
{
    x_ascends_from_ = last_ascent(x);
    x_.column.assign(x, origin);
    x_replaced();
}

void SeriesColumns::set_y(std::span<const float> y)
{
    y_.column.assign(y);
    y_replaced();
}

void SeriesColumns::set_y(std::span<const double> y, double origin)
{
    y_.column.assign(y, origin);
    y_replaced();
}

void SeriesColumns::x_replaced()
{
    x_.picked = 0.0;
    depth_    = data::Column();
    changed(x_);
    // x and y stay in step, chunk by chunk.
    y_.column.align_front();
}

bool SeriesColumns::set_depth(data::Column depth)
{
    const bool fits =
        !depth.empty() && depth.size() == point_count() && x_.column.size() == y_.column.size();
    depth_   = fits ? std::move(depth) : data::Column{};
    edition_ = new_edition();
    return fits;
}

void SeriesColumns::append(double x, double y, double depth)
{
    data::Column kept = std::move(depth_);
    depth_            = data::Column();
    if (kept.size() == point_count() && x_.column.size() == y_.column.size())
        kept.push_back(depth);
    else
        kept = data::Column();
    push(x, y);
    depth_ = std::move(kept);
}

void SeriesColumns::share_x(const SeriesColumns& from)
{
    x_.column       = from.x_.column;
    x_.picked       = from.x_.picked;
    x_ascends_from_ = from.x_ascends_from_;
    depth_          = data::Column();
    changed(x_);
    y_.column.align_front();
}

void SeriesColumns::y_replaced()
{
    y_.picked = 0.0;
    depth_    = data::Column();
    changed(y_);
    x_.column.align_front();
}

template <typename T>
void SeriesColumns::push(T x, T y)
{
    const std::uint64_t index = x_.column.first_index() + x_.column.size();
    if (std::isnan(x))
        x_ascends_from_ = index + 1;
    else if (!x_.column.empty() && static_cast<double>(x) < x_.column[x_.column.size() - 1])
        x_ascends_from_ = index;
    x_.column.push_back(x);
    y_.column.push_back(y);
    if (!depth_.empty())
        depth_ = data::Column();
}

template void SeriesColumns::push(float, float);
template void SeriesColumns::push(double, double);

void SeriesColumns::append_absolute(double x, double y, double& x_offset, double& y_offset)
{
    const double x_before = x_offset;
    const double y_before = y_offset;
    pick_stream_origins(x, y, x_.column.has_values(), y_.column.has_values(), x_offset, y_offset);
    if (x_offset != x_before)
        x_.picked = x_offset;
    if (y_offset != y_before)
        y_.picked = y_offset;
    push(x - x_offset, y - y_offset);
}

void SeriesColumns::append_absolute_x(double x, double y, double& x_offset)
{
    const double before = x_offset;
    double       none   = 0.0;
    pick_stream_origins(x, 0.0, x_.column.has_values(), true, x_offset, none);
    if (x_offset != before)
        x_.picked = x_offset;
    push(x - x_offset, y);
}

bool SeriesColumns::set_x_at(std::size_t index, double value)
{
    data::Column& x = x_.column;
    if (index >= x.size())
        return false;
    x.set(index, value);
    changed(x_);
    const std::uint64_t at = x.first_index() + index;
    if (std::isnan(value) || (index + 1 < x.size() && value > x[index + 1]))
        x_ascends_from_ = std::max(x_ascends_from_, at + 1);
    else if (index > 0 && x[index - 1] > value)
        x_ascends_from_ = std::max(x_ascends_from_, at);
    return true;
}

bool SeriesColumns::set_y_at(std::size_t index, double value)
{
    if (index >= y_.column.size())
        return false;
    y_.column.set(index, value);
    changed(y_);
    return true;
}

// Points whose x, rounded to float, is below `x` (or not above it).
std::size_t SeriesColumns::rounded(float x, bool after) const
{
    const data::Column& column = x_.column;
    std::size_t         lo     = 0;
    std::size_t         hi     = point_count();
    while (lo < hi)
    {
        const std::size_t mid = lo + (hi - lo) / 2;
        const auto        v   = static_cast<float>(column[mid]);
        if (after ? v <= x : v < x)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

std::size_t SeriesColumns::erase_first(std::size_t count)
{
    x_.column.erase_front(count);
    y_.column.erase_front(count);
    if (!depth_.empty())
        depth_.erase_front(count);
    return count;
}

// Removes the points from `keep` on.  Samples past the last point, in the longer
// of the two columns, stay.
std::size_t SeriesColumns::erase_from(std::size_t keep)
{
    const std::size_t count = point_count();
    if (keep >= count)
        return 0;
    for (Axis* axis : {&x_, &y_})
    {
        data::Column&       column = axis->column;
        std::vector<double> rest;
        for (std::size_t i = count; i < column.size(); ++i)
            rest.push_back(column[i]);
        column.erase_back(column.size() - keep);
        column.append(rest);
        changed(*axis);
    }
    if (!depth_.empty())
        depth_.erase_back(count - keep);
    return count - keep;
}

std::span<const float> SeriesColumns::floats(const Axis& axis) const
{
    const data::Column& column = axis.column;
    if (column.chunk_count() <= 1 && !column.has_doubles())
        return column.chunk(0).floats;

    const std::lock_guard lock(mutex_);
    std::vector<float>&   copy  = axis.copy;
    const std::uint64_t   begin = column.first_index();
    if (axis.copy_begin + copy.size() <= begin)
    {
        copy.clear();
        axis.copy_begin = begin;
    }
    std::size_t       gone = begin - axis.copy_begin;
    const std::size_t have = copy.size() - gone;
    if (have < column.size())
    {
        if (gone > have)   // at most as many samples to move as were dropped
        {
            copy.erase(copy.begin(), copy.begin() + static_cast<std::ptrdiff_t>(gone));
            axis.copy_begin = begin;
            gone            = 0;
        }
        if (copy.empty())
            copy.reserve(column.size());
        column.for_each_run(have,
                            column.size(),
                            [&copy](auto run, std::size_t)
                            {
                                for (const auto v : run)
                                    copy.push_back(static_cast<float>(v));
                            });
    }
    return std::span<const float>(copy).subspan(gone, column.size());
}

data::Bounds SeriesColumns::bounds(const Axis& axis, double offset) const
{
    const std::lock_guard lock(mutex_);
    return axis.bounds.update(axis.column, offset);
}

data::Bounds SeriesColumns::x_bounds(double offset, std::size_t lo, std::size_t hi) const
{
    const std::lock_guard lock(mutex_);
    return x_.bounds.range(x_.column, offset, lo, hi);
}

data::Bounds SeriesColumns::y_bounds(double offset, std::size_t lo, std::size_t hi) const
{
    const std::lock_guard lock(mutex_);
    return y_.bounds.range(y_.column, offset, lo, hi);
}

std::size_t SeriesColumns::memory_bytes() const
{
    const std::lock_guard lock(mutex_);
    return x_.column.memory_bytes() + y_.column.memory_bytes() + depth_.memory_bytes()
           + (x_.copy.capacity() + y_.copy.capacity()) * sizeof(float);
}

SeriesColumnsPtr::SeriesColumnsPtr() : columns_(std::make_unique<SeriesColumns>()) {}

SeriesColumnsPtr::SeriesColumnsPtr(const SeriesColumnsPtr& other)
    : columns_(std::make_unique<SeriesColumns>(*other))
{
}

SeriesColumnsPtr& SeriesColumnsPtr::operator=(const SeriesColumnsPtr& other)
{
    *columns_ = *other;
    return *this;
}

SeriesColumnsPtr::~SeriesColumnsPtr() = default;

}   // namespace detail

data::SampleView x_samples(const LineSeries& s)
{
    return s.columns().x();
}

data::SampleView y_samples(const LineSeries& s)
{
    return s.columns().y();
}

data::SampleView x_samples(const ScatterSeries& s)
{
    return s.columns().x();
}

data::SampleView y_samples(const ScatterSeries& s)
{
    return s.columns().y();
}

bool same_samples(const data::SampleView& a, const data::SampleView& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i] && !(std::isnan(a[i]) && std::isnan(b[i])))
            return false;
    return true;
}

data::SampleView depth_samples(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return line->columns().depth();
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        return scatter->columns().depth();
    return {};
}

namespace
{

StreamPosition position(const detail::SeriesColumns& c)
{
    // Only one of the columns was replaced: they count from different samples.
    if (c.x().first_index() != c.y().first_index())
        return {};
    return {c.edition(), c.x().first_index()};
}

}   // namespace

StreamPosition stream_position(const LineSeries& s)
{
    return position(s.columns());
}

StreamPosition stream_position(const ScatterSeries& s)
{
    return position(s.columns());
}

Endless endless_axis(const LineSeries& s)
{
    if (!s.is_reference_line() || s.point_count() != 2)
        return Endless::No;
    const data::SampleView x = x_samples(s);
    const data::SampleView y = y_samples(s);
    if (x[0] != x[1] && y[0] == y[1])
        return Endless::AlongX;
    return x[0] == x[1] && y[0] != y[1] ? Endless::AlongY : Endless::No;
}

}   // namespace spectra
