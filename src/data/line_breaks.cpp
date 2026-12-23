#include "data/line_breaks.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace spectra::data
{

void LineBreaks::clear()
{
    at_.clear();
    widths_.clear();
    levels_.clear();
    end_  = 0;
    nan_  = MinMax::NONE;
    last_ = MinMax::NONE;
}

std::size_t LineBreaks::memory_bytes() const
{
    return at_.size() * sizeof(std::uint64_t) + widths_.memory_bytes() + levels_.memory_bytes();
}

void LineBreaks::update(const Column& x, const Column& y)
{
    const std::uint64_t first = y.first_index();

    // Without the sample before it, a break separates nothing any more.
    const auto gone = std::upper_bound(at_.begin(), at_.end(), first);
    widths_.erase_front(static_cast<std::size_t>(gone - at_.begin()));
    at_.erase(at_.begin(), gone);
    if (last_ != MinMax::NONE && last_ < first)
        last_ = MinMax::NONE;

    y.for_each_run(static_cast<std::size_t>(std::max(end_, first) - first),
                   y.size(),
                   [&](auto run, std::size_t begin)
                   {
                       for (std::size_t k = 0; k < run.size(); ++k)
                       {
                           const std::uint64_t i = first + begin + k;
                           if (std::isnan(run[k]))
                           {
                               if (nan_ == MinMax::NONE)
                                   nan_ = i;
                               continue;
                           }
                           if (nan_ != MinMax::NONE && last_ != MinMax::NONE)
                           {
                               at_.push_back(nan_);
                               widths_.push_back(std::abs(x[i - first] - x[last_ - first]));
                           }
                           nan_  = MinMax::NONE;
                           last_ = i;
                       }
                   });
    end_ = first + y.size();
    levels_.update(widths_);
}

std::vector<std::uint64_t> LineBreaks::wider_than(double        width,
                                                  std::uint64_t begin,
                                                  std::uint64_t end,
                                                  std::size_t   max) const
{
    std::vector<std::uint64_t> out;
    const auto                 position = [&](std::uint64_t i)
    {
        return widths_.first_index()
               + static_cast<std::uint64_t>(std::lower_bound(at_.begin(), at_.end(), i)
                                            - at_.begin());
    };
    // The widest of a range, then the ranges on both sides of it.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges{{position(begin), position(end)}};
    while (!ranges.empty() && out.size() < max)
    {
        const auto [from, to] = ranges.back();
        ranges.pop_back();
        if (from >= to)
            continue;
        const std::uint64_t widest = levels_.find(widths_, from, to).hi;
        const auto          k      = static_cast<std::size_t>(widest - widths_.first_index());
        if (!(widths_[k] > width))
            continue;
        out.push_back(at_[k]);
        ranges.emplace_back(from, widest);
        ranges.emplace_back(widest + 1, to);
    }
    std::sort(out.begin(), out.end());
    return out;
}

}   // namespace spectra::data
