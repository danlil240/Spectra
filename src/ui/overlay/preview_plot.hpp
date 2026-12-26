#pragma once

// preview_plot.hpp — what the dialogs that work on a series share: the small plot
// that shows what a filter or a fit makes of it, and the part above the buttons.

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>
    #include <span>
    #include <vector>

namespace spectra::ui
{

struct PreviewCurve
{
    std::span<const double> x;   // as many as y
    std::span<const double> y;
    ImU32                   color = 0;
    float                   width = 1.5f;
    // The samples as dots, without a line between them.
    bool dots = false;
    // Fills the height by itself, not with the others: only its shape counts.
    bool own_scale = false;
};

// Draws the curves over each other in a box of `size`, over the x that they
// have.  Every column of pixels has a stroke from its lowest to its highest
// sample, so that peaks of a long series show.  NaN is a gap.
void draw_preview_plot(ImVec2 size, std::span<const PreviewCurve> curves);

// The part of a dialog above dialog_buttons().  It is as high as what is in it, and
// scrolls when the window would be higher than the screen: the buttons stay in view.
// The dialog opens in the middle of the screen.
void begin_dialog_body(const char* id);
void end_dialog_body();

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
