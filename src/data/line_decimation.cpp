#include "data/line_decimation.hpp"

#include <cmath>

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
