#include "data/minmax_levels.hpp"

#include <algorithm>
#include <cmath>

namespace spectra::data
{

namespace
{

// Offsets in a bucket are 32 bits.
constexpr std::size_t MAX_LEVELS = 32 - MinMaxLevels::FIRST_SHIFT;

constexpr unsigned shift_of(std::size_t level)
{
    return MinMaxLevels::FIRST_SHIFT + static_cast<unsigned>(level);
}

// Collects samples in stream order.
struct Pick
{
    MinMax        found;
    std::uint64_t nan  = MinMax::NONE;
    double        vmin = 0.0;
    double        vmax = 0.0;

    void add(std::uint64_t i, double v)
    {
        if (std::isnan(v))
        {
            if (nan == MinMax::NONE)
                nan = i;
            return;
        }
        if (found.lo == MinMax::NONE || v < vmin)
        {
            found.lo = i;
            vmin     = v;
        }
        if (found.hi == MinMax::NONE || v > vmax)
        {
            found.hi = i;
            vmax     = v;
        }
    }

    [[nodiscard]] MinMax result() const
    {
        return found.lo == MinMax::NONE ? MinMax{nan, nan} : found;
    }
};

}   // namespace

void MinMaxLevels::clear()
{
    levels_.clear();
    begin_ = 0;
    end_   = 0;
}

std::size_t MinMaxLevels::memory_bytes() const
{
    std::size_t total = 0;
    for (const Level& level : levels_)
        total += level.entries.size() * sizeof(Entry);
    return total;
}

void MinMaxLevels::update(const Column& column)
{
    const std::uint64_t begin = column.first_index();
    const std::uint64_t end   = begin + column.size();

    if (begin != begin_)
    {
        for (std::size_t k = 0; k < levels_.size(); ++k)
        {
            Level&              level = levels_[k];
            const std::uint64_t first = begin >> shift_of(k);
            const auto gone = std::min<std::uint64_t>(first - level.first, level.entries.size());
            level.entries.erase(level.entries.begin(),
                                level.entries.begin() + static_cast<std::ptrdiff_t>(gone));
            level.first = first;
        }
        begin_ = begin;
    }
    if (end == end_ || begin == end)
        return;
    const std::uint64_t changed = std::max(end_, begin);
    end_                        = end;

    // A bucket that starts before `begin` has lost samples.  find() never uses
    // it, so what it holds does not matter; buckets above it leave it out.
    for (std::size_t k = 0; k < MAX_LEVELS; ++k)
    {
        const unsigned shift = shift_of(k);
        if (k == levels_.size())
        {
            if (k > 0 && (begin >> (shift - 1)) == ((end - 1) >> (shift - 1)))
                break;   // one bucket below: nothing to combine
            levels_.push_back({.first = begin >> shift, .entries = {}});
        }
        Level&              level = levels_[k];
        std::uint64_t       b     = level.entries.empty() ? level.first : changed >> shift;
        const std::uint64_t last  = (end - 1) >> shift;
        for (; b <= last; ++b)
        {
            const std::uint64_t start = b << shift;
            Pick                pick;
            if (k == 0)
            {
                const std::uint64_t stop = std::min(start + (std::uint64_t{1} << shift), end);
                for (std::uint64_t i = std::max(start, begin); i < stop; ++i)
                    pick.add(i, column[i - begin]);
            }
            else
            {
                const Level& below = levels_[k - 1];
                for (std::uint64_t c = 2 * b; c < 2 * b + 2; ++c)
                {
                    const std::uint64_t child = c << (shift - 1);
                    if (child < begin || c - below.first >= below.entries.size())
                        continue;
                    const Entry e = below.entries[c - below.first];
                    for (std::uint32_t at : {std::min(e.lo, e.hi), std::max(e.lo, e.hi)})
                        pick.add(child + at, column[child + at - begin]);
                }
            }
            const MinMax m = pick.result();
            Entry        entry{0, 0};
            if (m.lo != MinMax::NONE)
                entry = {static_cast<std::uint32_t>(m.lo - start),
                         static_cast<std::uint32_t>(m.hi - start)};
            if (b - level.first < level.entries.size())
                level.entries[b - level.first] = entry;
            else
                level.entries.push_back(entry);
        }
    }
}

MinMax MinMaxLevels::find(const Column& column, std::uint64_t begin, std::uint64_t end) const
{
    const std::uint64_t base = column.first_index();
    Pick                pick;
    for (std::uint64_t at = begin; at < end;)
    {
        // The largest bucket that starts here and holds nothing past the end.
        const Entry*  entry = nullptr;
        std::uint64_t next  = at;
        for (std::size_t k = 0; k < levels_.size(); ++k)
        {
            const std::uint64_t size = std::uint64_t{1} << shift_of(k);
            const std::uint64_t stop = std::min(at + size, end_);
            if ((at & (size - 1)) != 0 || at >= end_ || stop > end)
                break;
            entry = &levels_[k].entries[(at >> shift_of(k)) - levels_[k].first];
            next  = stop;
        }
        if (entry)
        {
            for (std::uint32_t i : {std::min(entry->lo, entry->hi), std::max(entry->lo, entry->hi)})
                pick.add(at + i, column[at + i - base]);
            at = next;
            continue;
        }
        constexpr std::uint64_t MASK = (std::uint64_t{1} << FIRST_SHIFT) - 1;
        next                         = std::min(end, (at | MASK) + 1);
        for (; at < next; ++at)
            pick.add(at, column[at - base]);
    }
    return pick.result();
}

}   // namespace spectra::data
