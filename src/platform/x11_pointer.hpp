#pragma once

#include <optional>

namespace spectra::platform
{

// Whether the left mouse button is down now, asked from the X server (libX11 is
// loaded at run time).  Empty where that is not possible (not Linux, no libX11,
// no display).  Right only for windows on X11 or XWayland.
std::optional<bool> x11_left_button_down();

}   // namespace spectra::platform
