#include "text_clipboard.hpp"

#include "x11_clipboard.hpp"

#include <cstring>
#include <string>

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#endif

namespace spectra::platform
{

void set_clipboard_text(const char* text)
{
#ifdef SPECTRA_USE_GLFW
    #if defined(__linux__) && !defined(__EMSCRIPTEN__) \
        && (GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4))
    // GLFW writes the whole text into one X property (no INCR), which Tk and
    // other X11 apps cannot read past a few hundred KB.
    if (text && glfwGetPlatform() == GLFW_PLATFORM_X11
        && std::strlen(text) > X11_CLIPBOARD_CHUNK_BYTES
        && x11_serve_clipboard_text(std::string(text)))
        return;
    #endif
    glfwSetClipboardString(nullptr, text);
#else
    (void)text;
#endif
}

}   // namespace spectra::platform
