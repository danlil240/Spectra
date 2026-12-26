#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <string>

#include "core/live_objects.hpp"
#include "ui/input/view_history.hpp"
#include "ui/input/view_nav.hpp"
#include "ui/overlay/marked_events.hpp"

namespace spectra
{

class AnimationController;
class AxisLinkManager;
enum class LinkAxis : uint8_t;
class DataInteraction;
class FigureViewModel;
class GestureRecognizer;
class ShortcutManager;
class UndoManager;
namespace ui
{
class ToastQueue;
}

// Tool mode (selected by toolbar buttons)
enum class ToolMode
{
    Pan,        // Pan tool - left click and drag to pan
    BoxZoom,    // Box zoom tool - right click and drag to zoom
    Select,     // Select tool - left click and drag to region-select data points
    Measure,    // Measure tool - left click and drag to measure distance between two points
    Annotate,   // Annotate tool - place text annotations on the plot
    ROI,        // ROI tool - draw a region of interest rectangle
    Cursors,    // Cursors tool - click to place the cursors A and B, drag to move them
};

// Interaction state for the input handler (dragging state)
enum class InteractionMode
{
    Idle,
    Dragging,   // Currently dragging (either pan or box zoom)
};

// Cursor readout data (updated every mouse move)
struct CursorReadout
{
    bool valid = false;
    // Double precision: epoch-scale x values (~1.7e9) exceed float's
    // ~7-digit precision and would quantize to ~128 s steps.
    double data_x   = 0.0;
    double data_y   = 0.0;
    double screen_x = 0.0;
    double screen_y = 0.0;
    // Pointer inside the window (screen_x/y current), even when not over an
    // axes (valid == false), e.g. over an outside-right legend.
    bool in_window = false;
    // Over a 3D axes: data_x/y are not meaningful (no plane to map the cursor
    // to); the status bar reads X/Y/Z from the 3D pick instead
    // (DataInteraction::readout_3d).
    bool over_3d = false;
    // The crosshair sits on the sample the hover tooltip reads (data_x/y are
    // that sample's exact values), not at the pointer.
    bool snapped = false;
};

// Box zoom selection rectangle (screen coordinates)
struct BoxZoomRect
{
    bool   active = false;
    double x0     = 0.0;
    double y0     = 0.0;
    double x1     = 0.0;
    double y1     = 0.0;
};

// Callback for save-PNG shortcut (Ctrl+S)
using SavePngCallback = std::function<void()>;

// Input handler: maps mouse/keyboard events to axis limit mutations,
// box zoom, keyboard shortcuts, and multi-axes hit-testing.
class InputHandler
{
   public:
    InputHandler();
    ~InputHandler();

    // Set the figure for multi-axes hit-testing.  Another figure drops the
    // cursor readout: it was read off the old figure's axes, and the status
    // bar shows none until the pointer moves over the new one (S2-31).
    void set_figure(Figure* fig)
    {
        if (fig != figure_)
            clear_cursor_readout();
        figure_ = fig;
    }
    Figure* figure() const { return figure_; }

    // Set the active axes that input events will affect
    void set_active_axes(Axes* axes)
    {
        active_axes_      = axes;
        active_axes_base_ = axes;
    }
    void set_active_axes_base(AxesBase* axes)
    {
        active_axes_base_ = axes;
        active_axes_      = dynamic_cast<Axes*>(axes);
    }
    Axes*     active_axes() const { return active_axes_; }
    AxesBase* active_axes_base() const { return active_axes_base_; }
    // 2D axes of the last mouse press inside a plot ("current plot" for menus,
    // which the hover-driven active_axes() no longer points at).  May be stale:
    // check that it still belongs to the figure before using it.
    Axes* last_pressed_axes() const { return last_pressed_axes_; }
    // The axes keyboard view commands (arrow pan, = / - zoom, A fit) act on:
    // the one under the pointer, else the last one hovered or clicked in the
    // current figure, else the figure's first.  So the keys still work with
    // the pointer on the menu bar, the status bar or a panel.
    AxesBase* keyboard_axes_base() const;
    Axes*     keyboard_axes() const { return dynamic_cast<Axes*>(keyboard_axes_base()); }

    // Animate the 3D axes' camera to a standard view (front, top, iso, ...)
    // with one undo entry.  The six axis views switch to an orthographic
    // projection (unless the user already chose one); the next orbit drag
    // returns to perspective.
    void apply_axes3d_view_preset(Axes3D* axes3d, Camera::ViewPreset preset);
    // Switch the 3D axes between perspective and orthographic projection
    // (keeping the framing), with one undo entry.
    void toggle_axes3d_projection(Axes3D* axes3d);
    // True while the axes' orthographic projection came from a view preset.
    bool axes3d_auto_ortho(const Axes3D* axes3d) const;

    // Mouse button event: begin/end drag or box zoom
    void on_mouse_button(int button, int action, int mods, double x, double y);

    // Mouse move event: pan if dragging, update cursor readout
    void on_mouse_move(double x, double y);

    // Clear cursor readout when the pointer leaves the window.
    void clear_cursor_readout();

