#include "layout.hpp"

#include <algorithm>

namespace spectra
{

std::vector<Rect> compute_grid_layout(float              width,
                                      float              height,
                                      int                rows,
                                      int                cols,
                                      const GridSpacing& spacing,
                                      float              origin_x,
                                      float              origin_y,
                                      float              min_subplot_height,
                                      float*             actual_content_height)
{
    rows     = std::max(1, rows);
    cols     = std::max(1, cols);
    auto gap = [](const std::vector<float>& gaps, int i)
    { return i >= 0 && static_cast<size_t>(i) < gaps.size() ? std::max(0.0f, gaps[i]) : 0.0f; };

    float sum_col_gaps = 0.0f;
    for (int c = 0; c + 1 < cols; ++c)
        sum_col_gaps += gap(spacing.col_gaps, c);
    float sum_row_gaps = 0.0f;
    for (int r = 0; r + 1 < rows; ++r)
        sum_row_gaps += gap(spacing.row_gaps, r);

    // The rows with a height of their own, and the number of those without.
    float fixed_h = 0.0f;
    int   shared  = 0;
    for (int r = 0; r < rows; ++r)
    {
        const float h = gap(spacing.row_heights, r);
        fixed_h += h;
        shared += h > 0.0f ? 0 : 1;
    }

    const Margins& m = spacing.outer;
    const float    plot_w =
        std::max(0.0f, (width - m.left - m.right - sum_col_gaps) / static_cast<float>(cols));
    float plot_h = std::max(0.0f,
                            (height - m.top - m.bottom - sum_row_gaps - fixed_h)
                                / static_cast<float>(std::max(1, shared)));
    if (min_subplot_height > 0.0f)
        plot_h = std::max(plot_h, min_subplot_height);

    if (actual_content_height)
        *actual_content_height = std::max(
            height,
            m.top + m.bottom + sum_row_gaps + fixed_h + plot_h * static_cast<float>(shared));

    std::vector<Rect> rects;
    rects.reserve(static_cast<size_t>(rows) * static_cast<size_t>(cols));
    float y = origin_y + m.top;
    for (int r = 0; r < rows; ++r)
    {
        const float own   = gap(spacing.row_heights, r);
        const float row_h = own > 0.0f ? own : plot_h;
        float       x     = origin_x + m.left;
        for (int c = 0; c < cols; ++c)
        {
            rects.push_back(Rect{x, y, plot_w, row_h});
            x += plot_w + gap(spacing.col_gaps, c);
        }
        y += row_h + gap(spacing.row_gaps, r);
    }
    return rects;
}

}   // namespace spectra
