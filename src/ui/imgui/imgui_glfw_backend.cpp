// Dear ImGui's GLFW backend with positions relative to the Spectra window.
//
// With multi-viewports ImGui works in screen coordinates.  Spectra's overlays,
// layout and hit tests are in window coordinates, so the calls through which
// the backend reads and sets positions answer relative to the main window:
// it stays at (0, 0), and a panel beside it has a position beside it.

#include <GLFW/glfw3.h>

static void spectra_get_window_pos(GLFWwindow* window, int* x, int* y);
static void spectra_set_window_pos(GLFWwindow* window, int x, int y);
static void spectra_get_monitor_pos(GLFWmonitor* monitor, int* x, int* y);
static void spectra_set_cursor(GLFWwindow* window, GLFWcursor* cursor);
#ifndef __EMSCRIPTEN__
static void spectra_get_monitor_workarea(GLFWmonitor* monitor, int* x, int* y, int* w, int* h);
static GLFWwindow* spectra_create_window(int          w,
                                         int          h,
                                         const char*  title,
                                         GLFWmonitor* monitor,
                                         GLFWwindow*  share);
#endif

#define glfwGetWindowPos  spectra_get_window_pos
#define glfwSetWindowPos  spectra_set_window_pos
#define glfwGetMonitorPos spectra_get_monitor_pos
#define glfwSetCursor     spectra_set_cursor
#ifndef __EMSCRIPTEN__
    #define glfwGetMonitorWorkarea spectra_get_monitor_workarea
    #define glfwCreateWindow       spectra_create_window
#endif
#include <imgui_impl_glfw.cpp>
#undef glfwGetWindowPos
#undef glfwSetWindowPos
#undef glfwGetMonitorPos
#undef glfwSetCursor
#ifndef __EMSCRIPTEN__
    #undef glfwGetMonitorWorkarea
    #undef glfwCreateWindow
#endif

#include "ui/imgui/platform_windows_native.hpp"

// The backend reads the monitors in every frame.
void spectra::ui::native::main_window_moved() {}

static void spectra_main_window_pos(GLFWwindow* of, int* x, int* y)
{
    *x = *y = 0;
    // Callbacks name their window; its context need not be the current one.
    ImGui_ImplGlfw_Data* bd = of && ImGui_ImplGlfw_ContextMap_Get(of)
                                  ? ImGui_ImplGlfw_GetBackendData(of)
                                  : ImGui_ImplGlfw_GetBackendData();
    if (bd && bd->Window)
        glfwGetWindowPos(bd->Window, x, y);
}

static void spectra_get_window_pos(GLFWwindow* window, int* x, int* y)
{
    int ox = 0;
    int oy = 0;
    spectra_main_window_pos(window, &ox, &oy);
    glfwGetWindowPos(window, x, y);
    *x -= ox;
    *y -= oy;
}

static void spectra_set_window_pos(GLFWwindow* window, int x, int y)
{
    int ox = 0;
    int oy = 0;
    spectra_main_window_pos(window, &ox, &oy);
    glfwSetWindowPos(window, x + ox, y + oy);
}

static void spectra_get_monitor_pos(GLFWmonitor* monitor, int* x, int* y)
{
    int ox = 0;
    int oy = 0;
    spectra_main_window_pos(nullptr, &ox, &oy);
    glfwGetMonitorPos(monitor, x, y);
    *x -= ox;
    *y -= oy;
}

// The backend remembers one cursor for all windows, and sets a new one only on
// the first of them: a panel never got the arrows of its edges.
static void spectra_set_cursor(GLFWwindow* window, GLFWcursor* cursor)
{
    glfwSetCursor(window, cursor);
    for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
        if (viewport->PlatformHandle && viewport->PlatformHandle != window)
            glfwSetCursor(static_cast<GLFWwindow*>(viewport->PlatformHandle), cursor);
}

#ifndef __EMSCRIPTEN__
static void spectra_get_monitor_workarea(GLFWmonitor* monitor, int* x, int* y, int* w, int* h)
{
    int ox = 0;
    int oy = 0;
    spectra_main_window_pos(nullptr, &ox, &oy);
    glfwGetMonitorWorkarea(monitor, x, y, w, h);
    *x -= ox;
    *y -= oy;
}

// Window hints are global: ImGui's must not reach the next Spectra window, and
// Spectra's (scaled to the monitor) not a panel, whose size is in pixels.
static GLFWwindow* spectra_create_window(int          w,
                                         int          h,
                                         const char*  title,
                                         GLFWmonitor* monitor,
                                         GLFWwindow*  share)
{
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(w, h, title, monitor, share);
    if (const ImGui_ImplGlfw_Data* bd = ImGui_ImplGlfw_GetBackendData(); window && bd)
        glfwSetCursor(window, bd->LastMouseCursor);
    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_TRUE);
    glfwWindowHint(GLFW_DECORATED, GLFW_TRUE);
    glfwWindowHint(GLFW_FLOATING, GLFW_FALSE);
    return window;
}
#endif
