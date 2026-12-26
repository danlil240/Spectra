#include "data/line_decimation.hpp"

#include <cmath>
#include <limits>

#include "data/float_scan.hpp"

namespace spectra::data
{

namespace
{

// Lowest and highest value of a run and where they are first; false when a value
// is not finite.
bool run_extrema(std::span<const float> run, double& mn, double& mx, size_t& at_mn, size_t& at_mx)
{
    float lo = 0.0f, hi = 0.0f;
    if (!finite_min_max(run, lo, hi))
        return false;
    // The run is small enough to still be in cache for this second look.
    first_index_of(run, lo, hi, at_mn, at_mx);
    mn = lo;
    mx = hi;
    return true;
}

bool run_extrema(std::span<const double> run, double& mn, double& mx, size_t& at_mn, size_t& at_mx)
{
    mn = mx = run[0];
    at_mn = at_mx = 0;
    bool finite   = true;
    for (size_t i = 0; i < run.size(); ++i)
    {
        const double v = run[i];
        finite &= std::isfinite(v);
        if (v < mn)
        {
            mn    = v;
            at_mn = i;
        }
        if (v > mx)
        {
            mx    = v;
            at_mx = i;
        }
    }
    return finite;
}

template <typename T>
void expand(std::span<const T> x,
            std::span<const T> y,
            DrawStyle          style,
            std::vector<T>&    out_x,
            std::vector<T>&    out_y)
{
    const size_t n = std::min(x.size(), y.size());
    if (n == 0)
        return;
    const size_t total = step_vertex_count(n, style);
    out_x.reserve(out_x.size() + total);
    out_y.reserve(out_y.size() + total);

    for (size_t i = 0; i < n; ++i)
    {
        out_x.push_back(x[i]);
        out_y.push_back(y[i]);
        if (i + 1 == n)
            break;
        switch (style)
        {
            case DrawStyle::StepsPre:
                out_x.push_back(x[i]);
                out_y.push_back(y[i + 1]);
                break;
            case DrawStyle::StepsPost:
                out_x.push_back(x[i + 1]);
                out_y.push_back(y[i]);
                break;
            case DrawStyle::StepsMid:
            {
                const T mid = x[i] + (x[i + 1] - x[i]) * T(0.5);
                out_x.push_back(mid);
                out_y.push_back(y[i]);
                out_x.push_back(mid);
                out_y.push_back(y[i + 1]);
                break;
            }
            case DrawStyle::Default:
                break;
        }
    }
}

}   // namespace

M4Extrema m4_extrema(const SampleView& y, size_t begin, size_t end)
{
    M4Extrema e;
    double    lowest = 0.0, highest = 0.0;
    y.for_each_run(begin,
                   end,
                   [&](auto run, size_t at)
                   {
                       double mn = 0.0, mx = 0.0;
                       size_t at_mn = 0, at_mx = 0;
                       if (!e.finite || !run_extrema(run, mn, mx, at_mn, at_mx))
                       {
                           e.finite = false;
                           return;
                       }
                       if (at == begin || mn < lowest)
                       {
                           lowest = mn;
                           e.lo   = static_cast<uint32_t>(at + at_mn);
                       }
                       if (at == begin || mx > highest)
                       {
                           highest = mx;
                           e.hi    = static_cast<uint32_t>(at + at_mx);
                       }
                   });
    return e;
}

void M4Blocks::follow(uint64_t edition, uint64_t first)
{
    if (edition != edition_ || first < first_)
        blocks_.clear();
    first_pass_ = edition != edition_;
    edition_    = edition;
    first_      = first;
    if (blocks_.empty())
    {
        first_block_ = first / BLOCK;
        return;
    }
    // Forget the blocks of erased samples now and then: moving the rest costs.
    const uint64_t gone = first / BLOCK - first_block_;
    if (gone > blocks_.size() / 2)
    {
        blocks_.erase(blocks_.begin(),
                      blocks_.begin()
                          + static_cast<std::ptrdiff_t>(std::min<uint64_t>(gone, blocks_.size())));
        first_block_ = first / BLOCK;
    }
}

M4Extrema M4Blocks::extrema(const SampleView& y, size_t begin, size_t end)
{
    // Whole blocks inside [begin, end), by stream index.
    const uint64_t block     = (first_ + begin + BLOCK - 1) / BLOCK;
    const uint64_t block_end = (first_ + end) / BLOCK;
    if (edition_ == 0 || first_pass_ || block_end < block + 2)
        return m4_extrema(y, begin, end);

    M4Extrema  e{.lo = static_cast<uint32_t>(begin), .hi = static_cast<uint32_t>(begin)};
    double     lowest = std::numeric_limits<double>::infinity(), highest = -lowest;
    const auto add = [&](double mn, double mx, size_t lo, size_t hi)
    {
        if (mn < lowest)
        {
            lowest = mn;
            e.lo   = static_cast<uint32_t>(lo);
        }
        if (mx > highest)
        {
            highest = mx;
            e.hi    = static_cast<uint32_t>(hi);
        }
    };
    const auto scan = [&](size_t from, size_t to)
    {
        if (from == to)
            return true;
        const M4Extrema part = m4_extrema(y, from, to);
        if (part.finite)
            add(y[part.lo], y[part.hi], part.lo, part.hi);
        return part.finite;
    };

    const auto position = [&](uint64_t b) { return static_cast<size_t>(b * BLOCK - first_); };
    if (blocks_.size() < block_end - first_block_)
        blocks_.resize(block_end - first_block_);
    e.finite = scan(begin, position(block));
    for (uint64_t b = block; b < block_end && e.finite; ++b)
    {
        Block&       s  = blocks_[b - first_block_];
        const size_t at = position(b);
        if (!s.known)
        {
            const M4Extrema part = m4_extrema(y, at, at + BLOCK);
            s.known              = true;
            s.finite             = part.finite;
            if (part.finite)
                s = {y[part.lo],
                     y[part.hi],
                     static_cast<uint16_t>(part.lo - at),
                     static_cast<uint16_t>(part.hi - at),
                     true,
                     true};
        }
        e.finite = s.finite;
        add(s.lowest, s.highest, at + s.lo, at + s.hi);
    }
    if (e.finite)
        e.finite = scan(position(block_end), end);
    return e;
}

void expand_steps(std::span<const float> x,
                  std::span<const float> y,
                  DrawStyle              style,
                  std::vector<float>&    out_x,
                  std::vector<float>&    out_y)
{
    expand(x, y, style, out_x, out_y);
}

void expand_steps(std::span<const double> x,
                  std::span<const double> y,
                  DrawStyle               style,
                  std::vector<double>&    out_x,
                  std::vector<double>&    out_y)
{
    expand(x, y, style, out_x, out_y);
}

void stairs_points(std::span<const float> values,
                   std::span<const float> edges,
                   std::vector<float>&    out_x,
                   std::vector<float>&    out_y)
{
    out_x.clear();
    out_y.clear();
    if (values.empty() || edges.size() != values.size() + 1)
        return;
    out_x.assign(edges.begin(), edges.end());
    out_y.assign(values.begin(), values.end());
    out_y.push_back(values.back());
}

}   // namespace spectra::data
