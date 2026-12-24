#pragma once

// Bounding boxes of the samples of a series, a block of samples each: a search
// near the pointer skips the blocks that are too far away.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <spectra/math3d.hpp>
#include <vector>

#include "data/sample_view.hpp"
#include "ui/overlay/axis_mapping.hpp"

namespace spectra
{

struct SampleBox
{
    static constexpr double INF = std::numeric_limits<double>::infinity();

    vec3        lo{INF, INF, INF};
    vec3        hi{-INF, -INF, -INF};
    std::size_t end = 0;   // it was made of its block up to here, 0 = not made yet

    void add(const vec3& p)
    {
        lo = vec3_min(lo, p);
        hi = vec3_max(hi, p);
    }
    [[nodiscard]] bool empty() const { return !(lo.x <= hi.x); }
};

/// What is known of each block of samples of one series, made when it is needed.
/// Blocks are counted in the stream of appended samples, so an append or a trim
/// keeps the others.
template <typename Block>
struct StreamBlocks
{
    std::uint64_t      series  = 0;       // Series::instance_id()
    std::uint64_t      edition = 0;       // of the samples, see StreamPosition
    bool               used    = false;   // in the search that runs now
    bool               fresh   = true;    // not in a search before this one
    std::uint64_t      first   = 0;       // number of list[0]
    std::vector<Block> list;

    /// @p count blocks from block @p begin on, the first one that still has
    /// samples.
    std::span<Block> blocks(std::uint64_t begin, std::size_t count)
    {
        if (begin < first || begin - first > list.size())
            list.clear();
        else
            list.erase(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(begin - first));
        first = begin;
        list.resize(count);
        return list;
    }
};

/// The blocks of the series in the last search.
template <typename Block>
class BlockCache
{
   public:
    StreamBlocks<Block>& of(std::uint64_t series, std::uint64_t edition)
    {
        auto it = std::ranges::find(all_, series, &StreamBlocks<Block>::series);
        if (it == all_.end())
            it = all_.insert(it, {.series = series, .edition = edition, .list = {}});
        if (it->edition != edition)
            *it = {.series = series, .edition = edition, .list = {}};
        it->used = true;
        return *it;
    }
    void begin_search()
    {
        for (auto& b : all_)
        {
            b.used  = false;
            b.fresh = false;
        }
    }
    void drop_unused()
    {
        std::erase_if(all_, [](const auto& b) { return !b.used; });
    }
    /// Takes the blocks that @p other has and this one has not.
    void merge(BlockCache&& other)
    {
        for (auto& b : other.all_)
            if (std::ranges::find(all_, b.series, &StreamBlocks<Block>::series) == all_.end())
                all_.push_back(std::move(b));
        other.all_.clear();
    }

   private:
    std::vector<StreamBlocks<Block>> all_;
};
using SampleBoxCache = BlockCache<SampleBox>;

/// How much work a search may still do, in steps of about 10 ns.  A search on a
/// worker thread has no such limit, but stops when it is told to.
class SearchEffort
{
   public:
    SearchEffort() = default;
    explicit SearchEffort(std::size_t steps) : left_(steps) {}
    explicit SearchEffort(const std::atomic<bool>& stop) : stop_(&stop) {}

    /// False: give up.
    [[nodiscard]] bool take(std::size_t steps)
    {
        used_ += steps;
        return build(steps);
    }
    /// The same for work that the next search has not to do again.
    [[nodiscard]] bool build(std::size_t steps)
    {
        if (stop_ != nullptr && stop_->load(std::memory_order_relaxed))
            return false;
        if (steps > left_)
            return false;
        left_ -= stop_ != nullptr ? 0 : steps;
        return true;
    }
    [[nodiscard]] std::size_t used() const { return used_; }

   private:
    std::size_t              used_ = 0;
    std::size_t              left_ = std::numeric_limits<std::size_t>::max();
    const std::atomic<bool>* stop_ = nullptr;
};

/// Squared distance in pixels from (cx, cy) to @p box (0 inside), infinite when
/// nothing of the box can be drawn.
inline double distance2_to_box(const AxisMapping& map,
                               const SampleBox&   box,
                               double             x_offset,
                               double             y_offset,
                               double             cx,
                               double             cy)
{
    constexpr double INF = SampleBox::INF;
    if (box.empty() || !map.x_drawable(box.hi.x + x_offset) || !map.y_drawable(box.hi.y + y_offset))
        return INF;
    // Distance of c to what lies between two edges on the screen.
    const auto outside = [](double a, double b, double c)
    {
        const auto [lo, hi] = std::minmax(a, b);
        return c < lo ? lo - c : (c > hi ? c - hi : 0.0);
    };
    const double x0 = box.lo.x + x_offset;
    const double y0 = box.lo.y + y_offset;
    // A log axis has no place for a lower edge at or below zero: it is
    // infinitely far out, on the side of the small values.
    const double left = map.x_drawable(x0)                             ? map.to_screen_x(x0)
                        : map.to_screen_x(1.0) < map.to_screen_x(10.0) ? -INF
                                                                       : INF;
    const double base = map.y_drawable(y0)                             ? map.to_screen_y(y0)
                        : map.to_screen_y(1.0) < map.to_screen_y(10.0) ? -INF
                                                                       : INF;
    const double dx   = outside(left, map.to_screen_x(box.hi.x + x_offset), cx);
    const double dy   = outside(base, map.to_screen_y(box.hi.y + y_offset), cy);
    return dx * dx + dy * dy;
}

}   // namespace spectra
