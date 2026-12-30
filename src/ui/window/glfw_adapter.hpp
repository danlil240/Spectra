#pragma once

#ifdef SPECTRA_USE_GLFW

    #include <cstdint>
    #include <optional>
    #include <string>

    #include "ui/window/window_placement.hpp"

struct GLFWwindow;

namespace spectra
{

class GlfwAdapter
{
   public:
    GlfwAdapter() = default;
    ~GlfwAdapter();

    GlfwAdapter(const GlfwAdapter&)            = delete;
    GlfwAdapter& operator=(const GlfwAdapter&) = delete;

    // Initialize GLFW and create a window.  It is hidden until show_window(),
    // or until WindowManager has its first frame.  With @p was it opens as a
    // window was left, beside @p others that did so before it.  @p addon: the add-on
    // its app was started for, see this_desktop_app_id().
    bool init(uint32_t               width,
              uint32_t               height,
              const std::string&     title,
              const WindowPlacement* was    = nullptr,
              int                    others = 0,
              const std::string&     addon  = {});
    // Where that was; nothing without it.
    const std::optional<WindowPlacement>& placement() const { return placement_; }

    // Shutdown and destroy window
    void shutdown();

    // Destroy only this window (does NOT call glfwTerminate).
    // Use this when closing one window in a multi-window setup.
    void destroy_window();

    // Release ownership of the window handle without destroying it.
    // Use when another owner (e.g. WindowManager) already destroyed
    // the GLFW window.
    void release_window() { window_ = nullptr; }

    // Terminate the entire GLFW library.  Call once after all windows
    // have been destroyed (typically at application exit).
    static void terminate();

    // Poll events (call once per frame)
    void poll_events();

    // Check if window should close
    bool should_close() const;

    // Get the native window handle (for Vulkan surface creation)
    void* native_window() const;

    // Get current framebuffer size
    void framebuffer_size(uint32_t& width, uint32_t& height) const;

    // Get window position on screen (top-left corner)
    void window_pos(int& x, int& y) const;

    // Get window size in screen coordinates
    void window_size(int& width, int& height) const;

    void show_window();

   private:
    GLFWwindow*                    window_ = nullptr;
    std::optional<WindowPlacement> placement_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_GLFW