    // Map the last pointer position to data again with the current limits:
    // call once a frame, so the readout follows live data or an animated view
    // under a still pointer (it was only updated on a mouse move).
    void refresh_cursor_readout();

    // Scroll event: zoom around the cursor.  @p mods (GLFW bits) pick the
    // axes: Shift zooms X only, Ctrl or Alt Y only.  Over an axis gutter only
    // that axis zooms.  A horizontal step (x_offset) pans X.
    void on_scroll(double x_offset,
                   double y_offset,
                   double cursor_x,
                   double cursor_y,
                   int    mods = 0);

    // Whole wheel steps ease in over WHEEL_ANIM_DURATION instead of jumping,
    // for a caller that runs update() every frame.  The finer steps of a
    // touchpad always apply at once.
    void set_smooth_wheel(bool on);

    // Views go to their end at once: no wheel easing, no glide after a pan.
    void set_reduced_motion(bool on) { reduced_motion_ = on; }

    // Per-frame update: advances animations and inertial pan. dt in seconds.
    void update(float dt);

    // Set the animation controller (owned externally, e.g. by App)
    void                 set_animation_controller(AnimationController* ctrl) { anim_ctrl_ = ctrl; }
    AnimationController* animation_controller() const { return anim_ctrl_; }

    // Set the gesture recognizer (owned externally)
    void               set_gesture_recognizer(GestureRecognizer* gr) { gesture_ = gr; }
    GestureRecognizer* gesture_recognizer() const { return gesture_; }

    // Set the data interaction layer (owned externally)
    void             set_data_interaction(DataInteraction* di);
    DataInteraction* data_interaction() const { return data_interaction_; }

    // Set the shortcut manager (owned externally by App)
    void             set_shortcut_manager(ShortcutManager* sm) { shortcut_mgr_ = sm; }
    ShortcutManager* shortcut_manager() const { return shortcut_mgr_; }

    // Set the undo manager (owned externally by App)
    void         set_undo_manager(UndoManager* um) { undo_mgr_ = um; }
    UndoManager* undo_manager() const { return undo_mgr_; }
    // Feedback such as "Maximum zoom" when the wheel reaches the zoom limit.
    void set_toast_queue(ui::ToastQueue* toasts) { toasts_ = toasts; }

    // Set the figure view model (ViewModel-based limit mutations)
    void             set_figure_view_model(FigureViewModel* vm) { figure_vm_ = vm; }
    FigureViewModel* figure_view_model() const { return figure_vm_; }

    // Set the axis link manager (owned externally by App)
    void             set_axis_link_manager(AxisLinkManager* alm) { axis_link_mgr_ = alm; }
    AxisLinkManager* axis_link_manager() const { return axis_link_mgr_; }

    // Key event: keyboard shortcuts
    void on_key(int key, int action, int mods);

    // Set the viewport rect for coordinate mapping (single-axes fallback)
    void set_viewport(float vp_x, float vp_y, float vp_w, float vp_h);

    // Set visible canvas height (for page scroll when subplots overflow)
    void  set_visible_height(float h) { visible_height_ = h; }
    float visible_height() const { return visible_height_; }

    // Screen rect where plot pan/zoom/scroll may start (layout canvas / pane content).
    void set_interaction_rect(const Rect& r);

    // Current interaction state (dragging)
    InteractionMode mode() const { return mode_; }
    void            set_mode(InteractionMode new_mode) { mode_ = new_mode; }

    // Current tool mode.  With the ImGui UI, ImGuiIntegration owns the tool
    // (ImGuiIntegration::set_interaction_mode) and mirrors it here.
    ToolMode tool_mode() const { return tool_mode_; }
    void     set_tool_mode(ToolMode new_tool);

    // Esc handling, in order.  cancel_active_gesture() aborts the gesture in
    // progress: a box-zoom (or Ctrl+drag) / select / ROI drag, a measurement
    // still being placed, an annotation drag (restored to where it started) or
    // a pending annotation.  dismiss_tool_results() clears finished results
    // that stay on screen (a measurement, an ROI selection).  Each returns
    // true when it changed something.
    bool cancel_active_gesture();
    bool dismiss_tool_results();
    bool has_active_gesture() const;

    // Cursor readout (for overlay rendering)
    const CursorReadout& cursor_readout() const { return cursor_readout_; }

    // Box zoom rectangle (for overlay rendering)
    const BoxZoomRect& box_zoom_rect() const { return box_zoom_; }

    // Measure tool state (for overlay rendering)
    bool  is_tip_dragging() const { return tip_dragging_; }
    bool  is_measure_dragging() const { return measure_dragging_; }
    bool  is_measure_tracking() const { return measure_click_state_ == 1; }
    bool  has_measure_result() const { return measure_click_state_ >= 1; }
    Axes* measure_axes() const { return measure_axes_; }

    // True while any pointer drag is in progress (2D/3D pan, orbit, zoom,
    // gutter pan, select marquee, ROI, measure, annotate, or marker drag).
    bool is_any_drag_active() const;

    // Clear cached modifiers and cancel in-progress drags when window focus is lost.
    void on_focus_lost();

