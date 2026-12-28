#pragma once

// OS side of panel windows.  `window` and `main` are what Dear ImGui's
// backend keeps in ImGuiViewport::PlatformHandle: GLFWwindow* or SDL_WindowID.
namespace spectra::ui::native
{
void screen_position(void* window, int& x, int& y);
// Before the first show: belongs to `owner` (see set_owner), with the shadow and
// the corners of a window of the OS.
void prepare_panel_window(void* window, void* owner);
// `window` stays above `owner` and is minimised with it.
void set_owner(void* window, void* owner);
// Keeps a shown window off the screen until its first frame is there.
void hide_until_drawn(void* window);
void reveal(void* window, float alpha);
// Off the screen until the backend shows it again.
void hide(void* window);
// The ImGuiViewport that the backend's window procedure reads (Windows).
void set_viewport(void* window, void* viewport);
// The next frame places the monitors around the main window again.
void main_window_moved();
}   // namespace spectra::ui::native
