#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace spectra::platform
{

// Copy a PNG-encoded image to the system clipboard.
// Returns true on success.  On failure, `error` (when given) says why in words
// a toast can show, e.g. which package to install.
//
// Linux: an app window on X11 or XWayland serves the image itself as
// image/png (no xclip needed); a native Wayland window, or no window in a
// Wayland session, uses wl-copy.  See clipboard_route().
bool copy_image_to_clipboard(const uint8_t* png_bytes, size_t size, std::string* error = nullptr);

// Which clipboard copy_image_to_clipboard() tries first.  Decided by the
// platform the app's windows run on (GLFW_PLATFORM_X11 also under XWayland,
// GLFW_PLATFORM_WAYLAND for native Wayland windows; 0 = no window), not by
// the session: a Wayland session runs Spectra under XWayland by default.
enum class ClipboardRoute
{
    X11First,       // the app's own X11 selection owner (fallback: wl-copy / xclip)
    WaylandFirst,   // wl-copy
};
ClipboardRoute clipboard_route(bool has_wayland, bool has_x11, int glfw_platform_id);

}   // namespace spectra::platform
