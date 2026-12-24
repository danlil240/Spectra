#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/series.hpp>

struct ImDrawList;

namespace spectra::ui
{
class ThemeManager;
}   // namespace spectra::ui

namespace spectra
{

class Axes;
class Figure;
class AxisLinkManager;
struct CursorReadout;

// Crosshair overlay: renders dashed horizontal and vertical lines
// through the cursor position, clipped to the axes viewport.
// Also draws axis-intersection labels showing the X and Y values.
class Crosshair
{
   public:
    Crosshair() = default;

    void set_enabled(bool e) { enabled_ = e; }
    bool enabled() const { return enabled_; }
    // Fade-in amount of the last draw (0 = invisible, 1 = fully shown).
    float opacity() const { return opacity_; }
    // Still fading after the last frame that drew it.
    bool animating() const;
    void toggle() { enabled_ = !enabled_; }

    // Draw crosshair lines and axis labels for the given cursor position.
    // viewport is the axes Rect in screen coordinates.
    // When dl is non-null, draws into the given draw list instead of GetForegroundDrawList().
    // When axes is given, the labels carry as many digits as one pixel resolves
    // on its (possibly log) scale; otherwise the limits are used, linearly.
    void draw(const CursorReadout& cursor,
              const Rect&          viewport,
              float                xlim_min,
              float                xlim_max,
              float                ylim_min,
              float                ylim_max,
              ImDrawList*          dl   = nullptr,
              const Axes*          axes = nullptr);

    // Draw crosshair across ALL subplots in the figure.
    // The vertical line is drawn at the same data-X on every axes with the
    // same X (linked, shared, or showing the same range).
    // The horizontal line is drawn at the same normalized Y position
    // on every axes, with each subplot showing its own data-Y label.
    void draw_all_axes(const CursorReadout& cursor,
                       Figure&              figure,
                       AxisLinkManager*     link_mgr = nullptr,
                       ImDrawList*          dl       = nullptr);

    // The lines of a crosshair in another pane, on an axes linked to its one:
    // at @p data_x and @p data_y, NaN for a dimension that is not linked.
    void draw_linked(const Axes& ax, double data_x, double data_y, ImDrawList* dl = nullptr);

    // Configuration
    void set_dash_length(float px) { dash_length_ = px; }
    void set_gap_length(float px) { gap_length_ = px; }
    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }

   private:
    ui::ThemeManager* theme_mgr_   = nullptr;
    bool              enabled_     = false;
    float             dash_length_ = 6.0f;
    float             gap_length_  = 4.0f;
    float             opacity_     = 0.0f;
    float             target_      = 0.0f;   // the fade ends here
    int               drawn_       = -1;     // frame of the last draw
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
