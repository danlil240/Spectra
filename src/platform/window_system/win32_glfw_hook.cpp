#ifdef _WIN32

    #include "win32_glfw_hook.hpp"

    #include "ui/window/window_manager.hpp"

    #ifndef GLFW_EXPOSE_NATIVE_WIN32
        #define GLFW_EXPOSE_NATIVE_WIN32
    #endif
    #include <GLFW/glfw3.h>
    #include <GLFW/glfw3native.h>

    #include <commctrl.h>
    #include <dwmapi.h>
    #include <unordered_map>

namespace spectra
{

namespace
{

constexpr UINT_PTR kSubclassId = 1;

// Windows runs its own message loop while the user holds the title bar or an
// edge, and sends size and move messages only while the mouse moves.  A timer
// draws in between: live plots go on, and the last size of a drag is drawn.
constexpr UINT_PTR kSizeMoveTimerId = 0x53504354;   // unlike GLFW's or a plugin's
constexpr UINT     kSizeMoveTimerMs = 16;

std::unordered_map<HWND, bool> g_size_move;

LRESULT CALLBACK
win32_subclass_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR ref_data)
{
    auto* mgr = reinterpret_cast<WindowManager*>(ref_data);

    switch (msg)
    {
        case WM_ENTERSIZEMOVE:
            g_size_move[hwnd] = true;
            SetTimer(hwnd, kSizeMoveTimerId, kSizeMoveTimerMs, nullptr);
            break;
        case WM_EXITSIZEMOVE:
            g_size_move[hwnd] = false;
            KillTimer(hwnd, kSizeMoveTimerId);
            break;
        case WM_TIMER:
            if (wparam != kSizeMoveTimerId)
                break;
            if (mgr && g_size_move[hwnd])
                mgr->request_interactive_frame();
            return 0;
        case WM_SIZE:
        case WM_SIZING:
        case WM_MOVE:
        case WM_PAINT:
            if (mgr && g_size_move[hwnd])
                mgr->request_interactive_frame();
            break;
        default:
            break;
    }

    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

}   // namespace

void install_win32_interactive_hook(GLFWwindow* window, WindowManager* mgr)
{
    if (!window || !mgr)
        return;

    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd)
        return;

    SetWindowSubclass(hwnd, win32_subclass_proc, kSubclassId, reinterpret_cast<DWORD_PTR>(mgr));
}

void remove_win32_interactive_hook(GLFWwindow* window)
{
    if (!window)
        return;

    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd)
        return;

    g_size_move.erase(hwnd);
    KillTimer(hwnd, kSizeMoveTimerId);
    RemoveWindowSubclass(hwnd, win32_subclass_proc, kSubclassId);
}

bool win32_window_in_size_move(GLFWwindow* window)
{
    if (!window)
        return false;

    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd)
        return false;

    auto it = g_size_move.find(hwnd);
    return it != g_size_move.end() && it->second;
}

void win32_set_dark_title_bar(GLFWwindow* window, bool dark)
{
    if (!window)
        return;

    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd)
        return;

    // DWMWA_USE_IMMERSIVE_DARK_MODE is 20 from Windows 10 20H1; builds
    // 1809-1909 used the undocumented 19.  Older SDKs lack the constant.
    const BOOL value = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &value, sizeof(value))))
        DwmSetWindowAttribute(hwnd, 19, &value, sizeof(value));
}

}   // namespace spectra

#endif   // _WIN32
