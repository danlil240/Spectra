#include "data/block_bounds.hpp"

#include <algorithm>
#include <cmath>

namespace spectra::data
{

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
        for (std::uint64_t i = std::max(block * BLOCK, begin); i < stop; ++i)
            b.add(column[i - begin], offset);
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

}   // namespace spectra::data
