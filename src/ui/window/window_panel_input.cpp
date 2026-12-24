// window_panel_input.cpp - input of panels that have an OS window of their own.

#include "window_manager.hpp"

#if defined(SPECTRA_USE_IMGUI) && defined(SPECTRA_USE_GLFW)
    #include <GLFW/glfw3.h>
    #include <imgui.h>
    #include <imgui_impl_glfw.h>
#endif

#include "render/vulkan/window_context.hpp"

namespace spectra
{
#if defined(SPECTRA_USE_IMGUI) && defined(SPECTRA_USE_GLFW)
namespace
{
class ContextOf
{
   public:
    explicit ContextOf(const WindowContext& window) : before_(ImGui::GetCurrentContext())
    {
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(window.imgui_context));
    }
    ~ContextOf() { ImGui::SetCurrentContext(before_); }
    ContextOf(const ContextOf&)            = delete;
    ContextOf& operator=(const ContextOf&) = delete;

   private:
    ImGuiContext* before_;
};
}   // namespace

void WindowManager::install_panel_callbacks(GLFWwindow* window)
{
    // Runs `forward` with the ImGui context of the panel's Spectra window, and
    // draws that window: the panel is part of its frame.
    static constexpr auto route = [](GLFWwindow* panel, const char* reason, auto&& forward)
    {
        auto*          mgr   = static_cast<WindowManager*>(glfwGetWindowUserPointer(panel));
        WindowContext* owner = mgr ? mgr->owner_of(panel) : nullptr;
        if (!owner || !owner->imgui_context)
            return;
        const ContextOf context(*owner);
        forward();
        mgr->request_redraw(reason, *owner);
    };

    glfwSetWindowUserPointer(window, this);
    glfwSetKeyCallback(window, glfw_key_callback);
    glfwSetCharCallback(window, glfw_char_callback);
    glfwSetCursorPosCallback(
        window,
        [](GLFWwindow* w, double x, double y)
        { route(w, "panel_mouse_move", [&]() { ImGui_ImplGlfw_CursorPosCallback(w, x, y); }); });
    glfwSetMouseButtonCallback(
        window,
        [](GLFWwindow* w, int button, int action, int mods)
        {
            route(w,
                  "panel_mouse_button",
                  [&]() { ImGui_ImplGlfw_MouseButtonCallback(w, button, action, mods); });
        });
    glfwSetScrollCallback(
        window,
        [](GLFWwindow* w, double x, double y)
        { route(w, "panel_scroll", [&]() { ImGui_ImplGlfw_ScrollCallback(w, x, y); }); });
    glfwSetCursorEnterCallback(window,
                               [](GLFWwindow* w, int entered) {
                                   route(w,
                                         "panel_cursor_enter",
                                         [&]() { ImGui_ImplGlfw_CursorEnterCallback(w, entered); });
                               });
    glfwSetWindowFocusCallback(
        window,
        [](GLFWwindow* w, int focused)
        { route(w, "panel_focus", [&]() { ImGui_ImplGlfw_WindowFocusCallback(w, focused); }); });
    // The panel closes like with its own close button.
    glfwSetWindowCloseCallback(window,
                               [](GLFWwindow* w)
                               {
                                   route(w,
                                         "panel_close",
                                         [&]()
                                         {
                                             if (auto* v = ImGui::FindViewportByPlatformHandle(w))
                                                 v->PlatformRequestClose = true;
                                         });
                               });
    // Moved or resized by the OS (a tiling shortcut); ImGui ignores the echo of
    // its own calls with the callbacks it installed.
    static GLFWwindowposfun  imgui_moved   = nullptr;
    static GLFWwindowsizefun imgui_resized = nullptr;
    imgui_moved =
        glfwSetWindowPosCallback(window,
                                 [](GLFWwindow* w, int x, int y)
                                 { route(w, "panel_moved", [&]() { imgui_moved(w, x, y); }); });
    imgui_resized = glfwSetWindowSizeCallback(
        window,
        [](GLFWwindow* w, int x, int y)
        { route(w, "panel_resized", [&]() { imgui_resized(w, x, y); }); });
}
#endif

void WindowManager::adopt_panel_window(void* window, uint32_t window_id)
{
    panel_windows_[window] = window_id;
#if defined(SPECTRA_USE_IMGUI) && defined(SPECTRA_USE_GLFW)
    install_panel_callbacks(static_cast<GLFWwindow*>(window));
#endif
}
}   // namespace spectra
