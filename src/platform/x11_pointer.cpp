#include "x11_pointer.hpp"

#if defined(__linux__) && !defined(__EMSCRIPTEN__) && __has_include(<X11/Xlib.h>)
    #define SPECTRA_X11_POINTER 1
#else
    #define SPECTRA_X11_POINTER 0
#endif

// glfw3native.h needs both headers.
#if SPECTRA_X11_POINTER && defined(SPECTRA_USE_GLFW) && __has_include(<X11/extensions/Xrandr.h>)
    #define SPECTRA_X11_DRAG_WINDOW 1
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
    #define GLFW_EXPOSE_NATIVE_X11
    #include <GLFW/glfw3native.h>
#else
    #define SPECTRA_X11_DRAG_WINDOW 0
#endif

#if SPECTRA_X11_POINTER
    #include <X11/Xatom.h>
    #include <X11/Xlib.h>
    #include <dlfcn.h>

    #include <memory>
#endif

namespace spectra::platform
{

#if SPECTRA_X11_POINTER
namespace
{

struct CloseLib
{
    void operator()(void* lib) const { ::dlclose(lib); }
};

// libX11 and a connection of its own: the windowing library's is not ours to use.
class XConnection
{
   public:
    XConnection()
        : lib_(::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE)),
          close_(get<decltype(&XCloseDisplay)>("XCloseDisplay"))
    {
        const auto open = get<decltype(&XOpenDisplay)>("XOpenDisplay");
        if (open && close_)
            display_ = open(nullptr);
    }
    ~XConnection()
    {
        if (display_)
            close_(display_);
    }
    XConnection(const XConnection&)            = delete;
    XConnection& operator=(const XConnection&) = delete;

    Display* display() const { return display_; }

    template <typename Fn>
    Fn get(const char* name) const
    {
        return lib_ ? reinterpret_cast<Fn>(::dlsym(lib_.get(), name)) : nullptr;
    }

   private:
    std::unique_ptr<void, CloseLib> lib_;
    decltype(&XCloseDisplay)        close_;
    Display*                        display_ = nullptr;
};

}   // namespace
#endif

std::optional<bool> x11_left_button_down()
{
#if SPECTRA_X11_POINTER
    const XConnection x;
    const auto        root  = x.get<decltype(&XDefaultRootWindow)>("XDefaultRootWindow");
    const auto        query = x.get<decltype(&XQueryPointer)>("XQueryPointer");
    if (!x.display() || !root || !query)
        return std::nullopt;

    Window       root_return = 0, child = 0;
    int          root_x = 0, root_y = 0, wx = 0, wy = 0;
    unsigned int mask = 0;
    query(x.display(), root(x.display()), &root_return, &child, &root_x, &root_y, &wx, &wy, &mask);
    return (mask & Button1Mask) != 0;
#else
    return std::nullopt;
#endif
}

bool x11_prepare_drag_window(GLFWwindow* window)
{
#if SPECTRA_X11_DRAG_WINDOW
    #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
    if (glfwGetPlatform() != GLFW_PLATFORM_X11)
        return false;
    #endif
    const Window id = window ? glfwGetX11Window(window) : 0;
    if (!id)
        return false;

    const XConnection x;
    const auto        atom   = x.get<decltype(&XInternAtom)>("XInternAtom");
    const auto        set    = x.get<decltype(&XChangeWindowAttributes)>("XChangeWindowAttributes");
    const auto        change = x.get<decltype(&XChangeProperty)>("XChangeProperty");
    const auto        raise  = x.get<decltype(&XRaiseWindow)>("XRaiseWindow");
    const auto        sync   = x.get<decltype(&XSync)>("XSync");
    if (!x.display() || !atom || !set || !change || !raise || !sync)
        return false;

    XSetWindowAttributes attributes{};
    attributes.override_redirect = True;
    set(x.display(), id, CWOverrideRedirect, &attributes);
    // For the compositor: no shadow or animation of a normal window.
    const Atom type = atom(x.display(), "_NET_WM_WINDOW_TYPE", False);
    const Atom dnd  = atom(x.display(), "_NET_WM_WINDOW_TYPE_DND", False);
    change(x.display(),
           id,
           type,
           XA_ATOM,
           32,
           PropModeReplace,
           reinterpret_cast<const unsigned char*>(&dnd),
           1);
    raise(x.display(), id);
    // GLFW shows the window over its own connection: this must be done by then.
    sync(x.display(), False);
    return true;
#else
    (void)window;
    return false;
#endif
}

}   // namespace spectra::platform
