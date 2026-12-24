#include "render/line_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace spectra
{

void build_line_dash_phase(std::span<const float> xy,
                           double                 px_per_unit_x,
                           double                 px_per_unit_y,
                           double                 period,
                           std::vector<float>&    out,
                           double                 start)
{
    const size_t n = xy.size() / 2;
    out.resize(n * 3);
    const bool wrap = period > 0.0 && std::isfinite(period);
    if (wrap)
        start -= period * std::floor(start / period);
    double phase = start;
    bool   have  = false;   // previous point finite
    double px = 0.0, py = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        const float x  = xy[2 * i];
        const float y  = xy[2 * i + 1];
        const bool  ok = std::isfinite(x) && std::isfinite(y);
        if (!ok)
        {
            phase = start;
            have  = false;
        }
        else if (have)
        {
            const double dx = (static_cast<double>(x) - px) * px_per_unit_x;
            const double dy = (static_cast<double>(y) - py) * px_per_unit_y;
            phase += std::sqrt(dx * dx + dy * dy);
            if (wrap)
                phase = std::fmod(phase, period);
        }
        else
        {
            phase = start;
            have  = true;
        }
        if (ok)
        {
            px = x;
            py = y;
        }
        out[3 * i]     = x;
        out[3 * i + 1] = y;
        out[3 * i + 2] = static_cast<float>(phase);
    }
}

double dash_phase_shift(std::span<const float> xy,
                        LineScale              from,
                        LineScale              to,
                        double                 centre_x,
                        double                 centre_y)
{
    double best  = std::numeric_limits<double>::infinity();
    double shift = 0.0;
    double arc   = 0.0;   // of this run up to the previous point: old minus new length
    bool   have  = false;
    double px = 0.0, py = 0.0;
    for (size_t i = 0; i + 1 < xy.size(); i += 2)
    {
        const double x = xy[i];
        const double y = xy[i + 1];
        if (!std::isfinite(x) || !std::isfinite(y))
        {
            arc  = 0.0;
            have = false;
            continue;
        }
        if (have)
        {
            const double dx   = (x - px) * to.x;
            const double dy   = (y - py) * to.y;
            const double cx   = (centre_x - px) * to.x;
            const double cy   = (centre_y - py) * to.y;
            const double len2 = dx * dx + dy * dy;
            const double t    = len2 > 0.0 ? std::clamp((cx * dx + cy * dy) / len2, 0.0, 1.0) : 0.0;
            const double dist = std::hypot(cx - dx * t, cy - dy * t);
            const double change =
                std::hypot((x - px) * from.x, (y - py) * from.y) - std::sqrt(len2);
            if (dist < best)
            {
                best  = dist;
                shift = arc + change * t;
            }
            arc += change;
        }
        px   = x;
        py   = y;
        have = true;
    }
    return std::isfinite(shift) ? shift : 0.0;
}

}   // namespace spectra
