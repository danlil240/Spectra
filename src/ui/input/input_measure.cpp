#include <algorithm>
#include <cmath>
#include <spectra/logger.hpp>

#include "input.hpp"
#include "ui/overlay/axis_mapping.hpp"
#include "ui/overlay/data_interaction.hpp"
#include "ui/overlay/measure_math.hpp"

namespace spectra
{

namespace
{
constexpr int ACTION_PRESS   = 1;
constexpr int ACTION_RELEASE = 0;
constexpr int MOD_ALT        = 0x0004;   // GLFW_MOD_ALT
}   // anonymous namespace

// ─── Measure point: cursor -> data, snapped to the nearest sample ───────────

bool InputHandler::measure_point_at(double  x,
                                    double  y,
                                    double& data_x,
                                    double& data_y,
                                    bool    now,
                                    Axes**  side) const
{
    Axes* ax = measure_axes_ ? measure_axes_ : active_axes_;
    if (side)
        *side = ax;
    if (!ax)
        return false;
    const AxisMapping map(*ax);
    // Alt places a free point; otherwise snap to a sample within reach.
    if (!(mods_ & MOD_ALT))
    {
        const double             reach = MEASURE_SNAP_PX * std::max(1.0f, ui_scale_);
        const measure::SnapPoint snap  = data_interaction_
                                             ? data_interaction_->snap_to_data(*ax, x, y, reach, now)
                                             : measure::snap_to_data(*ax, map, x, y, reach);
        if (snap.found)
        {
            data_x = snap.x;
            data_y = snap.y;
            if (side && ax->twin() && snap.axes == ax->twin())
                *side = ax->twin();
            return true;
        }
    }
    // Free point: through axis space, so log axes invert correctly.
    data_x = map.to_data_x(x);
    data_y = map.to_data_y(y);
    return false;
}

// ─── Measure tool: drag or two-click distance measurement ───────────────────

void InputHandler::handle_mouse_button_measure(int action, double x, double y)
{
    if (action == ACTION_PRESS && mode_ == InteractionMode::Idle)
    {
        if (measure_click_state_ == 1)
        {
            // Second click: finalize measurement at this point
            SPECTRA_LOG_DEBUG("input", "Measure: second click placed");
            set_measure_end(x, y, true);
            measure_click_state_ = 2;
            return;
        }

        // First press: start measurement (could be drag or first click)
        SPECTRA_LOG_DEBUG("input", "Starting measure (press)");
        measure_dragging_       = true;
        measure_click_state_    = 0;
        measure_axes_           = active_axes_;
        measure_start_screen_x_ = x;
        measure_start_screen_y_ = y;
        Axes* side              = nullptr;
        measure_start_snapped_ =
            measure_point_at(x, y, measure_start_data_x_, measure_start_data_y_, true, &side);
        measure_start_host_y_ = measure_start_data_y_;
        measure_start_axes_   = side;
        measure_end_axes_     = side;
        measure_end_data_x_   = measure_start_data_x_;
        measure_end_data_y_   = measure_start_data_y_;
        measure_end_snapped_  = measure_start_snapped_;
        mode_                 = InteractionMode::Dragging;
    }
    else if (action == ACTION_RELEASE && measure_dragging_)
    {
        set_measure_end(x, y, true);
        measure_dragging_ = false;
        mode_             = InteractionMode::Idle;

        // Check if the mouse barely moved — treat as a click (first point)
        auto  dx_px     = static_cast<float>(x - measure_start_screen_x_);
        auto  dy_px     = static_cast<float>(y - measure_start_screen_y_);
        float move_dist = std::sqrt(dx_px * dx_px + dy_px * dy_px);
        if (move_dist < click_distance())
        {
            // This was a click, not a drag — enter two-click mode
            SPECTRA_LOG_DEBUG("input", "Measure: first click placed (two-click mode)");
            measure_click_state_ = 1;
        }
        else
        {
            // This was a drag — measurement is complete
            SPECTRA_LOG_DEBUG("input", "Finishing measure drag");
            measure_click_state_ = 2;
        }
    }
}

// ─── Cursors tool: a click places a cursor, a drag moves it ──────────────────

bool InputHandler::cursor_dragging() const
{
    return data_interaction_ && data_interaction_->is_cursor_dragging();
}

void InputHandler::handle_mouse_button_cursors(int action, double x, double y)
{
    if (!data_interaction_ || !figure_ || !active_axes_)
        return;
    const bool free = (mods_ & MOD_ALT) != 0;
    if (action == ACTION_PRESS && mode_ == InteractionMode::Idle)
    {
        cursor_screen_x_ = x;
        cursor_screen_y_ = y;
        data_interaction_->press_cursor(*figure_,
                                        *active_axes_,
                                        x,
                                        y,
                                        MEASURE_SNAP_PX * std::max(1.0f, ui_scale_),
                                        free);
        mode_ = InteractionMode::Dragging;
    }
    else if (action == ACTION_RELEASE && cursor_dragging())
    {
        data_interaction_->end_cursor_drag(x, y, free);
        mode_ = InteractionMode::Idle;
    }
}

void InputHandler::handle_mouse_move_cursors(double x, double y)
{
    cursor_screen_x_ = x;
    cursor_screen_y_ = y;
    data_interaction_->drag_cursor(x, y, (mods_ & MOD_ALT) != 0);
}

void InputHandler::set_measure_end(double x, double y, bool now)
{
    if (!measure_axes_)
        return;
    Axes* side = nullptr;
    measure_end_snapped_ =
        measure_point_at(x, y, measure_end_data_x_, measure_end_data_y_, now, &side);
    // A free point is read on the Y axis of the other end.
    if (!measure_end_snapped_ && measure_start_snapped_ && measure_start_axes_)
    {
        side                = measure_start_axes_;
        measure_end_data_y_ = AxisMapping(*side).to_data_y(y);
    }
    measure_end_axes_ = side;
    if (!measure_start_snapped_)
    {
        Axes* host            = measure_axes_;
        measure_start_axes_   = side;
        measure_start_data_y_ = side == host
                                    ? measure_start_host_y_
                                    : AxisMapping(*side).to_data_y(
                                          AxisMapping(*host).to_screen_y(measure_start_host_y_));
    }
}

void InputHandler::clear_measure_axes()
{
    measure_axes_       = nullptr;
    measure_start_axes_ = nullptr;
    measure_end_axes_   = nullptr;
}

// ─── Measure drag/tracking on mouse move ────────────────────────────────────

void InputHandler::handle_mouse_move_measure(double x, double y)
{
    if (!measure_axes_)
        return;
    measure_screen_x_ = x;
    measure_screen_y_ = y;
    set_measure_end(x, y, false);
}

}   // namespace spectra
