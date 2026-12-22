#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "data/column.hpp"

namespace spectra::data
{

/// Where the smallest and the largest value of a range of samples are, as stream
/// indices (Column::first_index() + position).  The first of equal values counts.
/// Both are the first sample if every value is NaN.
struct MinMax
{
    static constexpr std::uint64_t NONE = ~std::uint64_t{0};

    std::uint64_t lo = NONE;
    std::uint64_t hi = NONE;
};

/// Min/max summaries of a column in buckets of 8, 16, 32 ... samples.
///
/// Buckets are aligned to the stream index, not to the x range: an append
/// changes only the last bucket of each level, a front erase only drops buckets,
/// and a bucket shows the same two samples however the view moves.
class MinMaxLevels
{
   public:
    /// log2 of the bucket size of level 0.
    static constexpr unsigned FIRST_SHIFT = 3;

    void clear();
    /// Takes in what was appended to and erased from @p column since the last
    /// call.  After Column::clear() call clear() first.
    void update(const Column& column);

    [[nodiscard]] std::size_t level_count() const { return levels_.size(); }
    [[nodiscard]] std::size_t memory_bytes() const;

    /// Minimum and maximum of the samples with stream index in [begin, end),
    /// which must be in @p column.  Levels that do not exist are replaced by
    /// reading samples, so the answer is the same without them.
    [[nodiscard]] MinMax find(const Column& column, std::uint64_t begin, std::uint64_t end) const;

   private:
    struct Entry
    {
        std::uint32_t lo;   // from the start of the bucket
        std::uint32_t hi;
    };
    struct Level
    {
        std::uint64_t     first = 0;   // number of the bucket in entries[0]
        std::deque<Entry> entries;
    };

    std::vector<Level> levels_;
    std::uint64_t      begin_ = 0;   // stream indices the levels cover
    std::uint64_t      end_   = 0;
};

}   // namespace spectra::data