    // The mouse at @p x, @p y in @p axes takes the end of a marked event, or has one in hand.
    bool on_event_edge(const Axes* axes, double x, double y) const;
    bool is_event_edge_dragging() const { return event_edge_.active(); }
    // From this near, in pixels.
    static constexpr double EVENT_EDGE_PX = 4.0;

    // Select tool rectangle state (for overlay rendering)
    bool               is_select_rect_active() const { return select_rect_active_; }
    const BoxZoomRect& select_rect() const { return select_rect_; }

    // Middle-mouse pan state (for callback passthrough)
    bool is_middle_pan_dragging() const { return middle_pan_dragging_; }
    bool measure_start_snapped() const { return measure_start_snapped_; }
    bool measure_end_snapped() const { return measure_end_snapped_; }
    // Snap radius of the Measure tool, in screen pixels.
    static constexpr double MEASURE_SNAP_PX = 12.0;
    // Data point under screen (x, y) in the measure axes (or the active one):
    // the nearest sample within MEASURE_SNAP_PX (times the UI scale) unless Alt is held, else the
    // free position.  Returns true when it snapped.
    // @p now: also when finding the sample takes long (a click); without it the
    // point is free until DataInteraction::snap_pending() is over.
    // @p side (optional): the axes data_y belongs to, the right Y axis (twinx)
    // when it snapped to a series there.
    bool   measure_point_at(double  x,
                            double  y,
                            double& data_x,
                            double& data_y,
                            bool    now  = false,
                            Axes**  side = nullptr) const;
    double measure_start_data_x() const { return measure_start_data_x_; }
    double measure_start_data_y() const { return measure_start_data_y_; }
    double measure_end_data_x() const { return measure_end_data_x_; }
    double measure_end_data_y() const { return measure_end_data_y_; }
    // The axes measure_start_data_y() and measure_end_data_y() belong to: the
    // measured ones or their right Y axis.  A free end is read on the axis of
    // the other one.
    Axes* measure_start_axes() const { return measure_start_axes_; }
    Axes* measure_end_axes() const { return measure_end_axes_; }

    // Fit @p ax (a right Y axis: its plot, both y axes) to its data, or bring
    // it back to @p home: animated, and automatic once it gets there, so the
    // plot goes on scaling to new data.  A plot following live data keeps
    // following.  Sets the final views in @p after; the caller records them.
    // Returns whether the view is still on its way there (animated).
    bool fit_axes(Axes* ax, ViewState& after, const HomeView* home = nullptr);
    // Fit one subplot (its right Y axis too) as one history entry; the axes
    // linked to it move with it.  The fit of the A key, of a double-click and
    // of the menus.
    void fit_axes_with_links(Axes* ax, const char* label);
    // Fit a 3D subplot (ranges and distance), animated, with the axes linked to
    // it, as one history entry.
    void fit_axes3d(Axes3D* ax, const char* label);
    // The views of all 3D subplots of @p fig.
    ViewState capture_figure_view_3d(Figure& fig) const;
    // Move to the views the 3D axes of @p before have now from those they had.
    void ease_3d_views_from(const ViewState& before);
    // Zoom to these limits as one history entry, animated; linked axes follow.
    void zoom_view(Axes* ax, AxisLimits x, AxisLimits y, const char* label);

    // Fit y of the plot of @p ax, and of the plots that move along with it, to
    // the samples that are visible, left and right axes each to their own:
    // once, as one view-history entry, or (set_keep_y_fitted()) after every
    // change of x (Axes::keep_y_fitted()).
    void fit_y_visible(Axes* ax);
    void set_keep_y_fitted(Axes* ax, bool on);

    // What releasing the box-zoom drag does now.
    BoxZoomKind box_zoom_kind() const;
    // Show from @p lo to @p hi on the x axis of @p plots and those linked to them, as one
    // history entry.
    void zoom_x(const std::vector<Axes*>& plots, double lo, double hi, const char* label);

    // True if any interaction animation is running (zoom, pan inertia, auto-fit)
    bool has_active_animations() const;

    // Register callback for Ctrl+S save
    void set_save_callback(SavePngCallback cb) { save_callback_ = std::move(cb); }

    // Convert screen coordinates to data coordinates using current active axes.
    // Double precision throughout: axis limits can sit at epoch scale (~1.7e9)
    // where float would quantize to ~128 s steps.
    void screen_to_data(double screen_x, double screen_y, double& data_x, double& data_y) const;

    // Hit-test all axes (including 3D) — returns AxesBase*
    AxesBase* hit_test_all_axes(double screen_x, double screen_y) const;

    // Hit-test the axis gutters (tick-label bands) of the 2D axes: returns
    // which gutter the point is in and stores its axes in @p out_axes.
    AxisGutter hit_test_gutter(double screen_x, double screen_y, Axes** out_axes = nullptr) const;

    // Gutter drag in progress (pans only that axis), or AxisGutter::None.
    AxisGutter gutter_drag_axis() const { return gutter_drag_; }

