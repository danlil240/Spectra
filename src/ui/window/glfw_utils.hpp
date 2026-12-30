#pragma once

#ifdef SPECTRA_USE_GLFW

    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>
    #include <cstdlib>
    #include <cstring>
    #include <spectra/logger.hpp>
    #include <stb_image.h>
    #include <string>
    #include <vector>

    #include "app_identity.hpp"
    #include "glfw_platform_policy.hpp"
    #include "window_placement.hpp"

    #if __has_include("spectra_icon_embedded.hpp")
        #include "spectra_icon_embedded.hpp"
        #define SPECTRA_HAS_EMBEDDED_ICON 1
    #else
        #define SPECTRA_HAS_EMBEDDED_ICON 0
    #endif

namespace spectra
{

// Must run before the first glfwInit(). Vulkan queries can initialize GLFW
// before GlfwAdapter::init(), so every initialization entry point calls this
// idempotent helper.
inline void configure_glfw_platform()
{
    static const bool configured = []()
    {
    #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
        const char* wayland        = std::getenv("WAYLAND_DISPLAY");
        const char* x11            = std::getenv("DISPLAY");
        const char* wayland_native = std::getenv("SPECTRA_WAYLAND_NATIVE");

        const auto preference = choose_glfw_platform(wayland ? wayland : "",
                                                     x11 ? x11 : "",
                                                     wayland_native ? wayland_native : "");
        switch (preference)
        {
            case GlfwPlatformPreference::X11:
            {
                glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
                SPECTRA_LOG_INFO(
                    "glfw",
                    "Wayland session detected; using XWayland for correct tab tear-off behavior");
                break;
            }
            case GlfwPlatformPreference::Automatic:
                break;
        }
        #ifdef __APPLE__
        // The Vulkan loader that Spectra is linked to.  GLFW looks for one by its
        // bare name, which does not find that of Homebrew on Apple Silicon.
        glfwInitVulkanLoader(vkGetInstanceProcAddr);
        #endif
    #endif
        return true;
    }();
    (void)configured;
}

// Downscale RGBA image to target_size x target_size using box filter.
// Returns empty vector if src is already <= target_size.
inline std::vector<unsigned char> downscale_icon(const unsigned char* src,
                                                 int                  src_w,
                                                 int                  src_h,
                                                 int                  target_size)
{
    if (src_w <= target_size && src_h <= target_size)
        return {};

    std::vector<unsigned char> dst(target_size * target_size * 4);
    const float                sx = static_cast<float>(src_w) / target_size;
    const float                sy = static_cast<float>(src_h) / target_size;

    for (int dy = 0; dy < target_size; ++dy)
    {
        for (int dx = 0; dx < target_size; ++dx)
        {
            int x0 = static_cast<int>(dx * sx);
            int y0 = static_cast<int>(dy * sy);
            int x1 = static_cast<int>((dx + 1) * sx);
            int y1 = static_cast<int>((dy + 1) * sy);
            if (x1 > src_w)
                x1 = src_w;
            if (y1 > src_h)
                y1 = src_h;

            float r = 0, g = 0, b = 0, a = 0;
            int   count = 0;
            for (int py = y0; py < y1; ++py)
            {
                for (int px = x0; px < x1; ++px)
                {
                    const unsigned char* p = src + (py * src_w + px) * 4;
                    r += p[0];
                    g += p[1];
                    b += p[2];
                    a += p[3];
                    ++count;
                }
            }

            unsigned char* d = dst.data() + (dy * target_size + dx) * 4;
            if (count > 0)
            {
                d[0] = static_cast<unsigned char>(r / count);
                d[1] = static_cast<unsigned char>(g / count);
                d[2] = static_cast<unsigned char>(b / count);
                d[3] = static_cast<unsigned char>(a / count);
            }
            else
            {
                std::memset(d, 0, 4);
            }
        }
    }
    return dst;
}

// Whether the window system tells and takes the place of a window.
inline bool glfw_places_windows()
{
    #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
    return glfwGetPlatform() != GLFW_PLATFORM_WAYLAND;
    #else
    return true;
    #endif
}

// What glfwCreateWindow() multiplies the size of a window with on this monitor,
// with GLFW_SCALE_TO_MONITOR: the scale of the monitor on Windows and X11.
inline float new_window_scale(GLFWmonitor* monitor)
{
    float scale = 1.0f;
    #ifndef __APPLE__
    if (monitor && glfw_places_windows())   // not on Wayland
        glfwGetMonitorContentScale(monitor, &scale, nullptr);
    #else
    (void)monitor;
    #endif
    return scale > 0.0f ? scale : 1.0f;
}

// The work area in the units that glfwCreateWindow() takes.
inline ScreenWorkArea work_area_in_window_units(ScreenWorkArea area, GLFWmonitor* monitor)
{
    const float scale = new_window_scale(monitor);
    area.w            = static_cast<int>(static_cast<float>(area.w) / scale);
    area.h            = static_cast<int>(static_cast<float>(area.h) / scale);
    return area;
}

// The displays, the primary one first.
inline std::vector<DisplayArea> glfw_displays()
{
    std::vector<DisplayArea> displays;
    int                      count    = 0;
    GLFWmonitor**            monitors = glfwGetMonitors(&count);
    for (int i = 0; monitors && i < count; ++i)
    {
        DisplayArea d;
        glfwGetMonitorWorkarea(monitors[i], &d.work.x, &d.work.y, &d.work.w, &d.work.h);
        d.scale = new_window_scale(monitors[i]);
        displays.push_back(d);
    }
    return displays;
}

// Name the app of the windows created from now on (also those of panels: the
// hints stay): @p app_id is a desktop_app_id().  On GNOME/Wayland, the title bar
// icon comes from the .desktop file matching this app_id, not from
// glfwSetWindowIcon().  Without a class GLFW takes the window title, and each
// window is an app of its own for the desktop.
// Must be called BEFORE glfwCreateWindow().
inline void set_app_id_hints([[maybe_unused]] const std::string& app_id)
{
    #ifndef __EMSCRIPTEN__
    glfwWindowHintString(GLFW_X11_CLASS_NAME, window_class(app_id).c_str());
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, app_id.c_str());
        #ifdef GLFW_WAYLAND_APP_ID
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, app_id.c_str());
        #endif
    #endif
}

