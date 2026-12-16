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
// Linux/X11: served from inside the app as image/png (no xclip needed; xclip
// is used only where libX11 cannot be loaded).  Wayland: wl-copy.
bool copy_image_to_clipboard(const uint8_t* png_bytes, size_t size, std::string* error = nullptr);

}   // namespace spectra::platform
