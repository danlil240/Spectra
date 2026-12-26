#pragma once

#ifdef SPECTRA_USE_SDL3

    #include <cstdint>
    #include <optional>
    #include <string>
    #include <vector>

    #include "ui/window/window_placement.hpp"

struct SDL_Window;

namespace spectra
{

// SDL makes a window as large in pixels as it is told; where the display has a
// scale and the window system does not apply it, enlarges the new window by it.
void scale_new_window_to_display(SDL_Window* window, int& width, int& height);

// The displays, the primary one first, for a window that was made for @p scale.
std::vector<DisplayArea> sdl3_displays(float scale);

class Sdl3Adapter
{
   public:
    Sdl3Adapter() = default;
    ~Sdl3Adapter();

    Sdl3Adapter(const Sdl3Adapter&)            = delete;
    Sdl3Adapter& operator=(const Sdl3Adapter&) = delete;

    // With @p was the window opens as one was left, beside @p others that did so
    // before it.
    bool init(uint32_t               width,
              uint32_t               height,
              const std::string&     title,
              const WindowPlacement* was    = nullptr,
              int                    others = 0);
    // Where that was; nothing without it.
    const std::optional<WindowPlacement>& placement() const { return placement_; }
    void                                  shutdown();
    void                                  destroy_window();
    void                                  release_window() { window_ = nullptr; }

    static void terminate();

    // Event pumping, mirroring GlfwAdapter (single-window path without a
    // WindowManager).  Drain the SDL queue and set should_close() on quit or
    // a close request for this adapter's window.
    void poll_events();
    // Block until an event arrives or timeout_seconds pass, then drain.
    void wait_events_timeout(double timeout_seconds);

    bool  should_close() const { return should_close_; }
    void* native_window() const;
    void  framebuffer_size(uint32_t& width, uint32_t& height) const;
    void  window_pos(int& x, int& y) const;
    void  window_size(int& width, int& height) const;
    void  show_window();

   private:
    SDL_Window*                    window_       = nullptr;
    bool                           should_close_ = false;
    bool                           sdl_owned_    = false;
    std::optional<WindowPlacement> placement_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_SDL3
