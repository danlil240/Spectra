#pragma once

#include <cstddef>
#include <string>

namespace spectra::platform
{

// Text larger than this is sent with the ICCCM INCR protocol, in pieces of this
// size.  Tk reads at most ~400 KB in one property and many X servers cap one
// request at 256 KB, so a large selection written in one go cannot be pasted
// everywhere (GLFW writes it in one go).
inline constexpr size_t X11_CLIPBOARD_CHUNK_BYTES = 64u * 1024u;

// Own the X11 CLIPBOARD selection with `text` and serve it from a background
// thread on a private X connection (libX11 is loaded at run time), with INCR for
// large text.  Replaces any text this server held before.  The server stops when
// another client takes the selection over, or at exit.
// Returns false where that is not possible (not Linux, no libX11, no display);
// the caller then uses its normal clipboard path.
bool x11_serve_clipboard_text(std::string text);

// Same for a PNG image, offered as image/png (with INCR for large images), so
// Copy as Image works on X11 without xclip or xsel.  Replaces what this server
// held before.
bool x11_serve_clipboard_png(std::string png);

// Stop serving (the selection is dropped if this server still owns it).
void x11_stop_clipboard_server();

// True while the server owns the selection or still finishes a transfer.
bool x11_clipboard_server_active();

}   // namespace spectra::platform