inline void set_window_icon(GLFWwindow* window)
{
    if (!window)
        return;

    constexpr int ICON_SIZES[] = {16, 32, 48};
    constexpr int N            = sizeof(ICON_SIZES) / sizeof(ICON_SIZES[0]);

    // Helper: given raw RGBA pixels, set the GLFW window icon and return true.
    auto apply_icon = [&](unsigned char* pixels, int w, int h, bool needs_free) -> bool
    {
        std::vector<unsigned char> buffers[N];
        GLFWimage                  images[N];

        for (int i = 0; i < N; ++i)
        {
            buffers[i] = downscale_icon(pixels, w, h, ICON_SIZES[i]);
            if (!buffers[i].empty())
            {
                images[i].width  = ICON_SIZES[i];
                images[i].height = ICON_SIZES[i];
                images[i].pixels = buffers[i].data();
            }
            else
            {
                images[i].width  = w;
                images[i].height = h;
                images[i].pixels = pixels;
            }
        }

        glfwSetWindowIcon(window, N, images);
        if (needs_free)
            stbi_image_free(pixels);
        return true;
    };

    // 1. Try embedded icon (always available in a normal build)
    #if SPECTRA_HAS_EMBEDDED_ICON
    {
        int            w = 0, h = 0, channels = 0;
        unsigned char* pixels = stbi_load_from_memory(SpectraIcon_png_data,
                                                      static_cast<int>(SpectraIcon_png_size),
                                                      &w,
                                                      &h,
                                                      &channels,
                                                      4);
        if (pixels)
        {
            apply_icon(pixels, w, h, true);
            return;
        }
    }
    #endif

    // 2. Fall back to file on disk (dev tree + installed locations)
    const char* icon_paths[] = {
        "icons/spectra_icon.png",
        "../icons/spectra_icon.png",
        "../../icons/spectra_icon.png",
        "../../../icons/spectra_icon.png",
        "/usr/share/icons/hicolor/256x256/apps/spectra.png",
        "/usr/local/share/icons/hicolor/256x256/apps/spectra.png",
    };

    for (const char* path : icon_paths)
    {
        int            w = 0, h = 0, channels = 0;
        unsigned char* pixels = stbi_load(path, &w, &h, &channels, 4);
        if (pixels)
        {
            apply_icon(pixels, w, h, true);
            return;
        }
    }

    SPECTRA_LOG_WARN("glfw", "Could not load window icon (spectra_icon.png)");
}

