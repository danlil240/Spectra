#pragma once

#include <spectra/series.hpp>   // For Rect definition

namespace spectra
{

/**
 * LayoutManager - Zone-based layout engine for Spectra UI
 *
 * Replaces hardcoded pixel positions with a responsive zone system.
 * All UI components query their layout rectangles from this manager.
 * Supports smooth animated transitions for panel open/close/resize.
 */
class LayoutManager
{
   public:
    LayoutManager();
    ~LayoutManager() = default;

    // Disable copying
    LayoutManager(const LayoutManager&)            = delete;
    LayoutManager& operator=(const LayoutManager&) = delete;

    /**
     * Update all zone rectangles based on current window size and delta time.
     * Call this once per frame. Drives animated transitions.
     */
    void update(float window_width, float window_height, float dt = 0.0f);

    // One frame of a panel size on its way to @p target.  A long frame (a
    // stall, the first one after idling) moves it a step, not all the way.
    static float smooth_toward(float current, float target, float speed, float dt);

    // Zone rectangle queries
    Rect command_bar_rect() const;
    Rect nav_rail_rect() const;
    Rect canvas_rect() const;
    // Chrome-based workspace between toolbars; ignores plot-area canvas override.
    Rect workspace_rect() const;
    Rect inspector_rect() const;
    // Docked left side panel (Data sidebar) between the nav rail and the canvas;
    // zero width when hidden or auto-hidden.
    Rect left_panel_rect() const;
    Rect status_bar_rect() const;

    // Configuration
    void set_inspector_visible(bool visible);
    void set_inspector_width(float width);
    void set_nav_rail_width(float width);
    void set_nav_rail_visible(bool visible);
    void set_nav_rail_expanded(bool expanded);
    void reset_inspector_width();
    void set_left_panel_visible(bool visible);
    void set_left_panel_width(float width);   // clamped to LEFT_PANEL_MIN/MAX_WIDTH

    // UI scale (Settings -> Appearance, 1.0 = 100%).  The chrome that holds
    // text scales with it: nav rail width and cells, command / tab / status bar
    // heights and the inspector's drawn width.  Saved widths (inspector_width()) stay unscaled.
    void  set_ui_scale(float scale);
    float ui_scale() const { return ui_scale_; }
    float status_bar_height() const { return STATUS_BAR_HEIGHT * ui_scale_; }
    float command_bar_height() const { return COMMAND_BAR_HEIGHT * ui_scale_; }
    // Cell scale for a rail of this many buttons / separators: the UI scale,
    // reduced when the rail is too short to fit them at full size.
    float nav_rail_cell_scale(int button_count, int separator_count) const;

    // Canvas rect override — the central dock node sets it, to
    // specify the exact canvas region instead of computing it from chrome zones.
    void set_canvas_override(Rect r)
    {
        canvas_override_     = r;
        canvas_override_set_ = true;
    }
    void clear_canvas_override() { canvas_override_set_ = false; }
    bool has_canvas_override() const { return canvas_override_set_; }

    // Bottom panel (timeline)
    void set_bottom_panel_height(float h) { bottom_panel_height_ = bottom_panel_target_ = h; }
    // Where the bottom panel slides to with the next frames (0 closes it).
    void set_bottom_panel_target(float h) { bottom_panel_target_ = h; }
    // Slides the bottom panel towards @p target by one frame.
    void slide_bottom_panel(float target, float dt)
    {
        bottom_panel_target_ = target;
        bottom_panel_height_ = smooth_toward(bottom_panel_height_, target, ANIM_SPEED, dt);
    }
    float bottom_panel_height() const { return bottom_panel_height_; }

