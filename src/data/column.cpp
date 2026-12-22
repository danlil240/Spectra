#include "data/column.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <utility>

namespace spectra::data
{

namespace
{

int power_of_two(std::size_t n)
{
    return std::has_single_bit(n) ? std::countr_zero(n) : -1;
}

bool fits_float(double v)
{
    return std::isnan(v) || static_cast<double>(static_cast<float>(v)) == v;
}

}   // namespace

Column::Column(std::size_t chunk_size)
    : chunk_size_(chunk_size > 0 ? chunk_size : DEFAULT_CHUNK_SIZE),
      shift_(power_of_two(chunk_size_))
{
}

std::size_t Column::memory_bytes() const
{
    std::size_t total = 0;
    for (const Chunk& c : chunks_)
        total += c.floats.capacity() * sizeof(float) + c.doubles.capacity() * sizeof(double);
    return total;
}

bool Column::has_doubles() const
{
    // Chunks after one that holds doubles hold doubles too.
    return !chunks_.empty() && !chunks_.back().doubles.empty();
}

Column::ChunkSpan Column::chunk(std::size_t index) const
{
    if (index >= chunks_.size() || size_ == 0)
        return {};
    const std::size_t begin = index == 0 ? front_offset_ : 0;
    const std::size_t end   = std::min(chunk_size_, front_offset_ + size_ - index * chunk_size_);
    const Chunk&      c     = chunks_[index];
    if (c.doubles.empty())
        return {.floats  = std::span<const float>(c.floats).subspan(begin, end - begin),
                .doubles = {}};
    return {.floats  = {},
            .doubles = std::span<const double>(c.doubles).subspan(begin, end - begin)};
}

std::size_t Column::front_chunk_count() const
{
    return std::min(chunk_size_ - front_offset_, size_);
}

std::vector<float> Column::read_floats(std::size_t offset, std::size_t count) const
{
    if (offset >= size_)
        return {};
    count = std::min(count, size_ - offset);
    std::vector<float> out;
    out.reserve(count);
    std::size_t p = offset + front_offset_;
    while (out.size() < count)
    {
        const Chunk&      c    = chunks_[p / chunk_size_];
        const std::size_t k    = p % chunk_size_;
        const std::size_t n    = std::min(chunk_size_ - k, count - out.size());
        const auto        from = static_cast<std::ptrdiff_t>(k);
        const auto        to   = static_cast<std::ptrdiff_t>(k + n);
        if (c.doubles.empty())
            out.insert(out.end(), c.floats.begin() + from, c.floats.begin() + to);
        else
            std::transform(c.doubles.begin() + from,
                           c.doubles.begin() + to,
                           std::back_inserter(out),
                           [](double v) { return static_cast<float>(v); });
        p += n;
    }
    return out;
}

// The chunk of the next sample, allocated in the type of the one before it.
Column::Chunk& Column::chunk_for_push()
{
    if (front_offset_ + size_ == chunks_.size() * chunk_size_)
    {
        const bool doubles = has_doubles();
        Chunk&     c       = chunks_.emplace_back();
        if (doubles)
            c.doubles.resize(chunk_size_);
        else
            c.floats.resize(chunk_size_);
    }
    return chunks_.back();
}

void Column::push_back(float value)
{
    Chunk&            c = chunk_for_push();
    const std::size_t k = (front_offset_ + size_) % chunk_size_;
    if (c.doubles.empty())
        c.floats[k] = value;
    else
        c.doubles[k] = static_cast<double>(value);
    ++size_;
}

void Column::push_back(double value)
{
    Chunk&            c = chunk_for_push();
    const std::size_t k = (front_offset_ + size_) % chunk_size_;
    if (c.doubles.empty() && !fits_float(value))
    {
        c.doubles.assign(c.floats.begin(), c.floats.end());
        std::vector<float>().swap(c.floats);
    }
    if (c.doubles.empty())
        c.floats[k] = static_cast<float>(value);
    else
        c.doubles[k] = value;
    ++size_;
}

void Column::append(std::span<const float> values)
{
    while (!values.empty())
    {
        Chunk&            c  = chunk_for_push();
        const std::size_t k  = (front_offset_ + size_) % chunk_size_;
        const std::size_t n  = std::min(chunk_size_ - k, values.size());
        const auto        at = static_cast<std::ptrdiff_t>(k);
        if (c.doubles.empty())
            std::copy_n(values.begin(), n, c.floats.begin() + at);
        else
            std::copy_n(values.begin(), n, c.doubles.begin() + at);
        size_ += n;
        values = values.subspan(n);
    }
}

void Column::clear()
{
    chunks_.clear();
    size_         = 0;
    front_offset_ = 0;
    first_index_  = 0;
}

std::size_t Column::erase_front(std::size_t count)
{
    count = std::min(count, size_);
    size_ -= count;
    first_index_ += count;
    if (size_ == 0)
    {
        chunks_.clear();
        front_offset_ = 0;
        return count;
    }
    const std::size_t begin = front_offset_ + count;
    chunks_.erase(chunks_.begin(),
                  chunks_.begin() + static_cast<std::ptrdiff_t>(begin / chunk_size_));
    front_offset_ = begin % chunk_size_;
    return count;
}

void Column::set_chunk_size(std::size_t chunk_size)
{
    Column out(chunk_size);
    if (out.chunk_size_ == chunk_size_)
        return;
    for (std::size_t i = 0; i < chunks_.size(); ++i)
    {
        const ChunkSpan c = chunk(i);
        out.append(c.floats);
        for (double v : c.doubles)
            out.push_back(v);
    }
    out.first_index_ = first_index_;
    *this            = std::move(out);
}

}   // namespace spectra::data
