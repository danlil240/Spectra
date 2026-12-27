#ifdef SPECTRA_USE_SDL3

    #include "sdl3_adapter.hpp"

    #include <SDL3/SDL.h>

    #include <algorithm>
    #include <tuple>

    #include "event_wait.hpp"
    #include "window_placement.hpp"

namespace spectra
{

void scale_new_window_to_display(SDL_Window* window, int& width, int& height)
{
    const float density = SDL_GetWindowPixelDensity(window);
    const float scale   = density > 0.0f ? SDL_GetWindowDisplayScale(window) / density : 1.0f;
    if (!(scale > 1.0f))
        return;
    ScreenWorkArea area;
    if (SDL_Rect r{}; SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &r))
        area = {r.x, r.y, r.w, r.h};
    std::tie(width, height) =
        fit_window_to_work_area(static_cast<int>(static_cast<float>(width) * scale),
                                static_cast<int>(static_cast<float>(height) * scale),
                                area);
    SDL_SetWindowSize(window, width, height);
}

std::vector<DisplayArea> sdl3_displays(float scale)
{
    std::vector<DisplayArea> out;
    const SDL_DisplayID      primary = SDL_GetPrimaryDisplay();
    int                      count   = 0;
    SDL_DisplayID*           ids     = SDL_GetDisplays(&count);
    for (int i = 0; ids && i < count; ++i)
    {
        SDL_Rect r{};
        if (!SDL_GetDisplayUsableBounds(ids[i], &r))
            continue;
        const DisplayArea d{{r.x, r.y, r.w, r.h}, scale};
        out.insert(ids[i] == primary ? out.begin() : out.end(), d);
    }
    SDL_free(ids);
    return out;
}

Sdl3Adapter::~Sdl3Adapter()
{
    shutdown();
}

bool Sdl3Adapter::init(uint32_t               width,
                       uint32_t               height,
                       const std::string&     title,
                       const WindowPlacement* was,
                       int                    others)
{
    if (!SDL_Init(SDL_INIT_VIDEO))
        return false;
    sdl_owned_ = true;
    if (was)
    {
        placement_ = place_window_again(*was, sdl3_displays(was->scale), others);
        width      = static_cast<uint32_t>(std::max(1, placement_->rect.w));
        height     = static_cast<uint32_t>(std::max(1, placement_->rect.h));
    }

    window_ = SDL_CreateWindow(title.c_str(),
                               static_cast<int>(width),
                               static_cast<int>(height),
                               SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!window_)
        return false;
    if (placement_)
    {
        if (placement_->positioned)
            SDL_SetWindowPosition(window_, placement_->rect.x, placement_->rect.y);
        if (placement_->maximized)
            SDL_MaximizeWindow(window_);
        return true;
    }
    int w = static_cast<int>(width);
    int h = static_cast<int>(height);
    scale_new_window_to_display(static_cast<SDL_Window*>(window_), w, h);
    return true;
}

void Sdl3Adapter::shutdown()
{
    destroy_window();
    if (sdl_owned_)
    {
        SDL_Quit();
        sdl_owned_ = false;
    }
}

void Sdl3Adapter::destroy_window()
{
    if (window_)
    {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
}

void Sdl3Adapter::terminate()
{
    SDL_Quit();
}

void Sdl3Adapter::poll_events()
{
    SDL_Event ev;
    while (SDL_PollEvent(&ev))
    {
        if (ev.type == SDL_EVENT_QUIT)
            should_close_ = true;
        else if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && window_
                 && ev.window.windowID == SDL_GetWindowID(window_))
            should_close_ = true;
    }
}

void Sdl3Adapter::wait_events_timeout(double timeout_seconds)
{
    if (timeout_seconds > 0.0)
        SDL_WaitEventTimeout(nullptr, sdl3_wait_timeout_ms(timeout_seconds));
    poll_events();
}

void* Sdl3Adapter::native_window() const
{
    return window_;
}

void Sdl3Adapter::framebuffer_size(uint32_t& width, uint32_t& height) const
{
    int w = 0, h = 0;
    if (window_)
        SDL_GetWindowSizeInPixels(window_, &w, &h);
    width  = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
}

void Sdl3Adapter::window_pos(int& x, int& y) const
{
    if (window_)
        SDL_GetWindowPosition(window_, &x, &y);
    else
        x = y = 0;
}

void Sdl3Adapter::window_size(int& width, int& height) const
{
    if (window_)
        SDL_GetWindowSize(window_, &width, &height);
    else
        width = height = 0;
}

void Sdl3Adapter::show_window()
{
    if (window_)
        SDL_ShowWindow(window_);
}

}   // namespace spectra

#endif   // SPECTRA_USE_SDL3
