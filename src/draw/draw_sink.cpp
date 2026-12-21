// draw_sink.cpp - default implementations of the DrawSink convenience calls.

#include "draw/draw_sink.hpp"

#include <algorithm>
#include <cmath>

namespace spectra
{

// Map every point of the series to pixels and use_marker() it, with the same
// filtering the scene emitters apply: skip non-finite samples, drop points
// outside the viewport plus the margin.
void DrawSink::marker_series(int indent, int marker, const MarkerSeries& m, const VectorStyle& s)
{
    const size_t n = std::min(m.x.size(), m.y.size());
    for (size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(m.x[i]) || !std::isfinite(m.y[i]))
            continue;
        const double px = m.map.map_x(m.x_offset + m.x[i]);
        const double py = m.map.map_y(m.y_offset + m.y[i]);
        if (px < m.map.vp_x - m.margin || px > m.map.vp_x + m.map.vp_w + m.margin
            || py < m.map.vp_y - m.margin || py > m.map.vp_y + m.map.vp_h + m.margin)
            continue;
        use_marker(indent, marker, px, py, s);
    }
}

}   // namespace spectra