#pragma once

// What a 2D axes draws around its series: grid lines, border and tick marks, in
// figure pixels.  The renderer (render/render_geometry.cpp) and the vector
// export (io/vector_scene.cpp) both draw these lines, each in its own order,
// colours and clip.

#include <cstdint>
#include <vector>

#include "draw/data_map.hpp"

namespace spectra
{

class Axes;

// The map from data to figure pixels of the axes' current view.
DataMap2D axes_data_map(const Axes& axes);

// A horizontal or vertical line.
struct FrameLine
{
    double x0, y0, x1, y1;
};

struct GridLines
{
    std::vector<FrameLine> major;
    std::vector<FrameLine> minor;   // empty without Axes::minor_grid
};

// The grid of an axes with Axes::grid_enabled(); empty otherwise.
GridLines grid_lines(const Axes& axes, const DataMap2D& map);

enum class BorderKind : uint8_t
{
    None,
    LeftBottom,   // despined
    Box,
};

struct AxesFrame
{
    BorderKind border = BorderKind::None;
    // The right edge, drawn by a twinx() twin whose host is despined.
    bool right_edge = false;
    // From the plot edge outwards (inwards with TickDirection::In).
    std::vector<FrameLine> ticks;
};

AxesFrame axes_frame(const Axes& axes, const DataMap2D& map);

}   // namespace spectra
