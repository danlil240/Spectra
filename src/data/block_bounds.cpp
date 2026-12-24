#include "data/block_bounds.hpp"

#include <algorithm>
#include <cmath>
#include <span>

#include "data/float_scan.hpp"

namespace spectra::data
{

namespace
{

template <typename T>
void add_each(Bounds& b, std::span<const T> values, double offset)
{
    for (const T v : values)
        b.add(static_cast<double>(v), offset);
}

void add_run(Bounds& b, std::span<const double> values, double offset)
{
    add_each(b, values, offset);
}

void add_run(Bounds& b, std::span<const float> values, double offset)
{
    const FiniteRange r = finite_range(values, 0.0f);
    if (!r.finite)
    {
        add_each(b, values, offset);
        return;
    }
    Bounds run{.has = true, .min = r.min, .max = r.max};
    if (run.min + offset > 0.0)
    {
        run.has_positive = true;
        run.min_positive = run.min;
    }
    else if (run.max + offset > 0.0)
    {
        if (offset != 0.0)   // it moves the zero of the axis into the run
        {
            add_each(b, values, offset);
            return;
        }
        run.has_positive = r.has_above;
        run.min_positive = r.min_above;
    }
    b.add(run);
}

}   // namespace

void Bounds::add(double v, double offset)
{
    if (!std::isfinite(v))
        return;
    min = has ? std::min(min, v) : v;
    max = has ? std::max(max, v) : v;
    has = true;
    if (v + offset > 0.0 && (!has_positive || v < min_positive))
    {
        min_positive = v;
        has_positive = true;
    }
}

void Bounds::add(const Bounds& other)
{
    if (!other.has)
        return;
    min = has ? std::min(min, other.min) : other.min;
    max = has ? std::max(max, other.max) : other.max;
    has = true;
    if (other.has_positive && (!has_positive || other.min_positive < min_positive))
    {
        min_positive = other.min_positive;
        has_positive = true;
    }
}

void BlockBounds::clear()
{
    *this = {};
}

const Bounds& BlockBounds::update(const Column& column, double offset)
{
    const std::uint64_t begin = column.first_index();
    const std::uint64_t end   = begin + column.size();
    if (offset != offset_)
    {
        clear();
        offset_ = offset;
    }
    if (begin == begin_ && end == end_)
        return total_;

    const auto scan = [&](std::uint64_t block)
    {
        Bounds              b;
        const std::uint64_t stop = std::min((block + 1) * BLOCK, end);
        column.for_each_run(std::max(block * BLOCK, begin) - begin,
                            stop - begin,
                            [&](auto run, std::size_t) { add_run(b, run, offset); });
        return b;
    };

    const std::uint64_t first = begin / BLOCK;
    if (blocks_.empty() || end_ <= begin)
    {
        blocks_.clear();
        end_ = begin;
    }
    else if (begin != begin_)
    {
        const auto gone = static_cast<std::ptrdiff_t>(first - begin_ / BLOCK);
        blocks_.erase(blocks_.begin(), blocks_.begin() + gone);
        blocks_.front() = scan(first);
    }
    if (end != end_)
    {
        for (std::uint64_t b = end_ / BLOCK; b * BLOCK < end; ++b)
        {
            if (b - first < blocks_.size())
                blocks_[b - first] = scan(b);
            else
                blocks_.push_back(scan(b));
        }
    }
    begin_ = begin;
    end_   = end;
    total_ = {};
    for (const Bounds& b : blocks_)
        total_.add(b);
    return total_;
}

Bounds BlockBounds::range(const Column& column, double offset, std::size_t lo, std::size_t hi)
{
    update(column, offset);
    Bounds     out;
    const auto read = [&](std::uint64_t from, std::uint64_t to)
    {
        if (from < to)
            column.for_each_run(from - begin_,
                                to - begin_,
                                [&](auto run, std::size_t) { add_run(out, run, offset); });
    };
    const std::uint64_t from  = begin_ + lo;
    const std::uint64_t to    = begin_ + hi;
    const std::uint64_t first = (from + BLOCK - 1) / BLOCK;   // whole blocks [first, last)
    const std::uint64_t last  = to / BLOCK;
    if (first >= last)
    {
        read(from, to);
        return out;
    }
    read(from, first * BLOCK);
    for (std::uint64_t b = first; b < last; ++b)
        out.add(blocks_[b - begin_ / BLOCK]);
    read(last * BLOCK, to);
    return out;
}

}   // namespace spectra::data