// The monitor showing most of @p win (its outer frame), or the primary one when
// it overlaps none.  Null without monitors.
inline GLFWmonitor* monitor_of_window(GLFWwindow* win)
{
    int           count    = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    if (win && monitors && count > 0)
    {
        std::vector<ScreenWorkArea> areas(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i)
            glfwGetMonitorWorkarea(monitors[i], &areas[i].x, &areas[i].y, &areas[i].w, &areas[i].h);
        int x = 0, y = 0, w = 0, h = 0, fl = 0, ft = 0, fr = 0, fb = 0;
        glfwGetWindowPos(win, &x, &y);
        glfwGetWindowSize(win, &w, &h);
        glfwGetWindowFrameSize(win, &fl, &ft, &fr, &fb);
        const int i = work_area_with_most_overlap(x - fl, y - ft, w + fl + fr, h + ft + fb, areas);
        if (i >= 0)
            return monitors[i];
    }
    return glfwGetPrimaryMonitor();
}

// Work area of that monitor.  Clamping against the window's own monitor keeps a
// window the OS placed on a secondary display there.
inline bool work_area_for_window(GLFWwindow* win, ScreenWorkArea& out)
{
    GLFWmonitor* monitor = monitor_of_window(win);
    if (!monitor)
        return false;
    glfwGetMonitorWorkarea(monitor, &out.x, &out.y, &out.w, &out.h);
    return out.w > 0 && out.h > 0;
}

// Moves @p win fully into the work area of the monitor it is on (not the
// primary one: that would move it off a secondary display).  Windows only keeps
// a new window on its monitor, so a tall one in a late cascade slot ended under
// the taskbar.
inline void pull_window_into_work_area(GLFWwindow* win)
{
    ScreenWorkArea wa;
    if (!work_area_for_window(win, wa))
        return;
    int x = 0, y = 0, w = 0, h = 0, fl = 0, ft = 0, fr = 0, fb = 0;
    glfwGetWindowPos(win, &x, &y);
    glfwGetWindowSize(win, &w, &h);
    glfwGetWindowFrameSize(win, &fl, &ft, &fr, &fb);
    const auto pos = keep_window_in_work_area(x, y, w, h, fl, ft, fr, fb, wa);
    if (pos.first != x || pos.second != y)
        glfwSetWindowPos(win, pos.first, pos.second);
}

// Shows a window created hidden.  Unless it is @p positioned already, the
// window system picks its place, which is then corrected.
inline void show_window_on_screen(GLFWwindow* win, bool positioned)
{
    #if defined(_WIN32) || defined(__APPLE__)
    // The place is known while the window is hidden.
    if (!positioned)
        pull_window_into_work_area(win);
    glfwShowWindow(win);
    #elif defined(__EMSCRIPTEN__)
    (void)positioned;
    glfwShowWindow(win);
    #else
    // An X11 window manager picks it when the window appears; a position set
    // before that would count as ours.
    glfwShowWindow(win);
    if (!positioned)
        pull_window_into_work_area(win);
    #endif
}

}   // namespace spectra

#endif   // SPECTRA_USE_GLFW
