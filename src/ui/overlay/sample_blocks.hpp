#pragma once

// Bounding boxes of the samples of a series in unsorted order, a block of
// samples each: a search near the pointer skips the blocks that are too far
// away.  (Sorted samples need none, a binary search finds the place.)

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "data/sample_view.hpp"
#include "ui/overlay/axis_mapping.hpp"

namespace spectra
{

struct SampleBlocks
{
    static constexpr std::size_t BLOCK = 1024;

    // Of samples [i * BLOCK, (i + 1) * BLOCK], so with the first one of the next
    // block: the line between the two is in the box as well.
    struct Box
    {
        double x_min = std::numeric_limits<double>::infinity();
        double x_max = -std::numeric_limits<double>::infinity();
        double y_min = std::numeric_limits<double>::infinity();
        double y_max = -std::numeric_limits<double>::infinity();
    };

    std::uint64_t    series     = 0;   // Series::instance_id()
    std::uint64_t    generation = 0;   // Series::change_generation()
    std::size_t      count      = 0;
    bool             used       = false;   // in the search that runs now
    std::vector<Box> boxes;

    void build(const data::SampleView& x, const data::SampleView& y, std::size_t n)
    {
        count = n;
        boxes.assign((n + BLOCK - 1) / BLOCK, {});
        for (std::size_t b = 0; b < boxes.size(); ++b)
        {
            Box&              box = boxes[b];
            const std::size_t end = std::min(n, (b + 1) * BLOCK + 1);
            for (std::size_t i = b * BLOCK; i < end; ++i)
            {
                const double vx = x[i];
                const double vy = y[i];
                if (!std::isfinite(vx))
                    continue;
                box.x_min = std::min(box.x_min, vx);
                box.x_max = std::max(box.x_max, vx);
                // A gap in the data is reported at any height.
                const bool gap = !std::isfinite(vy);
                box.y_min =
                    std::min(box.y_min, gap ? -std::numeric_limits<double>::infinity() : vy);
                box.y_max = std::max(box.y_max, gap ? std::numeric_limits<double>::infinity() : vy);
            }
        }
    }
};

/// Squared distance in pixels from (cx, cy) to @p box (0 inside), infinite when
/// nothing of the box can be drawn.
inline double distance2_to_box(const AxisMapping&       map,
                               const SampleBlocks::Box& box,
                               double                   x_offset,
                               double                   y_offset,
                               double                   cx,
                               double                   cy)
{
    constexpr double INF = std::numeric_limits<double>::infinity();
    if (box.x_min > box.x_max || !map.x_drawable(box.x_max + x_offset)
        || !map.y_drawable(box.y_max + y_offset))
        return INF;
    // Distance of c to what lies between two edges on the screen.
    const auto outside = [](double a, double b, double c)
    {
        const auto [lo, hi] = std::minmax(a, b);
        return c < lo ? lo - c : (c > hi ? c - hi : 0.0);
    };
    const double x0 = box.x_min + x_offset;
    const double y0 = box.y_min + y_offset;
    // A log axis has no place for a lower edge at or below zero: it is
    // infinitely far out, on the side of the small values.
    const double left = map.x_drawable(x0)                             ? map.to_screen_x(x0)
                        : map.to_screen_x(1.0) < map.to_screen_x(10.0) ? -INF
                                                                       : INF;
    const double base = map.y_drawable(y0)                             ? map.to_screen_y(y0)
                        : map.to_screen_y(1.0) < map.to_screen_y(10.0) ? -INF
                                                                       : INF;
    const double dx   = outside(left, map.to_screen_x(box.x_max + x_offset), cx);
    const double dy   = outside(base, map.to_screen_y(box.y_max + y_offset), cy);
    return dx * dx + dy * dy;
}

}   // namespace spectra
