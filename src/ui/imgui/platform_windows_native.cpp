#ifdef SPECTRA_USE_IMGUI
    #include "ui/imgui/platform_windows_native.hpp"

    #ifdef SPECTRA_USE_GLFW
        #include <GLFW/glfw3.h>
    #elif defined(SPECTRA_USE_SDL3)
        #include <SDL3/SDL.h>
    #endif

    #ifdef _WIN32
        #ifndef NOMINMAX
            #define NOMINMAX
        #endif
        #include <windows.h>
        #include <dwmapi.h>
        #ifdef SPECTRA_USE_GLFW
            #define GLFW_EXPOSE_NATIVE_WIN32
            #include <GLFW/glfw3native.h>
        #endif
    #elif defined(__linux__) && defined(SPECTRA_USE_GLFW) && __has_include(<X11/Xlib.h>)
        #define SPECTRA_PANEL_WINDOWS_X11
        #define GLFW_EXPOSE_NATIVE_X11
        #include <GLFW/glfw3native.h>
        #include <X11/Xatom.h>
        #include <dlfcn.h>
        // A GLFW built for Wayland only has neither.
        #pragma weak glfwGetX11Display
        #pragma weak glfwGetX11Window
    #endif

namespace spectra::ui::native
{
    #ifdef SPECTRA_USE_SDL3
namespace
{
SDL_Window* sdl_window(void* handle)
{
    return SDL_GetWindowFromID(static_cast<SDL_WindowID>(reinterpret_cast<intptr_t>(handle)));
}
}   // namespace
    #endif

    #ifdef _WIN32
namespace
{
HWND handle_of(void* window)
{
        #ifdef SPECTRA_USE_GLFW
    return window ? glfwGetWin32Window(static_cast<GLFWwindow*>(window)) : nullptr;
        #else
    return window ? static_cast<HWND>(
                        SDL_GetPointerProperty(SDL_GetWindowProperties(sdl_window(window)),
                                               SDL_PROP_WINDOW_WIN32_HWND_POINTER,
                                               nullptr))
                  : nullptr;
        #endif
}

// Older SDKs lack these (Windows 11 and Windows 8).
constexpr DWORD kCornerPreference = 33;
constexpr DWORD kCornerRound      = 2;
constexpr DWORD kCloak            = 13;

void cloak(HWND hwnd, bool on)
{
    const BOOL value = on ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kCloak, &value, sizeof(value));
}
}   // namespace
    #endif

    #ifdef SPECTRA_PANEL_WINDOWS_X11
namespace
{
// GLFW loads Xlib at run time; linking it would add a dependency.
struct Xlib
{
    decltype(&XSetTransientForHint) set_transient_for = nullptr;
    decltype(&XInternAtom)          intern_atom       = nullptr;
    decltype(&XChangeProperty)      change_property   = nullptr;

    Xlib()
    {
        void* lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        if (!lib)
            return;
        set_transient_for =
            reinterpret_cast<decltype(set_transient_for)>(dlsym(lib, "XSetTransientForHint"));
        intern_atom = reinterpret_cast<decltype(intern_atom)>(dlsym(lib, "XInternAtom"));
        change_property =
            reinterpret_cast<decltype(change_property)>(dlsym(lib, "XChangeProperty"));
    }
};

const Xlib& xlib()
{
    static const Xlib functions;
    return functions;
}

// nullptr where the windows are not of X11.
Display* x11_display()
{
    if (!glfwGetX11Display || !glfwGetX11Window)
        return nullptr;
        #if GLFW_VERSION_MAJOR > 3 || GLFW_VERSION_MINOR >= 4
    if (glfwGetPlatform() != GLFW_PLATFORM_X11)
        return nullptr;
        #endif
    return glfwGetX11Display();
}
}   // namespace
    #endif

