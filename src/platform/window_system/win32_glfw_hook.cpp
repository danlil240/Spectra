#ifdef _WIN32

    #include "win32_glfw_hook.hpp"

    #include "core/fine_clock.hpp"
    #include "ui/window/window_manager.hpp"

    #ifndef GLFW_EXPOSE_NATIVE_WIN32
        #define GLFW_EXPOSE_NATIVE_WIN32
    #endif
    #include <GLFW/glfw3.h>
    #include <GLFW/glfw3native.h>

    #include <atomic>
    #include <commctrl.h>
    #include <dwmapi.h>
    #include <memory>
    #include <thread>
    #include <unordered_map>
    #include <windowsx.h>

namespace spectra
{

namespace
{

constexpr UINT_PTR kSubclassId = 1;

// Windows runs its own message loop while the user holds the title bar, one of its
// buttons or an edge, and sends size and move messages only while the mouse moves.
// This clock draws in between: live plots go on, and the last size of a drag is drawn.
// Not SetTimer(): that has steps of 15.6 ms, fewer than a display of 120 Hz has.
// Not PostMessage(): while a button of the title bar is held, Windows takes only
// messages that are sent.
class SizeMoveClock
{
   public:
    static UINT message()
    {
        static const UINT id = RegisterWindowMessageW(L"SpectraSizeMoveFrame");
        return id;
    }

    explicit SizeMoveClock(HWND hwnd)
        : thread_([this, hwnd](const std::stop_token& stop) { run(hwnd, stop); })
    {
    }

    // The frame is drawn.  Only then comes the next message: Windows takes them
    // before the mouse's, which would have to wait.
    void drawn() { waiting_ = false; }

   private:
    void run(HWND hwnd, const std::stop_token& stop)
    {
        const FineClock fine(2);
        while (!stop.stop_requested())
        {
            Sleep(2);
            if (!waiting_.exchange(true) && !SendNotifyMessageW(hwnd, message(), 0, 0))
                waiting_ = false;
        }
    }

    std::atomic<bool> waiting_{false};
    std::jthread      thread_;   // last: it uses the rest
};

// The windows that are held.
std::unordered_map<HWND, std::unique_ptr<SizeMoveClock>> g_size_move;

void hold(HWND hwnd)
{
    if (auto& clock = g_size_move[hwnd]; !clock)
        clock = std::make_unique<SizeMoveClock>(hwnd);
}

LRESULT CALLBACK
win32_subclass_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR ref_data)
{
    auto* mgr = reinterpret_cast<WindowManager*>(ref_data);

    if (msg == SizeMoveClock::message())
    {
        if (mgr && g_size_move.contains(hwnd))
            mgr->request_interactive_frame();
        // Drawing may have closed the window.
        if (const auto held = g_size_move.find(hwnd); held != g_size_move.end())
            held->second->drawn();
        return 0;
    }

    switch (msg)
    {
        case WM_NCLBUTTONDOWN:
        {
            // After a press on the title bar Windows waits up to 500 ms for the mouse to
            // move.  A move to where it is ends that at once: each frame we send would
            // start the wait again, and a release that is missed would never end it.
            if (wparam == HTCAPTION)
            {
                POINT at{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                ScreenToClient(hwnd, &at);
                PostMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(at.x, at.y));
            }
            // Returns when the button is released.
            hold(hwnd);
            const LRESULT result = DefSubclassProc(hwnd, msg, wparam, lparam);
            g_size_move.erase(hwnd);
            return result;
        }
        case WM_ENTERSIZEMOVE:   // also from the keyboard, with Move in the window's menu
            hold(hwnd);
            break;
        case WM_EXITSIZEMOVE:
            g_size_move.erase(hwnd);
            break;
        case WM_SIZE:
        case WM_SIZING:
        case WM_MOVE:
        case WM_PAINT:
            if (mgr && g_size_move.contains(hwnd))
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
    RemoveWindowSubclass(hwnd, win32_subclass_proc, kSubclassId);
}

bool win32_window_in_size_move(GLFWwindow* window)
{
    if (!window)
        return false;

    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd)
        return false;

    return g_size_move.contains(hwnd);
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