    // State queries
    bool  is_inspector_visible() const { return inspector_visible_; }
    float inspector_width() const { return inspector_width_; }
    float inspector_animated_width() const { return inspector_anim_width_; }
    // Width the inspector occupies when fully open at the current window size.
    // Equals inspector_width() unless the window is too narrow, in which case it is
    // clamped to the space left (the saved inspector_width() is never modified).
    float inspector_fitted_width() const { return inspector_fit_width_; }
    bool  is_left_panel_visible() const { return left_panel_visible_; }
    // Preferred (saved) width; left_panel_rect().w is the width actually drawn.
    float left_panel_width() const { return left_panel_width_; }
    // True when the left panel is visible but too narrow a window leaves no room.
    bool is_left_panel_auto_hidden() const
    {
        return left_panel_visible_ && left_fit_width_ <= 0.0f;
    }
    // True when the window is too narrow to fit even INSPECTOR_MIN_FIT_WIDTH of
    // inspector beside the minimum canvas: the inspector is then drawn at width 0
    // (still logically visible; it reappears when the window widens).
    bool is_inspector_auto_hidden() const { return inspector_auto_hidden_; }
    // True when the nav rail is expanded but drawn collapsed because the window
    // is too narrow; the expanded preference is kept and restored on widen.
    bool is_nav_rail_auto_collapsed() const { return nav_rail_auto_collapsed_; }
    // Normalized open amount [0, 1] for content fade during slide animation.
    float inspector_open_amount() const;
    bool  is_nav_rail_visible() const { return nav_rail_visible_; }
    bool  is_nav_rail_expanded() const { return nav_rail_expanded_; }
    float nav_rail_width() const;
    float nav_rail_animated_width() const { return nav_rail_anim_width_; }
    bool  is_animating() const;

    // When true, panel width animations snap instantly (live window resize).
    void set_resize_active(bool active) { resize_active_ = active; }
    bool is_resize_active() const { return resize_active_; }

    // Inspector resize interaction helpers
    bool is_inspector_resize_hovered() const { return inspector_resize_hovered_; }
    void set_inspector_resize_hovered(bool hovered) { inspector_resize_hovered_ = hovered; }
    bool is_inspector_resize_active() const { return inspector_resize_active_; }
    void set_inspector_resize_active(bool active) { inspector_resize_active_ = active; }

    // Layout constants (matching the design spec)
    static constexpr float COMMAND_BAR_HEIGHT       = 48.0f;
    static constexpr float STATUS_BAR_HEIGHT        = 34.0f;
    static constexpr float NAV_RAIL_COLLAPSED_WIDTH = 72.0f;
    static constexpr float NAV_RAIL_EXPANDED_WIDTH  = 200.0f;
    // From the rail's edge to its glass frame.
    static constexpr float NAV_RAIL_FRAME_INSET = 2.0f;
    static constexpr float NAV_TOOLBAR_INSET =
        72.0f;   // Nav rail width (full-height docked rail, no floating offset)
    static constexpr float INSPECTOR_DEFAULT_WIDTH = 320.0f;
    static constexpr float INSPECTOR_MIN_WIDTH     = 240.0f;
    static constexpr float INSPECTOR_MAX_WIDTH     = 480.0f;
    // Largest share of the window a default-width inspector takes.
    static constexpr float INSPECTOR_DEFAULT_WINDOW_FRACTION = 0.25f;
    static constexpr float LEFT_PANEL_DEFAULT_WIDTH          = 280.0f;
    static constexpr float LEFT_PANEL_MIN_WIDTH              = 200.0f;
    static constexpr float LEFT_PANEL_MAX_WIDTH              = 520.0f;
    // Narrowest left panel drawn when the window is tight; below it the panel hides.
    static constexpr float LEFT_PANEL_MIN_FIT_WIDTH = 160.0f;
    static constexpr float TAB_BAR_HEIGHT           = 40.0f;
    static constexpr float RESIZE_HANDLE_WIDTH      = 6.0f;
    static constexpr float ANIM_SPEED               = 12.0f;   // Nav rail exponential smoothing
    static constexpr float MAX_ANIM_STEP            = 0.25f;   // largest share of the way per frame

    // Nav rail vertical content (icon+label buttons stacked in draw_nav_rail).
    // SpectraNavRail: 8 tools + 8 panels + Help = 17 buttons, 4 section separators.
    static constexpr int NAV_RAIL_BUTTON_COUNT    = 17;
    static constexpr int NAV_RAIL_SEPARATOR_COUNT = 4;
    // Legacy ImGuiIntegration::draw_nav_rail fallback (no AppShell).
    static constexpr int   NAV_RAIL_FALLBACK_BUTTON_COUNT = 12;
    static constexpr float NAV_RAIL_CELL_HEIGHT           = 56.0f;
    static constexpr float NAV_RAIL_CELL_HEIGHT_MIN = 32.0f;   // full rail fits a 720 px window
    // A rail separator is a SPACE_2 dummy above and below the hairline (2 * 8 px); keep in
    // sync with draw_separator() in draw_nav_rail() / SpectraNavRail, or the last button
    // ("Help") is clipped at the bottom of short windows.
    static constexpr float NAV_RAIL_SEPARATOR_HEIGHT = 16.0f;
    static constexpr float NAV_RAIL_VERTICAL_PADDING = 24.0f;   // top+bottom window padding
    static constexpr float WINDOW_MIN_HEIGHT_NO_NAV  = 240.0f;
    static constexpr float WINDOW_MIN_CANVAS_WIDTH   = 160.0f;
    // Narrowest docked inspector drawn when the window cannot fit
    // INSPECTOR_MIN_WIDTH; below this the inspector is auto-hidden instead.
    static constexpr float INSPECTOR_MIN_FIT_WIDTH = 160.0f;
    // Inspector open/close tab drawn on the canvas' right edge (draw_inspector_toggle()).
    static constexpr float INSPECTOR_TAB_WIDTH  = 22.0f;
    static constexpr float INSPECTOR_TAB_HEIGHT = 52.0f;
    // Smallest right figure margin that keeps plots clear of the inspector tab.
    static constexpr float INSPECTOR_TAB_CLEARANCE = INSPECTOR_TAB_WIDTH + 10.0f;
    // Scrollbar of a page of subplots and its distance from the right edge.
    static constexpr float PAGE_SCROLLBAR_WIDTH = 12.0f;
    static constexpr float PAGE_SCROLLBAR_PAD   = 2.0f;

