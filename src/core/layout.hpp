#pragma once

#include <spectra/series.hpp>
#include <vector>

namespace spectra
{

// Margins in pixels around a plot area or a grid of them.
struct Margins
{
    float left   = 60.0f;
    float right  = 40.0f;
    float bottom = 50.0f;
    float top    = 40.0f;
};

// Spacing of a subplot grid laid out by compute_grid_layout(): outer margins
// around the whole grid and the gaps between neighbouring plot areas.
struct GridSpacing
{
    Margins            outer;
    std::vector<float> col_gaps;   // cols - 1 entries: gap right of column c (pixels)
    std::vector<float> row_gaps;   // rows - 1 entries: gap below row r (pixels)
    // Height of the plot areas of row r where it is not 0 (pixels); the other rows
    // share what is left.
    std::vector<float> row_heights = {};
};

// Plot areas of a rows x cols grid filling the content region (origin_x,
// origin_y, width, height) minus spacing.outer, separated by spacing's gaps
// (missing entries count as 0).  All plot areas share one width and, but for
// spacing.row_heights, one height, which is at least min_subplot_height: the
// rows may grow past the region, which then scrolls.  actual_content_height receives the total
// height.  Row-major, row 0 at the top.
std::vector<Rect> compute_grid_layout(float              width,
                                      float              height,
                                      int                rows,
                                      int                cols,
                                      const GridSpacing& spacing,
                                      float              origin_x              = 0.0f,
                                      float              origin_y              = 0.0f,
                                      float              min_subplot_height    = 0.0f,
                                      float*             actual_content_height = nullptr);

}   // namespace spectra
