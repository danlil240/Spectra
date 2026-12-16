#pragma once

namespace spectra::platform
{

// Put text on the system clipboard (ImGui's clipboard handler, see
// imgui_integration.cpp).  On X11 a large text is served with INCR by
// x11_clipboard.hpp, so other apps can paste it; everything else goes to the
// windowing backend (GLFW).
void set_clipboard_text(const char* text);

}   // namespace spectra::platform
