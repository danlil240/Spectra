#pragma once

// Public header re-export — kept for backward compatibility with internal includes.
#include <spectra/axes3d.hpp>

#include <string>

namespace spectra
{

// Text drawn at a 3D axis arrow tip: the axis label (or `fallback` when the
// label is empty), followed by the axis' tick offset / multiplier ("×10⁻⁶",
// "+1.7×10⁹") when its tick labels have one (TickResult::offset_label).
inline std::string axes3d_arrow_label(const std::string& label,
                                      const char*        fallback,
                                      const std::string& tick_offset)
{
    std::string text = label.empty() ? std::string(fallback) : label;
    if (!tick_offset.empty())
        text += "  " + tick_offset;
    return text;
}

// Region a 3D axes may draw into: its viewport `vp` grown into the layout margins
// of its subplot cell (each side by the figure's margin, at most a quarter of
// the viewport size), clamped to the fig_w x fig_h figure.  Axis arrows, tick
// labels and the title of a 3D axes may extend into it.  `margin_scale` scales
// the figure's margins (the axes' text scale: the UI scale on screen).
Rect axes3d_cell_rect(const Rect&        vp,
                      const FigureStyle& style,
                      float              fig_w,
                      float              fig_h,
                      float              margin_scale = 1.0f);

}   // namespace spectra
