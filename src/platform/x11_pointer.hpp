#pragma once

#include <optional>

struct GLFWwindow;

namespace spectra::platform
{

// Whether the left mouse button is down now, asked from the X server (libX11 is
// loaded at run time).  Empty where that is not possible (not Linux, no libX11,
// no display).  Right only for windows on X11 or XWayland.
std::optional<bool> x11_left_button_down();

// Call before a window that follows a drag is shown.  The window manager then
// leaves it alone, as it does the drag pictures of toolkits: it does not give
// it the focus, move it or animate it, and it is above all other windows.
// False where that is not possible (not on X11 or XWayland).
bool x11_prepare_drag_window(GLFWwindow* window);

}   // namespace spectra::platform