void screen_position(void* window, int& x, int& y)
{
    x = y = 0;
    if (!window)
        return;
    #ifdef SPECTRA_USE_GLFW
    glfwGetWindowPos(static_cast<GLFWwindow*>(window), &x, &y);
    #elif defined(SPECTRA_USE_SDL3)
    SDL_GetWindowPosition(sdl_window(window), &x, &y);
    #endif
}

void set_owner(void* window, void* owner)
{
    #ifdef _WIN32
    if (const HWND hwnd = handle_of(window))
        SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(handle_of(owner)));
    #elif defined(SPECTRA_PANEL_WINDOWS_X11)
    Display* const display = x11_display();
    if (display && xlib().set_transient_for)
        xlib().set_transient_for(display,
                                 glfwGetX11Window(static_cast<GLFWwindow*>(window)),
                                 glfwGetX11Window(static_cast<GLFWwindow*>(owner)));
    #elif defined(SPECTRA_USE_SDL3)
    SDL_SetWindowParent(sdl_window(window), sdl_window(owner));
    #else
    (void)window;
    (void)owner;
    #endif
}

void prepare_panel_window(void* window, void* owner)
{
    set_owner(window, owner);
    #ifdef _WIN32
    const HWND hwnd = handle_of(window);
    if (!hwnd)
        return;
    DwmSetWindowAttribute(hwnd, kCornerPreference, &kCornerRound, sizeof(kCornerRound));
    // One row of frame under the content is enough for the shadow.
    const MARGINS margins{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    #elif defined(SPECTRA_PANEL_WINDOWS_X11)
    Display* const display = x11_display();
    if (!display || !xlib().intern_atom || !xlib().change_property)
        return;
    // Not an application of its own: no entry in the dock, and GNOME does not
    // announce the label of a drag as a window that is ready.
    const auto atom = [display](const char* name)
    { return xlib().intern_atom(display, name, False); };
    const Atom not_listed[] = {atom("_NET_WM_STATE_SKIP_TASKBAR"),
                               atom("_NET_WM_STATE_SKIP_PAGER")};
    xlib().change_property(display,
                           glfwGetX11Window(static_cast<GLFWwindow*>(window)),
                           atom("_NET_WM_STATE"),
                           XA_ATOM,
                           32,
                           PropModeAppend,
                           reinterpret_cast<const unsigned char*>(not_listed),
                           2);
    #endif
}

void hide_until_drawn(void* window)
{
    #ifdef _WIN32
    if (const HWND hwnd = handle_of(window))
        cloak(hwnd, true);
    #elif defined(SPECTRA_USE_GLFW)
    glfwSetWindowOpacity(static_cast<GLFWwindow*>(window), 0.0f);
    #elif defined(SPECTRA_USE_SDL3)
    SDL_SetWindowOpacity(sdl_window(window), 0.0f);
    #endif
}

void reveal(void* window, float alpha)
{
    #ifdef _WIN32
    if (const HWND hwnd = handle_of(window))
        cloak(hwnd, false);
    (void)alpha;   // the window has it already
    #elif defined(SPECTRA_USE_GLFW)
    glfwSetWindowOpacity(static_cast<GLFWwindow*>(window), alpha);
    #elif defined(SPECTRA_USE_SDL3)
    SDL_SetWindowOpacity(sdl_window(window), alpha);
    #endif
}

void hide(void* window)
{
    #ifdef SPECTRA_USE_GLFW
    glfwHideWindow(static_cast<GLFWwindow*>(window));
    #elif defined(SPECTRA_USE_SDL3)
    SDL_HideWindow(sdl_window(window));
    #endif
}

void set_viewport(void* window, void* viewport)
{
    #if defined(_WIN32) && defined(SPECTRA_USE_GLFW)
    // imgui_impl_glfw.cpp takes it back only with a GLFW older than 3.4.
    if (const HWND hwnd = handle_of(window))
        SetPropA(hwnd, "IMGUI_VIEWPORT", viewport);
    #else
    (void)window;
    (void)viewport;
    #endif
}
}   // namespace spectra::ui::native
#endif   // SPECTRA_USE_IMGUI