    // UI scale factor synced from ThemeManager so View Cube hit-tests match rendering.
    void  set_ui_scale(float scale) { ui_scale_ = scale; }
    float ui_scale() const { return ui_scale_; }

    // ─── View history (Back / Forward) ──────────────────────────────────
    // See view_history.hpp.  One history per figure; 2D axes only.
    ViewHistoryStore& view_history_store() { return view_history_; }

    // Limits of @p ax and every axes linked to it.
    ViewState capture_view(Axes* ax) const;
    // capture_view() of the 2D axes @p ax belongs to, plus its right Y axis
    // (twinx) when it has one: for changes that set both y ranges at once.
    ViewState capture_view_with_twin(Axes* ax) const;
    // Limits of every 2D axes of @p fig (right Y axes included).
    static ViewState capture_figure_view(const Figure& fig);
    // Camera, ranges and automatic-orthographic mark of a 3D axes.
    ViewState capture_view_3d(Axes3D* ax) const;
    // Record a completed 3D camera / range change of @p ax (from @p before
    // to its current state, or to @p after when given: an animation target)
    // in the current figure's view history, like record_view_change.
    void record_view_change_3d(Axes3D*                             ax,
                               std::string                         label,
                               ViewState                           before,
                               ViewState                           after        = {},
                               std::string                         coalesce_key = {},
                               std::chrono::steady_clock::duration coalesce_window =
                                   std::chrono::steady_clock::duration::zero());

    // Record one completed view change of @p fig (nullptr: the current
    // figure): one Back/Forward entry and one undo step.  @p after holds the
    // final limits (animation targets for animated changes).  See
    // ViewHistory::push for @p coalesce_key / @p coalesce_window.
    void record_view_change(Figure*                             fig,
                            std::string                         label,
                            ViewState                           before,
                            ViewState                           after,
                            std::string                         coalesce_key = {},
                            std::chrono::steady_clock::duration coalesce_window =
                                std::chrono::steady_clock::duration::zero());

    // The same for a fit of the whole figure: @p fit_3d puts its 3D subplots where they
    // belong, and they move there with the 2D ones (@p before / @p after), as one entry.
    void record_figure_view_change(Figure&                      fig,
                                   std::string                  label,
                                   ViewState                    before,
                                   ViewState                    after,
                                   const std::function<void()>& fit_3d);

    // An Inspector edit already set @p ax's limits (previously @p old_x /
    // @p old_y): move its linked axes along and record the change.  Edits
    // sharing @p coalesce_key (one drag of the range field) form one entry.
    // @p fig: the figure @p ax belongs to (nullptr: the current figure).
    void commit_axes_limits_edit(Figure*     fig,
                                 Axes*       ax,
                                 AxisLimits  old_x,
                                 AxisLimits  old_y,
                                 std::string coalesce_key);

    // Step the view of @p fig (nullptr: the current figure) back / forward.
    // Returns false at either end of the history.
    bool view_back(Figure* fig = nullptr);
    bool view_forward(Figure* fig = nullptr);
    bool can_view_back(const Figure* fig = nullptr) const;
    bool can_view_forward(const Figure* fig = nullptr) const;

    // Invalidate cached figure/axes pointers (call when a figure is destroyed).
    // Also cancels any in-flight AnimationController animations referencing
    // the figure's axes to prevent heap-use-after-free.
    void clear_figure_cache(Figure* fig = nullptr);

    // Objects can die between frames (an undo, another window's ops): drop
    // every member that names a destroyed axes and end a gesture that was on
    // one.  Called at the top of every public event entry point, so no caller
    // has to drop references itself when an axes dies.  It never reads the
    // figure: another window may have closed it (a detached figure).
    void drop_dead_targets();

    // After drop_dead_targets() let go of a dead active axes: show the first
    // axes of @p live, the figure the caller shows and knows to be alive (the
    // window runtime, each frame).  Nothing when no active axes died since.
    void show_first_axes_after_loss(Figure& live);

   private:
    // Get viewport for a given axes (from figure layout)
    const Rect& viewport_for_axes(const AxesBase* axes) const;

    // Route limit mutations through AxesViewModel when available.
    // Falls back to direct Axes::xlim/ylim when no FigureViewModel is set.
    void set_axes_xlim(Axes* ax, double min, double max);
    void set_axes_ylim(Axes* ax, double min, double max);

    // Apply box zoom: set limits from selection rectangle
    void apply_box_zoom();

    // The box-zoom corner being dragged follows the pointer.
    void move_box_zoom_corner(double x, double y);

    // Cancel box zoom
    void cancel_box_zoom();

    // End every in-progress gesture without recording a view-history entry
    // for the interrupted one.  Used by on_focus_lost() and by
    // drop_dead_targets() when the axes a gesture ran on died.
    void end_all_gestures();

