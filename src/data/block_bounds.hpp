#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>

#include "data/column.hpp"

namespace spectra::data
{

/// Extent of the finite values of a column.  `min_positive` is the smallest
/// value v with v + offset > 0, for an axis that shows v + offset.
struct Bounds
{
    bool   has          = false;
    bool   has_positive = false;
    double min          = 0.0;
    double max          = 0.0;
    double min_positive = 0.0;

    void add(double v, double offset);
    void add(const Bounds& other);
};

/// Keeps the bounds of a column that grows at the end and loses old samples at
/// the front, from blocks of BLOCK samples: only the blocks at the two ends are
/// read again.
class BlockBounds
{
   public:
    static constexpr std::size_t BLOCK = 4096;

    /// Bounds of @p column now.  Call clear() first when samples were replaced or
    /// removed at the end.
    const Bounds& update(const Column& column, double offset);
    /// The same for its samples at the positions [lo, hi).
    Bounds range(const Column& column, double offset, std::size_t lo, std::size_t hi);
    void   clear();

   private:
    std::deque<Bounds> blocks_;
    Bounds             total_;
    std::uint64_t      begin_  = 0;   // stream indices the blocks cover
    std::uint64_t      end_    = 0;
    double             offset_ = 0.0;
};

}   // namespace spectra::data
