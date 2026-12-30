#ifdef SPECTRA_USE_GLFW

    #include "glfw_adapter.hpp"

    #include "glfw_utils.hpp"
    #include "window_placement.hpp"
    #include <cmath>
    #include <spectra/logger.hpp>

    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>
namespace spectra
{

GlfwAdapter::~GlfwAdapter()
{
    shutdown();
}

bool GlfwAdapter::init(uint32_t               width,
                       uint32_t               height,
                       const std::string&     title,
                       const WindowPlacement* was,
                       int                    others,
                       const std::string&     addon)
{
    configure_glfw_platform();
    if (!glfwInit())
    {
        SPECTRA_LOG_ERROR("glfw", "Failed to initialize GLFW");
        return false;
    }

    #ifndef __EMSCRIPTEN__
    // Browser builds render through WebGPU onto the canvas, not Vulkan.
    if (!glfwVulkanSupported())
    {
        SPECTRA_LOG_ERROR("glfw", "GLFW: Vulkan not supported");
        glfwTerminate();
        return false;
    }
    #endif

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);   // No OpenGL context
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    // In a browser: size the canvas backing store at devicePixelRatio x its CSS
    // size, so the browser does not upscale (and blur) the plot on HiDPI displays.
    // The window size stays in CSS pixels, which is what mouse events report.
    // On Windows and X11: a window as large as on a display at 100 %, and again
    // so after it is moved to a display of another scale.
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    set_app_id_hints(this_desktop_app_id(addon));

    #ifndef __EMSCRIPTEN__
    if (was)
    {
        placement_           = place_window_again(*was, glfw_displays(), others);
        const WindowRect& at = placement_->rect;
        width  = static_cast<uint32_t>(std::max(1L, std::lround(at.w / placement_->scale)));
        height = static_cast<uint32_t>(std::max(1L, std::lround(at.h / placement_->scale)));
    }
    // Never open larger than the screen: a 1500x900 default overflows a small
    // laptop display.  Scale down (keeping the aspect ratio) to fit the
    // primary monitor's work area with a margin.
    else if (GLFWmonitor* mon = glfwGetPrimaryMonitor())
    {
        ScreenWorkArea wa;
        glfwGetMonitorWorkarea(mon, &wa.x, &wa.y, &wa.w, &wa.h);
        wa = work_area_in_window_units(wa, mon);
        const auto fit =
            fit_window_to_work_area(static_cast<int>(width), static_cast<int>(height), wa);
        if (fit.first != static_cast<int>(width) || fit.second != static_cast<int>(height))
        {
            SPECTRA_LOG_INFO("glfw",
                             "Window {}x{} does not fit the {}x{} work area; opening at {}x{}",
                             width,
                             height,
                             wa.w,
                             wa.h,
                             fit.first,
                             fit.second);
            width  = static_cast<uint32_t>(fit.first);
            height = static_cast<uint32_t>(fit.second);
        }
    }
    #endif

    #ifndef __EMSCRIPTEN__
    // Shown when its first frame is ready (WindowManager::show_new_window()).
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    #endif
    window_ = glfwCreateWindow(static_cast<int>(width),
                               static_cast<int>(height),
                               title.c_str(),
                               nullptr,
                               nullptr);

    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);

    if (!window_)
    {
        SPECTRA_LOG_ERROR("glfw", "Failed to create GLFW window");
        glfwTerminate();
        return false;
    }

    // NOTE: No GLFW callbacks are installed here.  WindowManager owns all
    // callbacks for every window (initial and secondary).  Installing
    // callbacks here would cause ImGui's callback chaining to invoke them
    // with the wrong user-pointer type (WindowManager* vs GlfwAdapter*),
    // resulting in a segfault.

    set_window_icon(window_);

    if (placement_)
    {
        const WindowRect& at = placement_->rect;
        if (placement_->positioned && glfw_places_windows())
            glfwSetWindowPos(window_, at.x, at.y);
        int w = 0;
        int h = 0;
        glfwGetWindowSize(window_, &w, &h);
        if (w != at.w || h != at.h)   // made for the scale of the primary monitor
            glfwSetWindowSize(window_, at.w, at.h);
        if (placement_->maximized)
            glfwMaximizeWindow(window_);
    }
    return true;
}

void GlfwAdapter::shutdown()
{
    destroy_window();
    terminate();
}

void GlfwAdapter::destroy_window()
{
    if (window_)
    {
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }
}

void GlfwAdapter::terminate()
{
    glfwTerminate();
}

void GlfwAdapter::poll_events()
{
    glfwPollEvents();
}

bool GlfwAdapter::should_close() const
{
    return (window_ ? glfwWindowShouldClose(window_) : 1) != 0;
}

void* GlfwAdapter::native_window() const
{
    return static_cast<void*>(window_);
}

void GlfwAdapter::framebuffer_size(uint32_t& width, uint32_t& height) const
{
    if (window_)
    {
        int w = 0;
        int h = 0;
        glfwGetFramebufferSize(window_, &w, &h);
        width  = static_cast<uint32_t>(w);
        height = static_cast<uint32_t>(h);
    }
    else
    {
        width  = 0;
        height = 0;
    }
}

void GlfwAdapter::window_pos(int& x, int& y) const
{
    if (window_)
    {
        glfwGetWindowPos(window_, &x, &y);
    }
    else
    {
        x = 0;
        y = 0;
    }
}

void GlfwAdapter::window_size(int& width, int& height) const
{
    if (window_)
    {
        glfwGetWindowSize(window_, &width, &height);
    }
    else
    {
        width  = 0;
        height = 0;
    }
}

void GlfwAdapter::show_window()
{
    if (window_)
        show_window_on_screen(window_, /*positioned=*/false);
}

}   // namespace spectra

#endif   // SPECTRA_USE_GLFW