    // ─── Pan/Zoom helpers (input_pan_zoom.cpp) ──────────────────────────
    void handle_mouse_button_3d(Axes3D* axes3d,
                                int     button,
                                int     action,
                                int     mods,
                                double  x,
                                double  y);
    void handle_mouse_button_middle_pan(int action, double x, double y);
    void handle_mouse_button_rclick_zoom(int action, double x, double y);
    void handle_mouse_button_box_zoom(int action, double x, double y);
    void handle_mouse_button_pan(int action, int mods, double x, double y);
    void handle_mouse_move_3d_drag(double x, double y);
    void handle_mouse_move_rclick_zoom(double x, double y);
    void handle_mouse_move_pan_drag(double x, double y);
    // Wheel over a 3D axes: the camera moves toward the point under the
    // cursor; with @p zoom_ranges (Shift) the axis ranges scale instead.
    void handle_scroll_3d(Axes3D* axes3d,
                          double  y_offset,
                          double  cursor_x,
                          double  cursor_y,
                          bool    zoom_ranges);
    void handle_scroll_2d(double   x_offset,
                          double   y_offset,
                          double   cursor_x,
                          double   cursor_y,
                          ViewAxes axes);
    void snap_axes3d_axis_view(Axes3D* axes3d, Camera::AxisView view);
    // Animate to `target` with one undo entry; `target_auto_ortho` is the
    // automatic-orthographic mark after the move (restored by undo / redo).
    void animate_axes3d_camera(Axes3D*       axes3d,
                               const Camera& target,
                               const char*   undo_label,
                               bool          target_auto_ortho);
    void set_axes3d_auto_ortho(const Axes3D* axes3d, bool on);
    void update_axes3d_arrow_hover(AxesBase* hit_base, double x, double y);

    // ─── View history helpers (input_pan_zoom.cpp) ──────────────────────
    void cancel_view_animations(Axes* ax);
    // The axes linked to @p ax go to @p x, @p y with it: at once, or
    // (@p animated) in step with its running animation.  @p after gets the
    // limits they end at.
    void move_linked(Axes* ax, AxisLimits x, AxisLimits y, bool animated, ViewState& after);
    // The range that shows the data of @p ax and of every axes linked to it on
    // @p dim; nothing when it is not linked.
    std::optional<AxisLimits> linked_fit(const Axes& ax, LinkAxis dim) const;
    // After a fit of @p ax moved the axes linked to it: those whose own data
    // give the range they got end automatic, like @p ax.
    void release_linked(const Axes& ax, bool following, bool animated, ViewState& after);
    // Start the glide after a pan drag released at (x, y).
    void start_pan_glide(double x, double y);
    // A drag that is moving the view (pan, right-drag zoom, 3D camera).
    bool view_drag_active() const;
    // Drop such a drag and put the view back where it started.
    void cancel_view_drag();
    // Fits that reached their target become automatic (fit_axes()).
    void settle_fits();
    // True once the left-button pan moved far enough not to be a click.
    bool pan_threshold_passed(double x, double y);
    void apply_view(Figure* fig, const ViewState& state);
    // Start / finish a drag that changes the view of active_axes_.
    void begin_view_gesture();
    // @p settles_later: an animation (inertia) still moves the view.
    void end_view_gesture(const char* label, bool settles_later = false);
    // Fold the end state of an inertial glide into the entry recorded when
    // the drag was released.  @p end_state: limits known to be the
    // end state (the start of the change that interrupts it), else current.
    void finalize_pending_view(const ViewState* end_state = nullptr);
    void handle_gutter_press(AxisGutter gutter, Axes* axes, int button, double x, double y);
    void handle_gutter_move(double x, double y);
    void end_gutter_drag(bool commit);
    // Double-click on an axis gutter: fit that axis only (S3-36).
    void fit_gutter_axis(AxisGutter gutter, Axes* axes);

    // ─── Y fitted to the visible samples (input_fit_y.cpp) ──────────────
    // The y range of an axes on its way to the fit, or resting there.
    struct YFit
    {
        LivePtr<Axes> axes;
        bool          kept = false;   // keep_y_fitted(): the range is held, not set
        AxisLimits    shown{};
        AxisLimits    from{};
        AxisLimits    to{};
        float         elapsed = 0.0f;
        bool          moving  = false;
    };
    std::vector<YFit> y_fits_;
    // The user moved the view: kept axes move to their new fit.  Without it
    // (new samples, a program that sets x) they are there at once.
    bool ease_y_fits_ = false;
    // Every y axis of the plots whose limits move with those of @p ax, its own too.
    std::vector<Axes*> moves_along(Axes* ax) const;
    // Where an animation is taking x of @p ax.
    std::optional<AxisLimits> x_target(const Axes& ax) const;
    // The y range for the samples inside x of @p ax (where it is going to be).
    std::optional<AxisLimits> visible_y_fit(const Axes& ax) const;
    YFit&                     hold_y(Axes& ax, const AxisLimits& y);
    // keep_y_fitted() was on at the last update().
    bool y_was_kept(const Axes& ax) const;
    bool y_fits_moving() const;
    bool gutter_drag_moved() const
    {
        return gutter_drag_ != AxisGutter::None && gutter_drag_moved_;
    }
    // An animation or a glide moves limits.
    bool limits_moving() const;
    void update_y_fits(float dt);

