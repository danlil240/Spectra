#include "data/column.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <functional>
#include <iterator>
#include <utility>

namespace spectra::data
{

namespace
{

// A first chunk with at least this many dropped samples may be compacted.
constexpr std::size_t MIN_COMPACT = 4096;

int power_of_two(std::size_t n)
{
    return std::has_single_bit(n) ? std::countr_zero(n) : -1;
}

template <typename T>
bool any_finite(std::span<const T> values)
{
    return std::any_of(values.begin(), values.end(), [](T v) { return std::isfinite(v); });
}

template <typename T>
bool lies_in(std::span<const T> values, const std::vector<T>& memory)
{
    const T* const begin = memory.data();
    return !memory.empty() && std::greater_equal<>{}(values.data(), begin)
           && std::less<>{}(values.data(), begin + memory.size());
}

template <typename T>
void drop_front(std::vector<T>& values, std::size_t count)
{
    values.erase(values.begin(),
                 values.begin() + static_cast<std::ptrdiff_t>(std::min(count, values.size())));
}

// values[i] - origin as floats in `out`; false if one of them needs a double.
bool to_floats(std::span<const double> values, double origin, float* out)
{
    std::size_t rounded = 0;   // no early exit, so that the loop can be vectorised
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        const double v = values[i] - origin;
        out[i]         = static_cast<float>(v);
        rounded += static_cast<std::size_t>((static_cast<double>(out[i]) != v) & (v == v));
    }
    return rounded == 0;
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
    for (const auto& c : chunks_)
        total += c->floats.capacity() * sizeof(float) + c->doubles.capacity() * sizeof(double);
    return total;
}

bool Column::has_doubles() const
{
    // Chunks after one that holds doubles hold doubles too.
    return !chunks_.empty() && chunks_.back()->is_double;
}

Column::ChunkSpan Column::chunk(std::size_t index) const
{
    if (index >= chunks_.size() || size_ == 0)
        return {};
    const std::size_t begin = index == 0 ? front_offset_ : 0;
    const std::size_t end   = std::min(chunk_size_, front_offset_ + size_ - index * chunk_size_);
    const Chunk&      c     = *chunks_[index];
    if (c.is_double)
        return {.floats  = {},
                .doubles = std::span<const double>(c.doubles).subspan(begin, end - begin)};
    return {.floats = std::span<const float>(c.floats).subspan(begin, end - begin), .doubles = {}};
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
    for_each_run(offset,
                 offset + count,
                 [&out](auto run, std::size_t)
                 {
                     std::transform(run.begin(),
                                    run.end(),
                                    std::back_inserter(out),
                                    [](auto v) { return static_cast<float>(v); });
                 });
    return out;
}

Column::Chunk& Column::own(std::size_t index)
{
    auto& c = chunks_[index];
    if (c.use_count() > 1)
    {
        auto mine       = std::make_shared<Chunk>();
        mine->is_double = c->is_double;
        mine->floats.reserve(c->floats.capacity());
        mine->floats.assign(c->floats.begin(), c->floats.end());
        mine->doubles.reserve(c->doubles.capacity());
        mine->doubles.assign(c->doubles.begin(), c->doubles.end());
        c = std::move(mine);
    }
    return *c;
}

void Column::to_doubles(Chunk& chunk)
{
    chunk.doubles.reserve(chunk.floats.capacity());
    chunk.doubles.assign(chunk.floats.begin(), chunk.floats.end());
    std::vector<float>().swap(chunk.floats);
    chunk.is_double = true;
}

// Room for `count` more values in the last chunk.
template <typename T>
void Column::grow(std::vector<T>& values, std::size_t count) const
{
    constexpr std::size_t MIN_CAPACITY = 16;

    const std::size_t need = values.size() + count;
    if (need <= values.capacity())
        return;
    values.reserve(
        chunks_.size() > 1
            ? chunk_size_
            : std::min(chunk_size_, std::max({need, 2 * values.capacity(), MIN_CAPACITY})));
}

// The chunk of the next sample, which needs a double if `doubles`.
Column::Chunk& Column::chunk_for_push(bool doubles)
{
    if (front_offset_ + size_ == chunks_.size() * chunk_size_)
    {
        const bool as_before = has_doubles();
        chunks_.push_back(std::make_shared<Chunk>());
        chunks_.back()->is_double = as_before;
    }
    Chunk& c = own(chunks_.size() - 1);
    if (doubles && !c.is_double)
        to_doubles(c);
    return c;
}

void Column::push_back(float value)
{
    Chunk& c = chunk_for_push(false);
    if (c.is_double)
    {
        grow(c.doubles, 1);
        c.doubles.push_back(static_cast<double>(value));
    }
    else
    {
        grow(c.floats, 1);
        c.floats.push_back(value);
    }
    ++size_;
    has_values_ = has_values_ || std::isfinite(value);
}

void Column::push_back(double value)
{
    if (fits_float(value))
    {
        push_back(static_cast<float>(value));
        return;
    }
    Chunk& c = chunk_for_push(true);
    grow(c.doubles, 1);
    c.doubles.push_back(value);
    ++size_;
    has_values_ = has_values_ || std::isfinite(value);
}

void Column::append(std::span<const float> values)
{
    has_values_ = has_values_ || any_finite(values);
    while (!values.empty())
    {
        Chunk&            c = chunk_for_push(false);
        const std::size_t k = (front_offset_ + size_) % chunk_size_;
        const std::size_t n = std::min(chunk_size_ - k, values.size());
        const auto        v = values.first(n);
        if (c.is_double)
        {
            grow(c.doubles, n);
            c.doubles.insert(c.doubles.end(), v.begin(), v.end());
        }
        else
        {
            grow(c.floats, n);
            c.floats.insert(c.floats.end(), v.begin(), v.end());
        }
        size_ += n;
        values = values.subspan(n);
    }
}

void Column::append(std::span<const double> values)
{
    has_values_ = has_values_ || any_finite(values);
    while (!values.empty())
    {
        const std::size_t k = (front_offset_ + size_) % chunk_size_;
        const std::size_t n = std::min(chunk_size_ - k, values.size());
        const auto        v = values.first(n);
        Chunk&            c = chunk_for_push(!std::all_of(v.begin(), v.end(), fits_float));
        if (c.is_double)
        {
            grow(c.doubles, n);
            c.doubles.insert(c.doubles.end(), v.begin(), v.end());
        }
        else
        {
            grow(c.floats, n);
            std::transform(v.begin(),
                           v.end(),
                           std::back_inserter(c.floats),
                           [](double d) { return static_cast<float>(d); });
        }
        size_ += n;
        values = values.subspan(n);
    }
}

void Column::fill(Chunk& chunk, std::span<const float> values)
{
    chunk.floats.assign(values.begin(), values.end());
    std::vector<double>().swap(chunk.doubles);
    chunk.is_double = false;
}

void Column::fill(Chunk& chunk, std::span<const double> values, double origin, bool doubles)
{
    constexpr std::size_t BLOCK = 2048;

    std::array<float, BLOCK> first;   // values that need doubles nearly always show here
    doubles =
        doubles || !to_floats(values.first(std::min(BLOCK, values.size())), origin, first.data());
    if (!doubles)
    {
        chunk.floats.resize(values.size());
        for (std::size_t i = 0; i < values.size() && !doubles; i += BLOCK)
            doubles = !to_floats(values.subspan(i, std::min(BLOCK, values.size() - i)),
                                 origin,
                                 chunk.floats.data() + i);
    }
    if (doubles)
    {
        chunk.doubles.resize(values.size());
        for (std::size_t i = 0; i < values.size(); ++i)
            chunk.doubles[i] = values[i] - origin;
        std::vector<float>().swap(chunk.floats);
    }
    else
    {
        std::vector<double>().swap(chunk.doubles);
    }
    chunk.is_double = doubles;
}

void Column::assign(std::span<const float> values)
{
    refill(values, [](Chunk& chunk, std::span<const float> part) { fill(chunk, part); });
}

void Column::assign(std::span<const double> values, double origin)
{
    refill(values,
           [&](Chunk& chunk, std::span<const double> part)
           { fill(chunk, part, origin, has_doubles()); });
}

// Replaces all samples: fill_chunk(chunk, its samples) for one chunk after the other.
template <typename T, typename F>
void Column::refill(std::span<const T> values, F&& fill_chunk)
{
    const auto before = std::move(chunks_);   // to the end: `values` may be in there
    clear();
    has_values_ = any_finite(values);
    while (!values.empty())
    {
        const std::size_t n      = std::min(chunk_size_, values.size());
        const std::size_t i      = chunks_.size();
        const auto        usable = [&](const std::shared_ptr<Chunk>& c)
        {
            const std::size_t room = std::max(c->floats.capacity(), c->doubles.capacity());
            return c.use_count() == 1 && room / 2 <= n   // else much of it stays empty
                   && !lies_in(values, samples_of<T>(*c));
        };
        auto chunk = i < before.size() && usable(before[i]) ? before[i] : std::make_shared<Chunk>();
        fill_chunk(*chunk, values.first(n));
        chunks_.push_back(std::move(chunk));
        size_ += n;
        values = values.subspan(n);
    }
}

void Column::set(std::size_t index, double value)
{
    const std::size_t p  = index + front_offset_;
    const std::size_t at = p / chunk_size_;
    if (!chunks_[at]->is_double && !fits_float(value))
    {
        for (std::size_t i = at; i < chunks_.size(); ++i)
            if (!chunks_[i]->is_double)
                to_doubles(own(i));
    }
    Chunk&            c = own(at);
    const std::size_t k = p % chunk_size_;
    if (c.is_double)
        c.doubles[k] = value;
    else
        c.floats[k] = static_cast<float>(value);
    has_values_ = has_values_ || std::isfinite(value);
}

void Column::clear()
{
    chunks_.clear();
    size_         = 0;
    front_offset_ = 0;
    first_index_  = 0;
    has_values_   = false;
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
        has_values_   = false;
        return count;
    }
    const std::size_t begin = front_offset_ + count;
    chunks_.erase(chunks_.begin(),
                  chunks_.begin() + static_cast<std::ptrdiff_t>(begin / chunk_size_));
    front_offset_ = begin % chunk_size_;
    // A short window over a long stream would keep up to a whole chunk of dropped
    // samples.  Each move is paid for by as many erased samples.
    if (chunks_.size() == 1 && front_offset_ >= std::max(size_, MIN_COMPACT))
    {
        Chunk& c = own(0);
        drop_front(c.floats, front_offset_);
        drop_front(c.doubles, front_offset_);
        front_offset_ = 0;
    }
    return count;
}

