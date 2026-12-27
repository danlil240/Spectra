#pragma once

// running_window.hpp — a value of the samples in a window that moves along a
// series: push() a sample that enters it, pop() the oldest one.  The mean, the
// spread, the lowest and highest value, and the median.
//
// Nothing is ever subtracted from a sum: however long the series is and however
// large a value that has passed was, the result is that of the samples in the
// window.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <vector>

namespace spectra::data
{

// What a RunningWindow keeps of a part of its samples.  value() is NaN when
// they have none.
struct WindowMean
{
    double count = 0.0;
    double mean  = 0.0;

    static WindowMean of(double v) { return {1.0, v}; }
    void              add(const WindowMean& o)
    {
        count += o.count;
        if (o.count > 0.0)
            mean += (o.mean - mean) * (o.count / count);
    }
    [[nodiscard]] double value() const
    {
        return count > 0.0 ? mean : std::numeric_limits<double>::quiet_NaN();
    }
};

// The sample standard deviation (n - 1), as the statistics of a series have it.
struct WindowDeviation
{
    double count   = 0.0;
    double mean    = 0.0;
    double squares = 0.0;   // of the distances from the mean

    static WindowDeviation of(double v) { return {1.0, v, 0.0}; }
    void                   add(const WindowDeviation& o)
    {
        if (o.count == 0.0)
            return;
        const double all   = count + o.count;
        const double delta = o.mean - mean;
        squares += o.squares + delta * delta * (count * o.count / all);
        mean += delta * (o.count / all);
        count = all;
    }
    [[nodiscard]] double value() const
    {
        return count > 1.0 ? std::sqrt(squares / (count - 1.0))
                           : std::numeric_limits<double>::quiet_NaN();
    }
};

struct WindowMin
{
    double lowest = std::numeric_limits<double>::infinity();

    static WindowMin     of(double v) { return {v}; }
    void                 add(const WindowMin& o) { lowest = std::min(lowest, o.lowest); }
    [[nodiscard]] double value() const { return lowest; }
};

struct WindowMax
{
    double highest = -std::numeric_limits<double>::infinity();

    static WindowMax     of(double v) { return {v}; }
    void                 add(const WindowMax& o) { highest = std::max(highest, o.highest); }
    [[nodiscard]] double value() const { return highest; }
};

// The samples are in two parts.  The older ones have, each, what it and all
// after it in that part give: leaving takes the last of these away.  When there
// are none left, the newer part becomes the older one.  So a sample is added
// up twice at most.
template <typename Part>
class RunningWindow
{
   public:
    void push(double v)
    {
        newer_.push_back(v);
        newer_sum_.add(Part::of(v));
    }

    void pop()
    {
        if (older_.empty())
        {
            Part sum;
            older_.reserve(newer_.size());
            for (std::size_t i = newer_.size(); i-- > 0;)
            {
                sum.add(Part::of(newer_[i]));
                older_.push_back(sum);
            }
            newer_.clear();
            newer_sum_ = Part{};
        }
        if (!older_.empty())
            older_.pop_back();
    }

    [[nodiscard]] double value() const
    {
        Part sum = older_.empty() ? Part{} : older_.back();
        sum.add(newer_sum_);
        return sum.value();
    }

    [[nodiscard]] std::size_t size() const { return older_.size() + newer_.size(); }

   private:
    std::vector<Part>   older_;   // the oldest sample last
    std::vector<double> newer_;
    Part                newer_sum_;
};

// The median; of an even number of samples the mean of the two in the middle.
class RunningMedian
{
   public:
    void push(double v)
    {
        const Entry e{v, first_ + static_cast<std::int64_t>(in_low_.size())};
        const bool  low = low_count_ > 0 ? v <= low_.front().value : false;
        in_low_.push_back(low);
        put(low, e);
        balance();
    }

    void pop()
    {
        if (in_low_.empty())
            return;
        --(in_low_.front() ? low_count_ : high_count_);
        in_low_.pop_front();
        ++first_;
        balance();
    }

    [[nodiscard]] double value() const
    {
        if (in_low_.empty())
            return std::numeric_limits<double>::quiet_NaN();
        if (low_count_ > high_count_)
            return low_.front().value;
        const double a = low_.front().value;
        return a + (high_.front().value - a) * 0.5;
    }

    [[nodiscard]] std::size_t size() const { return in_low_.size(); }

   private:
    struct Entry
    {
        double       value;
        std::int64_t id;   // counts the samples pushed
    };
    // Two heaps: the lower half with its highest value in front, the upper half
    // with its lowest.  A sample that left the window stays in its heap until it
    // comes to the front, or until such samples are most of the heap.
    static bool below(const Entry& a, const Entry& b) { return a.value < b.value; }
    static bool above(const Entry& a, const Entry& b) { return a.value > b.value; }

    void put(bool low, const Entry& e)
    {
        auto& heap = low ? low_ : high_;
        heap.push_back(e);
        std::push_heap(heap.begin(), heap.end(), low ? below : above);
        ++(low ? low_count_ : high_count_);
    }

    Entry take(bool low)
    {
        auto& heap = low ? low_ : high_;
        std::pop_heap(heap.begin(), heap.end(), low ? below : above);
        const Entry e = heap.back();
        heap.pop_back();
        return e;
    }

    // Takes samples that left the window off the front.
    void clean(bool low)
    {
        auto&             heap = low ? low_ : high_;
        const std::size_t live = low ? low_count_ : high_count_;
        const auto        gone = [this](const Entry& e) { return e.id < first_; };
        if (heap.size() > 2 * live + 64)
        {
            std::erase_if(heap, gone);
            std::make_heap(heap.begin(), heap.end(), low ? below : above);
        }
        while (!heap.empty() && gone(heap.front()))
            take(low);
    }

    void move(bool from_low)
    {
        const Entry e = take(from_low);
        --(from_low ? low_count_ : high_count_);
        in_low_[static_cast<std::size_t>(e.id - first_)] = !from_low;
        put(!from_low, e);
        clean(from_low);
    }

    // The lower half has as many samples as the upper one, or one more.
    void balance()
    {
        clean(true);
        clean(false);
        while (low_count_ > high_count_ + 1)
            move(true);
        while (high_count_ > low_count_)
            move(false);
    }

    std::vector<Entry> low_;
    std::vector<Entry> high_;
    std::size_t        low_count_  = 0;   // without those that left the window
    std::size_t        high_count_ = 0;
    std::int64_t       first_      = 0;   // id of the oldest sample in the window
    std::deque<bool>   in_low_;           // of each sample in the window, which heap
};

}   // namespace spectra::data