    // ─── Select/ROI helpers (input_select.cpp) ──────────────────────────
    void handle_mouse_button_select(int action, double x, double y);
    void handle_mouse_button_roi(int action, double x, double y);
    void handle_mouse_move_select(double x, double y);
    void handle_mouse_move_roi(double x, double y);

    // ─── Measure helpers (input_measure.cpp) ─────────────────────────────
    void handle_mouse_button_measure(int action, double x, double y);
    void handle_mouse_move_measure(double x, double y);
    void set_measure_end(double x, double y, bool now);
    void clear_measure_axes();
    // Cursors tool (the cursors are DataInteraction's)
    void handle_mouse_button_cursors(int action, double x, double y);
    void handle_mouse_move_cursors(double x, double y);
    bool cursor_dragging() const;
    // An end of a marked event, with the tools that leave a press there free
    // (input_select.cpp).  False: the press is not on one.
    bool handle_mouse_button_event_edge(int action, double x, double y);

    // ─── Annotate helpers (input_annotate.cpp) ───────────────────────────
    void handle_mouse_button_annotate(int button, int action, double x, double y);
    void handle_mouse_move_annotate(double x, double y);

    Figure*           figure_    = nullptr;
    FigureViewModel*  figure_vm_ = nullptr;
    LivePtr<Axes>     active_axes_;
    LivePtr<AxesBase> active_axes_base_;
    LivePtr<Axes>     last_pressed_axes_;
    LivePtr<AxesBase> last_hover_axes_;   // resolves to nullptr once gone

    // 3D orbit drag state
    bool                   is_3d_orbit_drag_       = false;
    bool                   is_3d_pan_drag_         = false;
    int                    pan_3d_button_          = MOUSE_BUTTON_MIDDLE;
    bool                   view_cube_face_armed_   = false;
    Camera::ViewPreset     view_cube_press_preset_ = Camera::ViewPreset::Front;
    float                  ui_scale_               = 1.0f;
    static constexpr int   MOUSE_BUTTON_MIDDLE     = 2;
    static constexpr float ORBIT_SENSITIVITY       = 0.3f;
    static constexpr float ZOOM_3D_FACTOR          = 0.1f;

    InteractionMode mode_      = InteractionMode::Idle;
    ToolMode        tool_mode_ = ToolMode::Pan;   // Default tool mode

    // Pan drag state
    double drag_start_x_ = 0.0;
    double drag_start_y_ = 0.0;
    // Where a 3D orbit drag was pressed (drag_start_* follows the cursor for
    // incremental orbiting, so it cannot tell a click from a drag on release).
    double orbit_press_x_       = 0.0;
    double orbit_press_y_       = 0.0;
    double drag_start_xlim_min_ = 0.0;
    double drag_start_xlim_max_ = 0.0;
    double drag_start_ylim_min_ = 0.0;
    double drag_start_ylim_max_ = 0.0;

    // Box zoom state
    BoxZoomRect box_zoom_;

    // Cursor readout
    CursorReadout cursor_readout_;

    // Viewport for coordinate mapping (single-axes fallback)
    float vp_x_ = 0.0f;
    float vp_y_ = 0.0f;
    float vp_w_ = 1.0f;
    float vp_h_ = 1.0f;

    // Visible canvas height for page scroll
    float visible_height_ = 0.0f;
    // Where the wheel scrolled the page last.  It goes on until the pointer moves,
    // also over the plots that come under it.
    std::optional<std::pair<double, double>> page_wheel_at_;

    // Plot interaction bounds (set each frame from LayoutManager / dock content_bounds).
    Rect interaction_rect_{};
    bool interaction_rect_set_ = false;

    bool point_in_interaction_rect(double x, double y) const;

    // Callbacks
    SavePngCallback save_callback_;

    // Animation controller (not owned)
    AnimationController* anim_ctrl_ = nullptr;

    // Gesture recognizer (not owned)
    GestureRecognizer* gesture_ = nullptr;

    // Data interaction layer (not owned)
    DataInteraction* data_interaction_ = nullptr;

    // Shortcut manager (not owned)
    ShortcutManager* shortcut_mgr_ = nullptr;

    // Undo manager (not owned)
    UndoManager*    undo_mgr_ = nullptr;
    ui::ToastQueue* toasts_   = nullptr;

    // 3D axes whose orthographic projection was switched on by a view preset
    // (compared by identity only, never dereferenced).
    std::vector<LivePtr<const Axes3D>> auto_ortho_axes_;

    // Axis link manager (not owned)
    AxisLinkManager* axis_link_mgr_ = nullptr;

    // View history (Back / Forward) of each figure shown in this window
    ViewHistoryStore view_history_;

    // View state when the current drag started (pan, middle pan, right-drag zoom)
    ViewState view_gesture_before_;
    Figure*   view_gesture_figure_ = nullptr;
    bool      view_gesture_open_   = false;
    // The active axes died (drop_dead_targets()); show_first_axes_after_loss()
    // picks the next one from a live figure.
    bool active_lost_ = false;

    // Fits on their way, by their final views (settle_fits()).
    std::vector<AxesView> running_fits_;
    // The axes that move along with such a fit, by their final views.
    std::vector<AxesView> linked_fits_;
    // An animation was running after the last update().
    bool animating_ = false;

