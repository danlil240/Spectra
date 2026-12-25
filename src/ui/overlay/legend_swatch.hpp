#pragma once

// Line and marker samples as the legend draws them, for any ImGui widget that
// shows a line style or a marker (the Inspector's Line Style / Marker pickers).

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>
    #include <spectra/plot_style.hpp>

namespace spectra
{

// Horizontal line sample from x0 to x1 at height y in the dash pattern of
// @p style (solid for LineStyle::None), @p w pixels wide, without the part between
// gap.x and gap.y.
void draw_line_sample(ImDrawList* dl,
                      float       x0,
                      float       x1,
                      float       y,
                      LineStyle   style,
                      float       w,
                      ImU32       col,
                      ImVec2      gap = ImVec2(0.0f, 0.0f));

// Marker glyph of radius @p r centred on @p c (a filled circle for None).
void draw_marker_sample(ImDrawList* dl, ImVec2 c, float r, MarkerStyle m, ImU32 col);

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