    // Right margin to use for subplot layout in a canvas that shows the inspector tab:
    // the figure's own margin (at ui_scale), widened so the tab never sits on the plot area.
    static float plot_margin_right(float figure_margin_right, float ui_scale = 1.0f);

    static float nav_rail_content_height(int button_count, int separator_count, float cell_scale);
    static float nav_rail_nominal_content_height();
    static float nav_rail_min_content_height();
    static float nav_rail_scale_for_height(float available_height);
    static float nav_rail_scale_for_height(float available_height,
                                           int   button_count,
                                           int   separator_count);
    static float min_window_height(bool nav_rail_visible,
                                   bool command_bar_visible,
                                   bool status_bar_visible);
    static float min_window_width(bool nav_rail_visible);

   private:
    // Window dimensions
    float window_width_  = 1280.0f;
    float window_height_ = 720.0f;

    // Zone rectangles (computed in update())
    Rect command_bar_rect_;
    Rect nav_rail_rect_;
    Rect canvas_rect_;
    Rect workspace_rect_;
    Rect inspector_rect_;
    Rect left_panel_rect_;
    Rect status_bar_rect_;

    // Configuration state
    bool  inspector_visible_        = false;
    float inspector_width_          = INSPECTOR_DEFAULT_WIDTH;
    bool  nav_rail_visible_         = true;
    bool  nav_rail_expanded_        = false;
    float nav_rail_collapsed_width_ = NAV_RAIL_COLLAPSED_WIDTH;
    float nav_rail_expanded_width_  = NAV_RAIL_EXPANDED_WIDTH;
    float bottom_panel_height_      = 0.0f;   // Timeline panel height (0 when hidden)
    float bottom_panel_target_      = 0.0f;   // where its height is going
    bool  left_panel_visible_       = false;
    float left_panel_width_         = LEFT_PANEL_DEFAULT_WIDTH;
    float left_fit_width_           = 0.0f;   // drawn width (0 when hidden / no room)

    float ui_scale_ = 1.0f;

    // Animated state (smoothly interpolated toward targets)
    float inspector_anim_width_ = 0.0f;   // 0 when hidden
    float inspector_anim_t_     = 0.0f;   // Linear progress 0=closed, 1=open
    float nav_rail_anim_width_  = NAV_RAIL_COLLAPSED_WIDTH;

    // Responsive fit for the current window width (see fit_to_window()).
    float nav_rail_fit_target_     = NAV_RAIL_COLLAPSED_WIDTH;
    float inspector_fit_width_     = INSPECTOR_DEFAULT_WIDTH;
    bool  inspector_auto_hidden_   = false;
    bool  nav_rail_auto_collapsed_ = false;

    // Inspector resize interaction state
    bool inspector_resize_hovered_ = false;
    bool inspector_resize_active_  = false;

    // External canvas override
    Rect canvas_override_{};
    bool canvas_override_set_ = false;

    bool resize_active_ = false;

    // Helper: exponential smoothing toward target (nav rail)
    void update_inspector_animation(float dt);
    void fit_to_window();

    // Helper methods
    void compute_zones();
    Rect compute_command_bar() const;
    Rect compute_nav_rail() const;
    Rect compute_workspace() const;
    Rect compute_inspector() const;
    Rect compute_left_panel() const;
    Rect compute_status_bar() const;
};

}   // namespace spectra
