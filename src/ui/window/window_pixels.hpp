#pragma once

#include <cmath>

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#elif defined(SPECTRA_USE_SDL3)
    #include <SDL3/SDL.h>
#endif

namespace spectra
{

// Framebuffer pixels per window unit, the unit of window sizes, of the mouse and
// of the interface's layout.  The scale of the display on Wayland and macOS; 1 on
// X11 and Windows, where a window is as large as its framebuffer.
inline float pixels_per_window_unit([[maybe_unused]] void* native_window)
{
#ifdef SPECTRA_USE_GLFW
    if (auto* window = static_cast<GLFWwindow*>(native_window))
    {
        int   width   = 0;
        int   height  = 0;
        int   pixels  = 0;
        float content = 1.0f;
        glfwGetWindowSize(window, &width, &height);
        glfwGetFramebufferSize(window, &pixels, &height);
        glfwGetWindowContentScale(window, &content, nullptr);
        if (width <= 0 || pixels <= 0 || content <= 0.0f)
            return 1.0f;
        // One of the two, and not the ratio itself: that is a little off where
        // the framebuffer's size was rounded, or the window grew in between.
        const float ratio = static_cast<float>(pixels) / static_cast<float>(width);
        return std::abs(ratio - content) < std::abs(ratio - 1.0f) ? content : 1.0f;
    }
#elif defined(SPECTRA_USE_SDL3)
    if (auto* window = static_cast<SDL_Window*>(native_window))
    {
        const float density = SDL_GetWindowPixelDensity(window);
        return density > 0.0f ? density : 1.0f;
    }
#endif
    return 1.0f;
}

}   // namespace spectra
