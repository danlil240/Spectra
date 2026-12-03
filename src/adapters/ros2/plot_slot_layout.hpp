#pragma once

// How the stacked plot slots of the Plot Area line up with the figure's subplot grid.
//
// Each slot is an ImGui block: a header (plot name, series rows with value and controls) above a
// drop zone that sits on the axes.  The axes themselves are laid out by the figure, as an even
// grid of rows.  For the header to sit above the axes instead of on top of them, every grid row
// must be exactly one slot tall (the slot pitch) and start its axes below the header:
//
//     slot r top  ->  [ header (header_h) | top_pad | axes ... | axis_h ]  <- slot r+1 top
//
// This is expressed as the figure's own spacing: margin_top reserves the header above the first
// row, the vertical gap between rows reserves the header of the next row plus the room under the
// axes for tick labels, and margin_bottom takes what is left of the last slot.  All rows then
// share one plot height, and (with no legend strip taken from some axes) one width.

#include <algorithm>

namespace spectra::adapters::ros2
{

// Pixels between the bottom of a header and the top of its axes.
inline constexpr float kPlotHeaderGap = 4.0f;
// Room kept under each axes for its tick labels and the axis label.
inline constexpr float kPlotAxisLabelH = 40.0f;
// Space kept above the first axes even without a header (room for the top tick label).
inline constexpr float kPlotMinTopMargin = 16.0f;
// Smallest plot (axes) height a slot may shrink to before the panel scrolls.
inline constexpr float kPlotMinAxesH = 96.0f;

// Height a slot needs for a header of `header_h` and a plot of at least `min_axes_h`.
inline float plot_slot_min_height(float header_h,
                                  float min_axes_h = kPlotMinAxesH,
                                  float axis_h     = kPlotAxisLabelH,
                                  float header_gap = kPlotHeaderGap)
{
    const float top = std::max(kPlotMinTopMargin, std::max(0.0f, header_h) + header_gap);
    return top + std::max(0.0f, min_axes_h) + std::max(0.0f, axis_h);
}

// Extra space a slot header has to add so that every slot's header is `target_h` tall.
inline float plot_header_padding(float natural_h, float target_h)
{
    return std::max(0.0f, target_h - natural_h);
}

struct PlotGridInputs
{
    int   rows       = 1;      // stacked slots (one column)
    float canvas_h   = 0.0f;   // first slot's top to last slot's bottom
    float pitch      = 0.0f;   // one slot's top to the next slot's top; ignored for one row
    float header_h   = 0.0f;   // the tallest header
    float header_gap = kPlotHeaderGap;
    float axis_h     = kPlotAxisLabelH;
    float scale      = 1.0f;   // UI scale: the figure layout multiplies its style values by it
    // Pixels the figure's content rect starts below the canvas top (the window keeps room
    // for a figure tab strip there even when the strip is hidden).
    float canvas_inset_top = 0.0f;
};

// Figure style values (in unscaled units, i.e. already divided by the UI scale) that make
// compute_grid_layout() put row r's axes at  canvas_top + r * pitch + header_h + header_gap  with
// every row the same height.
struct PlotGridStyle
{
    float margin_top    = 0.0f;
    float margin_bottom = 0.0f;
    float vgap          = 0.0f;
};

inline PlotGridStyle plot_grid_style(const PlotGridInputs& in)
{
    const int   rows  = std::max(1, in.rows);
    const float scale = in.scale > 0.0f ? in.scale : 1.0f;

    const float top =
        std::max(kPlotMinTopMargin, std::max(0.0f, in.header_h) + std::max(0.0f, in.header_gap));
    const float axh = std::max(0.0f, in.axis_h);

    // The last slot has no separator after it, so the grid is shorter than rows * pitch by that.
    const float trailing =
        rows > 1 ? std::max(0.0f, static_cast<float>(rows) * in.pitch - in.canvas_h) : 0.0f;

    PlotGridStyle s;
    s.margin_top    = std::max(0.0f, top - std::max(0.0f, in.canvas_inset_top)) / scale;
    s.vgap          = (top + axh) / scale;
    s.margin_bottom = std::max(0.0f, axh - trailing) / scale;
    return s;
}

}   // namespace spectra::adapters::ros2
