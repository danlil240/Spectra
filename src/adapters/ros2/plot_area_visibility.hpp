#pragma once

// Decides whether the figure canvas (axes, tick labels, legends, series) is drawn this frame.
//
// The Plot Area is a dock tab. `panel_shown` only says the panel is not closed; a tab that sits
// behind another tab (or a collapsed window) is still "shown" but ImGui::Begin() returns false
// for it. The figure is rendered by the GPU outside ImGui, so it has to follow the window's real
// on-screen state, otherwise its text lands on top of whatever tab is in front.

namespace spectra::adapters::ros2
{

inline bool plot_figure_should_draw(bool panel_shown, bool window_content_visible)
{
    return panel_shown && window_content_visible;
}

}   // namespace spectra::adapters::ros2