    // Entry whose end state an animation is still producing
    std::shared_ptr<ViewHistoryEntry> pending_view_entry_;
    Figure*                           pending_view_figure_ = nullptr;

    // Gutter drag (pans one axis)
    AxisGutter gutter_drag_        = AxisGutter::None;
    int        gutter_drag_button_ = 0;
    bool       gutter_drag_moved_  = false;
    double     gutter_drag_x_      = 0.0;
    double     gutter_drag_y_      = 0.0;
    AxisLimits gutter_drag_lim_{};

    // Entry whose undo step was pushed last, and UndoManager::revision()
    // right after that push: a burst may only extend that entry while its
    // undo step is still the newest one with nothing undone / redone since.
    std::weak_ptr<ViewHistoryEntry> view_undo_entry_;
    uint64_t                        view_undo_revision_ = 0;
    // The run of consecutive view changes that undo step covers (owned by
    // the step): a new change extends it while the step is still the newest.
    struct ViewUndoRun
    {
        Figure*                    figure = nullptr;
        std::weak_ptr<ViewHistory> history;
        ViewHistory::EntryRun      entries;
    };
    std::weak_ptr<ViewUndoRun> view_undo_run_;

    // Wheel steps closer together than this form one history entry
    static constexpr std::chrono::milliseconds WHEEL_COALESCE_WINDOW{600};

    // 3D drag undo snapshots (captured at drag-start)
    Camera          drag3d_start_camera_{};
    ViewState       drag3d_start_view_;   // for the view history entry of the drag
    LivePtr<Axes3D> drag3d_axes_;

    // Modifier key tracking (updated from on_key)
    int mods_ = 0;

    // Region selection drag state (ROI mode)
    bool region_dragging_ = false;
    // Select-mode press origin (used to distinguish click-to-select vs drag-select)
    double select_start_x_ = 0.0;
    double select_start_y_ = 0.0;

    // Select mode rectangle drag state (graph multi-select)
    bool        select_rect_active_ = false;
    BoxZoomRect select_rect_;

    // Measure tool state
    bool          measure_dragging_    = false;
    int           measure_click_state_ = 0;   // 0=idle, 1=first point placed, 2=second point placed
    LivePtr<Axes> measure_axes_;              // axes where the measurement started
    LivePtr<Axes> measure_start_axes_;        // these or their right Y axis (twinx)
    LivePtr<Axes> measure_end_axes_;
    double        measure_start_screen_x_ = 0.0;
    double        measure_start_screen_y_ = 0.0;
    double        measure_start_data_x_   = 0.0;
    double        measure_start_data_y_   = 0.0;
    double        measure_start_host_y_   = 0.0;   // a free start point on measure_axes_
    double        measure_end_data_x_     = 0.0;
    double        measure_end_data_y_     = 0.0;
    double        measure_screen_x_       = 0.0;   // the pointer at the end point
    double        measure_screen_y_       = 0.0;
    double        cursor_screen_x_        = 0.0;   // the pointer that drags a cursor
    double        cursor_screen_y_        = 0.0;
    bool crosshair_was_active_  = false;   // to restore crosshair state when leaving Measure
    bool measure_start_snapped_ = false;   // endpoints snapped to a data sample
    bool measure_end_snapped_   = false;

    // Pan tool: a data tip is being dragged along its series (not a pan).
    bool tip_dragging_ = false;
    // The pan drag went past click_distance(); until then it moves nothing.
    bool drag_moved_ = false;
    // A press that moves less than this is a click.
    static constexpr double CLICK_THRESHOLD_PX = 5.0;
    double click_distance() const { return CLICK_THRESHOLD_PX * std::max(1.0f, ui_scale_); }

    // The end of a marked event that is dragged.
    events::EdgeDrag event_edge_;

    // Annotate tool state
    bool   annotate_dragging_     = false;
    bool   annotate_press_active_ = false;
    double annotate_start_x_      = 0.0;
    double annotate_start_y_      = 0.0;

    // Middle-mouse pan state (works in all tool modes for 2D axes)
    bool   middle_pan_dragging_ = false;
    bool   middle_pan_moved_    = false;
    double middle_pan_start_x_  = 0.0;
    double middle_pan_start_y_  = 0.0;
    double middle_pan_xlim_min_ = 0.0;
    double middle_pan_xlim_max_ = 0.0;
    double middle_pan_ylim_min_ = 0.0;
    double middle_pan_ylim_max_ = 0.0;

    // Ctrl+drag box zoom state (allows box zoom in Pan mode via modifier)
    bool ctrl_box_zoom_active_ = false;

