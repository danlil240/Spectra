#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <functional>

// Panels outside the Spectra window (Dear ImGui multi-viewports).
//
// A panel stays in the ImGui context of its window; only the OS surface it is
// drawn on changes.  Positions stay relative to the Spectra window, also on the
// other surfaces: the backends below are ImGui's own with their position calls
// redirected (imgui_glfw_backend.cpp, imgui_sdl3_backend.cpp).
//
// All functions work on the current ImGui context.  They do nothing where the
// platform cannot place windows (native Wayland, headless, browser).
namespace spectra::ui
{
struct PlatformWindowEvents
{
    // `window` is the GLFWwindow* / SDL_Window* of a panel.
    std::function<void(void* window)> created;
};

// After both ImGui backends are initialised.
void init_platform_windows();
void set_platform_window_events(PlatformWindowEvents events);
// Before the ImGui backends are shut down.
void shutdown_platform_windows();
// Runs `rebuild`, which shuts the renderer backend down and initialises it
// again.  The panels get new windows with the next frame.
void rebuild_renderer_backend(const std::function<void()>& rebuild);

bool platform_windows_enabled();
// The window that `window` stays above: that of the panel for its menus, drop-down
// lists and tooltips, the Spectra window for a panel.  nullptr for others.
void* platform_window_owner(void* window);
// The next frame opens or closes a panel's window: do not go idle before it.
bool platform_windows_need_frame();

// Before ImGui::NewFrame().
void platform_windows_new_frame();

// Before the platform backend's new frame.  A frame that was not drawn
// (minimised, no swapchain image) ends without present_platform_windows(), and
// the backend expects every listed viewport to have its window.
void finish_undrawn_frame();
// After ImGui::NewFrame(): see PlatformWindowScope.  ImGui::GetBackgroundDrawList()
// and GetForegroundDrawList() outside of a window are the Spectra window's then.
void keep_windows_in_main();
// Between the last widget and ImGui::Render().
void platform_windows_end_frame();
// After ImGui::Render() and before the Spectra window is presented: a panel that
// leaves is on the screen before it disappears from the Spectra window.
void present_platform_windows();
// After the Spectra window was presented: a panel that returns is drawn there
// before its own window goes, a few frames later.
void release_platform_windows();

// Windows begun in this scope may have an OS window of their own.  All others
// stay in the Spectra window, whatever their size and position.
class PlatformWindowScope
{
   public:
    PlatformWindowScope();
    ~PlatformWindowScope();
    PlatformWindowScope(const PlatformWindowScope&)            = delete;
    PlatformWindowScope& operator=(const PlatformWindowScope&) = delete;

   private:
    int before_;
};
}   // namespace spectra::ui
#endif   // SPECTRA_USE_IMGUI
