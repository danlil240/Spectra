#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "data/column.hpp"
#include "data/minmax_levels.hpp"

namespace spectra::data
{

/// Where a line is broken: the runs of NaN in y between two samples, and how
/// wide each is in x.  A min/max summary shows samples only, so a line drawn from
/// one crosses every break that shares a bucket with samples; the wide breaks
/// found here are drawn as well.
///
/// Costs memory only for data with NaN.
class LineBreaks
{
   public:
    void clear();
    /// Takes in what was appended to and erased from the columns since the last
    /// call.  After Column::clear() call clear() first.
    void update(const Column& x, const Column& y);

    /// Stream indices of the first NaN of the breaks in [begin, end) that are
    /// wider than @p width, in stream order.  At most @p max of them.
    [[nodiscard]] std::vector<std::uint64_t> wider_than(double        width,
                                                        std::uint64_t begin,
                                                        std::uint64_t end,
                                                        std::size_t   max) const;

    [[nodiscard]] std::size_t memory_bytes() const;

   private:
    std::deque<std::uint64_t> at_;                    // stream index of each break's first NaN
    Column                    widths_;                // distance in x of the samples around it
    MinMaxLevels              levels_;                // of widths_
    std::uint64_t             end_  = 0;              // stream index up to which y was read
    std::uint64_t             nan_  = MinMax::NONE;   // the run of NaN at end_
    std::uint64_t             last_ = MinMax::NONE;   // the last sample before it
};

}   // namespace spectra::data
