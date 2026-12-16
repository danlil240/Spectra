#include "clipboard_image.hpp"

#include "x11_clipboard.hpp"

#include <spectra/logger.hpp>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#endif

#ifndef _WIN32
    #include <csignal>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

namespace spectra::platform
{

namespace
{

#ifndef _WIN32
// Ignore SIGPIPE while writing to a clipboard helper pipe.  When xclip/wl-copy is
// missing the shell child exits immediately, the pipe breaks, and fwrite() would
// otherwise terminate the process (fuzz repro: file.copy_to_clipboard SIGSEGV).
struct SigpipeGuard
{
    void (*prev_)(int) = ::signal(SIGPIPE, SIG_IGN);
    ~SigpipeGuard() { ::signal(SIGPIPE, prev_); }
};
#endif

[[maybe_unused]] bool fail(std::string* error, const std::string& why)
{
    SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: " + why);
    if (error)
        *error = why;
    return false;
}

#if defined(__linux__) || defined(__unix__)
struct HelperArgs
{
    const char* name;
    const char* argv[7];
};
const HelperArgs kWlCopy = {"wl-copy", {"wl-copy", "--type", "image/png", nullptr}};
const HelperArgs kXclip  = {"xclip",
                            {"xclip", "-selection", "clipboard", "-t", "image/png", nullptr}};

enum class HelperResult
{
    Ok,
    NotInstalled,
    Failed,
};

// Pipe the PNG into a clipboard helper (wl-copy / xclip) and wait for it.
HelperResult run_clipboard_helper(const HelperArgs& helper, const uint8_t* bytes, size_t size)
{
    SigpipeGuard sigpipe_guard;

    int pipefd[2];
    if (::pipe(pipefd) != 0)
    {
        SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: pipe() failed");
        return HelperResult::Failed;
    }

    const pid_t pid = ::fork();
    if (pid < 0)
    {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: fork() failed");
        return HelperResult::Failed;
    }

    if (pid == 0)
    {
        ::close(pipefd[1]);
        if (::dup2(pipefd[0], STDIN_FILENO) < 0)
            ::_exit(127);
        ::close(pipefd[0]);

        // Clipboard helpers must not inherit app sockets (e.g. MCP on 8765).
        // FD_CLOEXEC does not apply across fork(), only exec().
        for (int fd = 3; fd < 256; ++fd)
            ::close(fd);

        ::execvp(helper.argv[0], const_cast<char* const*>(helper.argv));
        ::_exit(127);
    }

    ::close(pipefd[0]);

    size_t      total_written = 0;
    const char* cursor        = reinterpret_cast<const char*>(bytes);
    while (total_written < size)
    {
        const ssize_t n = ::write(pipefd[1], cursor + total_written, size - total_written);
        if (n > 0)
        {
            total_written += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    ::close(pipefd[1]);

    int         status   = 0;
    const pid_t wait_pid = ::waitpid(pid, &status, 0);
    // 127: the helper could not be started (not installed).
    if (wait_pid == pid && WIFEXITED(status) && WEXITSTATUS(status) == 127)
        return HelperResult::NotInstalled;
    const bool child_ok = wait_pid == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    return total_written == size && child_ok ? HelperResult::Ok : HelperResult::Failed;
}

// The GLFW platform of the app's windows, or 0 when GLFW is not running
// (headless use, the C++ API without a window).
int glfw_platform()
{
    #if defined(SPECTRA_USE_GLFW) \
        && (GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4))
    // Without an error callback, GLFW only records the not-initialized error.
    return glfwGetPlatform();
    #else
    return 0;
    #endif
}
#endif

}   // namespace

ClipboardRoute clipboard_route(bool has_wayland, bool has_x11, int glfw_platform_id)
{
#if defined(SPECTRA_USE_GLFW) \
    && (GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4))
    if (glfw_platform_id == GLFW_PLATFORM_X11)
        return ClipboardRoute::X11First;   // X11 or XWayland window
    if (glfw_platform_id == GLFW_PLATFORM_WAYLAND)
        return ClipboardRoute::WaylandFirst;
#elif defined(SPECTRA_USE_GLFW)
    // GLFW before 3.4 only has X11, so the app's windows are X11 (XWayland on
    // a Wayland desktop) and its own selection owner comes first there too.
    (void)glfw_platform_id;
    if (has_x11)
        return ClipboardRoute::X11First;
#else
    (void)glfw_platform_id;
#endif
    // No window: a Wayland session goes through wl-copy, X11 through the
    // app's own selection owner.
    return has_wayland || !has_x11 ? ClipboardRoute::WaylandFirst : ClipboardRoute::X11First;
}

bool copy_image_to_clipboard(const uint8_t* png_bytes, size_t size, std::string* error)
{
#if defined(__linux__) || defined(__unix__)
    if (png_bytes == nullptr || size == 0)
        return fail(error, "there is no image to copy");

    const char* wayland     = std::getenv("WAYLAND_DISPLAY");
    const char* x11         = std::getenv("DISPLAY");
    const bool  has_wayland = wayland && wayland[0] != '\0';
    const bool  has_x11     = x11 && x11[0] != '\0';

    if (!has_wayland && !has_x11)
        return fail(error, "there is no display (neither WAYLAND_DISPLAY nor DISPLAY is set)");

    // Route by the platform the app's windows use, not by the session: on a
    // Wayland desktop Spectra runs under XWayland by default, and XWayland
    // hands an X11 client's selection on to Wayland apps.
    const ClipboardRoute route = clipboard_route(has_wayland, has_x11, glfw_platform());

    if (route == ClipboardRoute::WaylandFirst)
    {
        switch (run_clipboard_helper(kWlCopy, png_bytes, size))
        {
            case HelperResult::Ok:
                return true;
            case HelperResult::NotInstalled:
                return fail(error,
                            "copying images on Wayland needs wl-copy: install the wl-clipboard "
                            "package");
            case HelperResult::Failed:
                break;
        }
        return fail(error, "wl-copy did not take the image");
    }

    // X11 (XWayland included): the app owns the selection itself and serves
    // image/png, so no xclip/xsel is needed.
    if (has_x11
        && x11_serve_clipboard_png(std::string(reinterpret_cast<const char*>(png_bytes), size)))
        return true;
    // Where libX11 cannot be loaded: wl-copy on a Wayland session, else xclip.
    const HelperArgs& helper = has_wayland ? kWlCopy : kXclip;
    switch (run_clipboard_helper(helper, png_bytes, size))
    {
        case HelperResult::Ok:
            return true;
        case HelperResult::NotInstalled:
            return fail(error,
                        has_wayland ? "copying images needs libX11 or wl-copy: install the "
                                      "wl-clipboard package"
                                    : "copying images needs libX11 or xclip: install xclip");
        case HelperResult::Failed:
            break;
    }
    return fail(error, std::string(helper.name) + " did not take the image");
#elif defined(__APPLE__)
    // macOS: pbcopy only handles text, so stage the PNG in a private temp file
    // and let AppleScript place it on the pasteboard as PNG data.
    if (png_bytes == nullptr || size == 0)
        return fail(error, "there is no image to copy");

    std::error_code ec;
    auto            tmp_dir = std::filesystem::temp_directory_path(ec);
    if (ec)
    {
        SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: no temp directory");
        return false;
    }
    std::string tmpl = (tmp_dir / "spectra-clip-XXXXXX").string();
    int         fd   = ::mkstemp(tmpl.data());
    if (fd < 0)
    {
        SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: mkstemp() failed");
        return false;
    }
    size_t      total_written = 0;
    const char* cursor        = reinterpret_cast<const char*>(png_bytes);
    while (total_written < size)
    {
        const ssize_t n = ::write(fd, cursor + total_written, size - total_written);
        if (n > 0)
            total_written += static_cast<size_t>(n);
        else if (!(n < 0 && errno == EINTR))
            break;
    }
    ::close(fd);
    if (total_written != size)
    {
        ::unlink(tmpl.c_str());
        SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: failed to write temp file");
        return false;
    }

    const std::string script = "set the clipboard to (read (POSIX file \"" + tmpl
                               + "\") as \xC2\xAB"
                                 "class PNGf\xC2\xBB)";

    const pid_t pid = ::fork();
    if (pid == 0)
    {
        for (int cfd = 3; cfd < 256; ++cfd)
            ::close(cfd);
        ::execlp("osascript", "osascript", "-e", script.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    bool ok = false;
    if (pid > 0)
    {
        int status = 0;
        ok = ::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    ::unlink(tmpl.c_str());
    if (!ok)
        return fail(error, "osascript did not take the image");
    return ok;
#else
    (void)png_bytes;
    (void)size;
    if (error)
        *error = "copying images is not supported on this platform";
    SPECTRA_LOG_WARN("clipboard", "copy_image_to_clipboard: not supported on this platform");
    return false;
#endif
}

}   // namespace spectra::platform
