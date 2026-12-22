#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <span>

#include "data/column.hpp"

namespace spectra::data
{

/// Samples to read as doubles, wherever they are: in an array of floats or in a
/// column.  Borrows them, like a span.
class SampleView
{
   public:
    SampleView() = default;
    template <std::convertible_to<std::span<const float>> Floats>
    SampleView(const Floats& values) : floats_(values), size_(floats_.size())
    {
    }
    SampleView(const Column& column) : size_(column.size())
    {
        if (column.chunk_count() == 1 && !column.has_doubles())
            floats_ = column.chunk(0).floats;
        else if (size_ > 0)
            column_ = &column;
    }

    [[nodiscard]] std::size_t size() const { return size_; }
    [[nodiscard]] bool        empty() const { return size_ == 0; }
    /// False for a view of nothing.
    explicit operator bool() const { return size_ > 0; }

    [[nodiscard]] double operator[](std::size_t i) const
    {
        return column_ ? (*column_)[first_ + i] : static_cast<double>(floats_[i]);
    }

    [[nodiscard]] SampleView subview(std::size_t offset, std::size_t count) const
    {
        SampleView v = *this;
        v.size_      = count;
        if (column_)
            v.first_ += offset;
        else
            v.floats_ = floats_.subspan(offset, count);
        return v;
    }
    [[nodiscard]] SampleView first(std::size_t count) const { return subview(0, count); }

    /// True when the samples are one array of floats: floats() then has them.
    [[nodiscard]] bool                   contiguous() const { return column_ == nullptr; }
    [[nodiscard]] std::span<const float> floats() const { return floats_; }
    [[nodiscard]] bool has_doubles() const { return column_ && column_->has_doubles(); }

    /// Calls f(std::span<const float> or std::span<const double>, index of its
    /// first sample) for the runs that make up samples [begin, end).
    template <typename F>
    void for_each_run(std::size_t begin, std::size_t end, F&& f) const
    {
        end = std::min(end, size_);
        if (begin >= end)
            return;
        if (column_)
            column_->for_each_run(first_ + begin,
                                  first_ + end,
                                  [&](auto run, std::size_t at) { f(run, at - first_); });
        else
            f(floats_.subspan(begin, end - begin), begin);
    }

    /// First sample that is not below (not above) @p v, or size().  The samples
    /// must be in ascending order.
    [[nodiscard]] std::size_t lower_bound(double v) const
    {
        return partition([v](double s) { return s < v; });
    }
    [[nodiscard]] std::size_t upper_bound(double v) const
    {
        return partition([v](double s) { return s <= v; });
    }

   private:
    template <typename Before>
    [[nodiscard]] std::size_t partition(Before&& before) const
    {
        std::size_t lo = 0;
        std::size_t hi = size_;
        while (lo < hi)
        {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (before((*this)[mid]))
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    }

    std::span<const float> floats_;
    const Column*          column_ = nullptr;   // instead of floats_
    std::size_t            first_  = 0;         // in column_
    std::size_t            size_   = 0;
};

}   // namespace spectra::data
