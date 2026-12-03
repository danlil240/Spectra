#pragma once

// When a mouse gesture on a live plot turns Y auto-fit off.
//
// A live plot keeps fitting Y to the data until the user takes Y over.  Dragging the plot to
// look at another stretch of time is a pan of X: the Y range the drag shifts along the way (a
// slightly crooked hand, or the fit still catching up) is not a choice, so it leaves auto-fit on.
// Y auto-fit goes off only for an explicit Y change: a Y-axis drag or zoom, the wheel, or a pan
// that clearly travels vertically.  Fit turns it back on.

#include <cmath>

namespace spectra::adapters::ros2
{

// Vertical pointer travel (pixels) below which a pan counts as a pan of X only.
inline constexpr float kYPanDeadZonePx = 8.0f;

inline bool pointer_moved_in_y(float press_y, float pointer_y)
{
    return std::fabs(pointer_y - press_y) >= kYPanDeadZonePx;
}

// `pan_gesture`: the plot is being dragged (not a Y-axis drag or a zoom).
// `y_limits_changed`: the Y range differs from the one at the start of the gesture.
// `pointer_moved_y`: see pointer_moved_in_y().
inline bool gesture_holds_manual_y(bool pan_gesture, bool y_limits_changed, bool pointer_moved_y)
{
    return y_limits_changed && (!pan_gesture || pointer_moved_y);
}

}   // namespace spectra::adapters::ros2