    // Right-click drag zoom state
    // Drag direction determines axis contribution:
    //   2D: proportional X/Y blend based on drag angle
    //   3D: axis whose screen-projected direction best aligns with drag direction
    enum class ZoomAxis
    {
        None,
        X,
        Y,
        XY,
        Z
    };
    bool     rclick_zoom_dragging_ = false;
    bool     rclick_zoom_3d_       = false;   // true when operating on Axes3D
    ZoomAxis rclick_zoom_axis_     = ZoomAxis::None;
    double   rclick_zoom_start_x_  = 0.0;
    double   rclick_zoom_start_y_  = 0.0;
    // Zoom made so far, as the log of the span's factor, so that the pointer's
    // place alone sets the zoom, however many events brought it there.
    double rclick_zoom_done_x_        = 0.0;   // 3D: the one axis
    double rclick_zoom_done_y_        = 0.0;
    double rclick_zoom_xlim_min_      = 0.0;
    double rclick_zoom_xlim_max_      = 0.0;
    double rclick_zoom_ylim_min_      = 0.0;
    double rclick_zoom_ylim_max_      = 0.0;
    double rclick_zoom_zlim_min_      = 0.0;
    double rclick_zoom_zlim_max_      = 0.0;
    double rclick_zoom_anchor_data_x_ = 0.0;   // data-space anchor (drag-start point)
    double rclick_zoom_anchor_data_y_ = 0.0;
    // Screen-space direction of each 3D axis (computed at drag start from camera MVP)
    // Stored as (dx, dy) normalized screen vectors for X, Y, Z axes
    float                   rclick_zoom_axis_sx_[3] = {};   // screen X component for axes [X, Y, Z]
    float                   rclick_zoom_axis_sy_[3] = {};   // screen Y component for axes [X, Y, Z]
    static constexpr float  RCLICK_ZOOM_SENSITIVITY = 0.005f;
    static constexpr double RCLICK_AXIS_LOCK_THRESHOLD = 10.0;   // pixels before axis locks
    static constexpr float  RCLICK_AXIS_1D_THRESHOLD_DEG =
        15.0f;   // 2D cone half-angle for pure X/Y

    // Pointer positions of the last PAN_GLIDE_WINDOW of a pan drag (and the
    // one before it): the speed at the release.
    using Clock = std::chrono::steady_clock;
    struct PanSample
    {
        Clock::time_point time{};
        double            x = 0.0;
        double            y = 0.0;
    };
    std::vector<PanSample>                     pan_trail_;
    Clock::time_point                          drag_start_time_{};
    static constexpr std::chrono::milliseconds PAN_GLIDE_WINDOW{80};
    void                                       add_pan_sample(double x, double y);

    // Axes whose animation the axes linked to them follow (move_linked()).
    std::vector<LivePtr<Axes>> leading_axes_;

    static constexpr float WHEEL_ANIM_DURATION = 0.1f;

    // A view on its way to @p end: wheel steps (a new one moves the end, and the
    // point under the pointer stays where it is all the way), or a 3D fit.
    struct ViewGlide
    {
        LivePtr<AxesBase> axes;
        ViewState         now;   // as the last frame left it: any other view was set meanwhile
        ViewState         end;
        bool              ranges_3d   = false;   // 3D wheel: the ranges, not the camera
        float             seconds_now = 0.0f;    // a followed live window instead of limits
        float             seconds_end = 0.0f;
        float             elapsed     = 0.0f;
        float             duration    = WHEEL_ANIM_DURATION;
        bool              running() const { return axes.id() != 0; }
    };
    ViewGlide glide_;
    struct WheelAnchor   // what the last 2D wheel step zoomed about
    {
        LivePtr<AxesBase> axes;
        double            cursor_x = 0.0;
        double            cursor_y = 0.0;
        double            data_x   = 0.0;
        double            data_y   = 0.0;
    };
    WheelAnchor                                wheel_anchor_;
    bool                                       smooth_wheel_   = false;
    bool                                       reduced_motion_ = false;
    Clock::time_point                          fine_scroll_{};   // last touchpad-like step
    static constexpr std::chrono::milliseconds FINE_SCROLL_WINDOW{200};
    bool                                       eases_in(double y_offset);
    void set_ranges(Axes3D& ax, const AxisLimits& x, const AxisLimits& y, const AxisLimits& z);
    void advance_glide(float dt);
    void finish_glide(const ViewGlide& glide);

    // Zoom factor per scroll tick (0.25 = 25% range change per tick)
    static constexpr float ZOOM_FACTOR = 0.25f;

    // Animated zoom duration (seconds)
    static constexpr float ZOOM_ANIM_DURATION = 0.15f;

    // Inertial pan duration (seconds)
    static constexpr float PAN_INERTIA_DURATION = 0.3f;

    // Auto-fit animation duration (seconds)
    static constexpr float AUTOFIT_ANIM_DURATION = 0.25f;

    // Slowest release that glides, in pixels per second.
    static constexpr double MIN_GLIDE_SPEED_PX = 60.0;

    // GLFW key constants (to avoid including GLFW in header)
    static constexpr int KEY_R       = 82;
    static constexpr int KEY_G       = 71;
    static constexpr int KEY_S       = 83;
    static constexpr int KEY_C       = 67;
    static constexpr int KEY_A       = 65;
    static constexpr int KEY_ESCAPE  = 256;
    static constexpr int MOD_SHIFT   = 0x0001;
    static constexpr int MOD_CONTROL = 0x0002;
};

}   // namespace spectra
