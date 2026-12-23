#include "x11_pointer.hpp"

#if defined(__linux__) && !defined(__EMSCRIPTEN__) && __has_include(<X11/Xlib.h>)
    #define SPECTRA_X11_POINTER 1
#else
    #define SPECTRA_X11_POINTER 0
#endif

#if SPECTRA_X11_POINTER
    #include <X11/Xlib.h>
    #include <dlfcn.h>

    #include <memory>
#endif

namespace spectra::platform
{

std::optional<bool> x11_left_button_down()
{
#if SPECTRA_X11_POINTER
    struct CloseLib
    {
        void operator()(void* lib) const { ::dlclose(lib); }
    };
    std::unique_ptr<void, CloseLib> lib(
        ::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE));
    if (!lib)
        return std::nullopt;
    const auto open = reinterpret_cast<decltype(&XOpenDisplay)>(::dlsym(lib.get(), "XOpenDisplay"));
    const auto close =
        reinterpret_cast<decltype(&XCloseDisplay)>(::dlsym(lib.get(), "XCloseDisplay"));
    const auto root =
        reinterpret_cast<decltype(&XDefaultRootWindow)>(::dlsym(lib.get(), "XDefaultRootWindow"));
    const auto query =
        reinterpret_cast<decltype(&XQueryPointer)>(::dlsym(lib.get(), "XQueryPointer"));
    if (!open || !close || !root || !query)
        return std::nullopt;

    // A connection of its own: the windowing library's is not ours to use.
    Display* display = open(nullptr);
    if (!display)
        return std::nullopt;
    Window       root_return = 0, child = 0;
    int          root_x = 0, root_y = 0, x = 0, y = 0;
    unsigned int mask = 0;
    query(display, root(display), &root_return, &child, &root_x, &root_y, &x, &y, &mask);
    close(display);
    return (mask & Button1Mask) != 0;
#else
    return std::nullopt;
#endif
}

}   // namespace spectra::platform
