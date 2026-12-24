// Dear ImGui's SDL3 backend with positions relative to the Spectra window; see
// imgui_glfw_backend.cpp.

#include <SDL3/SDL.h>

static bool spectra_get_window_pos(SDL_Window* window, int* x, int* y);
static bool spectra_set_window_pos(SDL_Window* window, int x, int y);
static bool spectra_get_display_bounds(SDL_DisplayID display, SDL_Rect* rect);
static bool spectra_get_display_usable_bounds(SDL_DisplayID display, SDL_Rect* rect);
static SDL_MouseButtonFlags spectra_get_global_mouse(float* x, float* y);
static bool                 spectra_warp_mouse(float x, float y);

#define SDL_GetWindowPosition      spectra_get_window_pos
#define SDL_SetWindowPosition      spectra_set_window_pos
#define SDL_GetDisplayBounds       spectra_get_display_bounds
#define SDL_GetDisplayUsableBounds spectra_get_display_usable_bounds
#define SDL_GetGlobalMouseState    spectra_get_global_mouse
#define SDL_WarpMouseGlobal        spectra_warp_mouse
#include <imgui_impl_sdl3.cpp>
#undef SDL_GetWindowPosition
#undef SDL_SetWindowPosition
#undef SDL_GetDisplayBounds
#undef SDL_GetDisplayUsableBounds
#undef SDL_GetGlobalMouseState
#undef SDL_WarpMouseGlobal

#include "ui/imgui/platform_windows_native.hpp"

static SDL_Point spectra_main_window_pos()
{
    SDL_Point            at{0, 0};
    ImGui_ImplSDL3_Data* bd = ImGui_ImplSDL3_GetBackendData();
    if (bd && bd->Window)
        SDL_GetWindowPosition(bd->Window, &at.x, &at.y);
    return at;
}

static bool spectra_get_window_pos(SDL_Window* window, int* x, int* y)
{
    const SDL_Point main = spectra_main_window_pos();
    const bool      ok   = SDL_GetWindowPosition(window, x, y);
    *x -= main.x;
    *y -= main.y;
    return ok;
}

static bool spectra_set_window_pos(SDL_Window* window, int x, int y)
{
    const SDL_Point main = spectra_main_window_pos();
    return SDL_SetWindowPosition(window, x + main.x, y + main.y);
}

static bool spectra_get_display_bounds(SDL_DisplayID display, SDL_Rect* rect)
{
    const SDL_Point main = spectra_main_window_pos();
    const bool      ok   = SDL_GetDisplayBounds(display, rect);
    rect->x -= main.x;
    rect->y -= main.y;
    return ok;
}

static bool spectra_get_display_usable_bounds(SDL_DisplayID display, SDL_Rect* rect)
{
    const SDL_Point main = spectra_main_window_pos();
    const bool      ok   = SDL_GetDisplayUsableBounds(display, rect);
    rect->x -= main.x;
    rect->y -= main.y;
    return ok;
}

static SDL_MouseButtonFlags spectra_get_global_mouse(float* x, float* y)
{
    const SDL_Point            main    = spectra_main_window_pos();
    const SDL_MouseButtonFlags buttons = SDL_GetGlobalMouseState(x, y);
    *x -= static_cast<float>(main.x);
    *y -= static_cast<float>(main.y);
    return buttons;
}

static bool spectra_warp_mouse(float x, float y)
{
    const SDL_Point main = spectra_main_window_pos();
    return SDL_WarpMouseGlobal(x + static_cast<float>(main.x), y + static_cast<float>(main.y));
}

// The backend reads the displays only when one changes; their positions here
// change with the main window too.
void spectra::ui::native::main_window_moved()
{
    if (ImGui_ImplSDL3_Data* bd = ImGui_ImplSDL3_GetBackendData())
        bd->WantUpdateMonitors = true;
}