std::size_t Column::erase_back(std::size_t count)
{
    count = std::min(count, size_);
    size_ -= count;
    if (size_ == 0)
    {
        chunks_.clear();
        front_offset_ = 0;
        has_values_   = false;
        return count;
    }
    const std::size_t end = front_offset_ + size_;   // position after the last sample
    chunks_.resize((end - 1) / chunk_size_ + 1);
    Chunk&            c    = own(chunks_.size() - 1);
    const std::size_t used = end - (chunks_.size() - 1) * chunk_size_;
    if (c.is_double)
        c.doubles.resize(used);
    else
        c.floats.resize(used);
    return count;
}

void Column::rebuild(std::size_t chunk_size)
{
    Column out(chunk_size);
    for (std::size_t i = 0; i < chunks_.size(); ++i)
    {
        const ChunkSpan c = chunk(i);
        out.append(c.floats);
        out.append(c.doubles);
    }
    out.first_index_ = first_index_;
    *this            = std::move(out);
}

void Column::set_chunk_size(std::size_t chunk_size)
{
    if (chunk_size == 0)
        chunk_size = DEFAULT_CHUNK_SIZE;
    if (chunk_size != chunk_size_)
        rebuild(chunk_size);
}

void Column::align_front()
{
    if (front_offset_ != 0)
        rebuild(chunk_size_);
}

}   // namespace spectra::data
