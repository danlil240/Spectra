// Large text on the X11 clipboard: other apps must be able to paste it.
//
// The reader below behaves like Tk (clipboard_get): it reads at most 400 KB
// from one property and needs INCR for anything larger.  GLFW writes the whole
// text into one property, so a large Copy Data could not be pasted there.
// Copy as Image is served the same way, as image/png, so it works without
// xclip or xsel.
// Needs an X display (xvfb-run); skips without one.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "platform/clipboard_image.hpp"
#include "platform/text_clipboard.hpp"
#include "platform/x11_clipboard.hpp"

#if defined(SPECTRA_TEST_HAS_X11) && defined(SPECTRA_USE_GLFW)
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
    #include <X11/Xatom.h>
    #include <X11/Xlib.h>
    #define SPECTRA_X11_CLIPBOARD_TEST 1
#endif

#ifdef SPECTRA_X11_CLIPBOARD_TEST

namespace
{

using Clock = std::chrono::steady_clock;

// Tk's limit for one property read (MAX_PROP_WORDS in tkUnixSelect.c).
constexpr long TK_MAX_PROP_WORDS = 100000;

bool wait_event(Display* dpy, int type, XEvent& ev, Clock::time_point deadline)
{
    while (Clock::now() < deadline)
    {
        while (XPending(dpy) > 0)
        {
            XNextEvent(dpy, &ev);
            if (ev.type == type)
                return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// Read one property like Tk: fails when it holds more than TK_MAX_PROP_WORDS.
bool read_property(Display* dpy, Window win, Atom prop, Atom& type, std::string& out)
{
    int            format = 0;
    unsigned long  nitems = 0, after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(dpy,
                           win,
                           prop,
                           0,
                           TK_MAX_PROP_WORDS,
                           True,
                           AnyPropertyType,
                           &type,
                           &format,
                           &nitems,
                           &after,
                           &data)
        != Success)
        return false;
    const bool fits = after == 0;
    if (data && fits)
        out.assign(reinterpret_cast<const char*>(data),
                   nitems * (format == 32 ? sizeof(long) : static_cast<unsigned long>(format / 8)));
    if (data)
        XFree(data);
    return fits;
}

// Paste the CLIPBOARD as `target` (UTF8_STRING, image/png, TARGETS) the way
// another X11 app does.
std::optional<std::string> paste_like_tk(const char* target_name = "UTF8_STRING")
{
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return std::nullopt;
    const Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);
    const Atom clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    const Atom target    = XInternAtom(dpy, target_name, False);
    const Atom incr      = XInternAtom(dpy, "INCR", False);
    const Atom prop      = XInternAtom(dpy, "SPECTRA_TEST_PASTE", False);
    XConvertSelection(dpy, clipboard, target, prop, win, CurrentTime);
    XFlush(dpy);

    std::optional<std::string> result;
    const auto                 deadline = Clock::now() + std::chrono::seconds(10);
    XEvent                     ev;
    if (wait_event(dpy, SelectionNotify, ev, deadline) && ev.xselection.property != None)
    {
        Atom        type = None;
        std::string first;
        if (read_property(dpy, win, prop, type, first))
        {
            if (type != incr)
            {
                result = first;
            }
            else
            {
                std::string all;
                for (;;)
                {
                    bool got = false;
                    while (Clock::now() < deadline && !got)
                    {
                        if (!wait_event(dpy, PropertyNotify, ev, deadline))
                            break;
                        got = ev.xproperty.atom == prop && ev.xproperty.state == PropertyNewValue;
                    }
                    std::string piece;
                    if (!got || !read_property(dpy, win, prop, type, piece))
                        break;
                    if (piece.empty())
                    {
                        result = all;
                        break;
                    }
                    all += piece;
                }
            }
        }
    }
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return result;
}

// Start an INCR paste, take the size announcement, then close the window
// (an app quitting mid-paste): the next piece the server writes fails with
// BadWindow.
void abandon_incr_paste()
{
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return;
    const Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);
    const Atom clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    const Atom utf8      = XInternAtom(dpy, "UTF8_STRING", False);
    const Atom prop      = XInternAtom(dpy, "SPECTRA_TEST_PASTE", False);
    XConvertSelection(dpy, clipboard, utf8, prop, win, CurrentTime);
    XFlush(dpy);
    XEvent ev;
    if (wait_event(dpy, SelectionNotify, ev, Clock::now() + std::chrono::seconds(5)))
    {
        Atom        type = None;
        std::string header;
        read_property(dpy, win, prop, type, header);   // deletes it: "send the next piece"
    }
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
}

std::string big_table(size_t bytes)
{
    std::string s;
    s.reserve(bytes + 64);
    for (int row = 0; s.size() < bytes; ++row)
        s += std::to_string(row) + "\t" + std::to_string(row * 0.25) + "\t-1.5e-3\n";
    return s;
}

// The target names a TARGETS reply lists.
std::vector<std::string> target_names(const std::string& reply)
{
    std::vector<std::string> names;
    Display*                 dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return names;
    // 32-bit property items arrive as longs.
    const size_t n = reply.size() / sizeof(long);
    for (size_t i = 0; i < n; ++i)
    {
        long atom = 0;
        std::memcpy(&atom, reply.data() + i * sizeof(long), sizeof(long));
        if (char* name = XGetAtomName(dpy, static_cast<Atom>(atom)))
        {
            names.emplace_back(name);
            XFree(name);
        }
    }
    XCloseDisplay(dpy);
    return names;
}

bool has_name(const std::vector<std::string>& names, const std::string& name)
{
    for (const auto& n : names)
        if (n == name)
            return true;
    return false;
}

// Bytes that start like a PNG, larger than one INCR piece.
std::string fake_png(size_t bytes)
{
    std::string png("\x89PNG\r\n\x1a\n", 8);
    png.reserve(bytes);
    for (size_t i = 0; png.size() < bytes; ++i)
        png.push_back(static_cast<char>((i * 131u + 7u) & 0xFF));   // includes NUL bytes
    return png;
}

// Set an environment variable for one test, put back afterwards.
class ScopedEnv
{
   public:
    ScopedEnv(const char* name, const char* value) : name_(name)
    {
        if (const char* old = std::getenv(name))
            old_ = old;
        if (value)
            ::setenv(name, value, 1);
        else
            ::unsetenv(name);
    }
    ~ScopedEnv()
    {
        if (old_)
            ::setenv(name_, old_->c_str(), 1);
        else
            ::unsetenv(name_);
    }
    ScopedEnv(const ScopedEnv&)            = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

   private:
    const char*                name_;
    std::optional<std::string> old_;
};

// A PATH with no xclip, xsel or wl-copy in it, like a fresh desktop install.
std::string empty_path_dir()
{
    const auto dir = std::filesystem::temp_directory_path() / "spectra-test-empty-path";
    std::filesystem::create_directories(dir);
    return dir.string();
}

bool have_display()
{
    const char* d = std::getenv("DISPLAY");
    if (!d || !*d)
        return false;
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return false;
    XCloseDisplay(dpy);
    return true;
}

class X11Clipboard : public ::testing::Test
{
   protected:
    static void SetUpTestSuite()
    {
        XInitThreads();
        // An X server resets when its last client disconnects (xvfb-run starts
        // Xvfb without -noreset), and a connection opened during the reset
        // fails.  These tests open and close connections one after another,
        // so hold one open for the whole suite.
        if (const char* d = std::getenv("DISPLAY"); d && *d)
            keep_server_up_ = XOpenDisplay(nullptr);
    }
    static void TearDownTestSuite()
    {
        if (keep_server_up_)
            XCloseDisplay(keep_server_up_);
        keep_server_up_ = nullptr;
    }
    static inline Display* keep_server_up_ = nullptr;

    void SetUp() override
    {
        if (!have_display())
            GTEST_SKIP() << "needs an X display";
    }
    void TearDown() override { spectra::platform::x11_stop_clipboard_server(); }
};

}   // namespace

TEST_F(X11Clipboard, ServerSendsLargeTextInPieces)
{
    const std::string text = big_table(1024 * 1024);
    ASSERT_TRUE(spectra::platform::x11_serve_clipboard_text(text));
    const auto pasted = paste_like_tk();
    ASSERT_TRUE(pasted.has_value());
    EXPECT_EQ(pasted->size(), text.size());
    EXPECT_TRUE(*pasted == text);
}

TEST_F(X11Clipboard, ServerSendsSmallTextInOnePiece)
{
    ASSERT_TRUE(spectra::platform::x11_serve_clipboard_text("x\ty\n1\t2\n"));
    const auto pasted = paste_like_tk();
    ASSERT_TRUE(pasted.has_value());
    EXPECT_EQ(*pasted, "x\ty\n1\t2\n");
}

TEST_F(X11Clipboard, ServerOffersAPngAsImagePng)
{
    const std::string png = fake_png(300 * 1024);
    ASSERT_TRUE(spectra::platform::x11_serve_clipboard_png(png));

    const auto targets = paste_like_tk("TARGETS");
    ASSERT_TRUE(targets.has_value());
    const auto names = target_names(*targets);
    EXPECT_TRUE(has_name(names, "image/png"));
    EXPECT_FALSE(has_name(names, "UTF8_STRING"));   // an image is not offered as text

    const auto pasted = paste_like_tk("image/png");
    ASSERT_TRUE(pasted.has_value()) << "another X11 app could not paste the image";
    EXPECT_EQ(pasted->size(), png.size());
    EXPECT_TRUE(*pasted == png);
    EXPECT_FALSE(paste_like_tk("UTF8_STRING").has_value());
}

// Copy as Image (Ctrl+Shift+C) on an X11 desktop without xclip or xsel: it
// used to fail there ("the clipboard did not accept the image").
TEST_F(X11Clipboard, CopyAsImageWorksWithoutXclip)
{
    ScopedEnv no_wayland("WAYLAND_DISPLAY", nullptr);
    ScopedEnv no_tools("PATH", empty_path_dir().c_str());

    const std::string png = fake_png(200 * 1024);
    std::string       error;
    ASSERT_TRUE(
        spectra::platform::copy_image_to_clipboard(reinterpret_cast<const uint8_t*>(png.data()),
                                                   png.size(),
                                                   &error))
        << error;
    EXPECT_TRUE(error.empty()) << error;

    const auto pasted = paste_like_tk("image/png");
    ASSERT_TRUE(pasted.has_value()) << "another X11 app could not paste the copied image";
    EXPECT_TRUE(*pasted == png);
}

    #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
// Wayland without wl-copy: the copy fails, and the reason says what to install.
TEST_F(X11Clipboard, CopyAsImageOnWaylandWithoutWlCopySaysWhatToInstall)
{
    ScopedEnv wayland("WAYLAND_DISPLAY", "spectra-test-no-compositor");
    ScopedEnv no_tools("PATH", empty_path_dir().c_str());

    const std::string png = fake_png(1024);
    std::string       error;
    EXPECT_FALSE(
        spectra::platform::copy_image_to_clipboard(reinterpret_cast<const uint8_t*>(png.data()),
                                                   png.size(),
                                                   &error));
    EXPECT_NE(error.find("wl-copy"), std::string::npos) << error;
    EXPECT_NE(error.find("wl-clipboard"), std::string::npos) << error;
    EXPECT_FALSE(spectra::platform::x11_clipboard_server_active());
}
    #else
// GLFW before 3.4 only has X11, so even with WAYLAND_DISPLAY set the app's
// windows are X11 and its own selection owner serves the image.
TEST_F(X11Clipboard, CopyAsImageOnWaylandWithOldGlfwUsesTheX11Owner)
{
    ScopedEnv wayland("WAYLAND_DISPLAY", "spectra-test-no-compositor");
    ScopedEnv no_tools("PATH", empty_path_dir().c_str());

    const std::string png = fake_png(1024);
    std::string       error;
    EXPECT_TRUE(
        spectra::platform::copy_image_to_clipboard(reinterpret_cast<const uint8_t*>(png.data()),
                                                   png.size(),
                                                   &error))
        << error;
    EXPECT_TRUE(spectra::platform::x11_clipboard_server_active());
}
    #endif   // GLFW >= 3.4

// A paste the other app gives up on must not take Spectra down.  The late
// BadWindow error used to reach Xlib's default handler once the server had
// stopped (it calls exit(), which then deadlocked joining the server thread),
// so the app quit or hung.  Run in a child process, which may die.
TEST_F(X11Clipboard, AbandonedPasteDoesNotKillOrHangTheApp)
{
    #if defined(__SANITIZE_THREAD__)
    GTEST_SKIP() << "ThreadSanitizer cannot start threads in a child forked from a "
                    "multi-threaded process, and the clipboard server is a thread";
    #elif defined(__has_feature)
        #if __has_feature(thread_sanitizer)
    GTEST_SKIP() << "ThreadSanitizer cannot start threads in a child forked from a "
                    "multi-threaded process, and the clipboard server is a thread";
        #endif
    #endif
    const std::string text = big_table(512 * 1024);
    const pid_t       pid  = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0)
    {
        for (int i = 0; i < 40; ++i)
        {
            // Taking the selection is setup, not what this test checks: retry
            // it, and say what the display looked like if it keeps failing.
            bool served = false;
            for (int attempt = 0; attempt < 5 && !served; ++attempt)
            {
                served = spectra::platform::x11_serve_clipboard_text(text);
                if (served)
                    break;
                Display* probe = XOpenDisplay(nullptr);
                Window   owner = None;
                if (probe)
                {
                    owner = XGetSelectionOwner(probe, XInternAtom(probe, "CLIPBOARD", False));
                    XCloseDisplay(probe);
                }
                std::fprintf(stderr,
                             "abandoned paste %d: the clipboard server did not start (attempt "
                             "%d; display %s, CLIPBOARD owner 0x%lx)\n",
                             i,
                             attempt + 1,
                             probe ? "opens" : "does not open",
                             static_cast<unsigned long>(owner));
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!served)
                ::_exit(3);
            abandon_incr_paste();
            spectra::platform::x11_stop_clipboard_server();
        }
        ::_exit(0);
    }
    int        status = 0;
    pid_t      done   = 0;
    const auto until  = Clock::now() + std::chrono::seconds(60);
    while ((done = ::waitpid(pid, &status, WNOHANG)) == 0 && Clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (done == 0)
    {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
        FAIL() << "the app hung after another app gave up on a paste";
    }
    ASSERT_TRUE(WIFEXITED(status)) << "killed by signal " << WTERMSIG(status);
    ASSERT_NE(WEXITSTATUS(status), 3) << "the clipboard server did not start in the child";
    EXPECT_EQ(WEXITSTATUS(status), 0) << "an X error ended the app (Xlib's default handler)";
}

    #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
// glfwGetPlatform and GLFW_PLATFORM_* are GLFW 3.4; older GLFW has X11 only.
// Which clipboard Copy as Image uses follows the app's window platform, not
// the session: on a Wayland desktop Spectra runs under XWayland by default.
TEST(ClipboardRoute, FollowsTheWindowPlatform)
{
    using spectra::platform::clipboard_route;
    using spectra::platform::ClipboardRoute;
    // An X11 window on a Wayland session (XWayland): the app's own owner.
    EXPECT_EQ(clipboard_route(true, true, GLFW_PLATFORM_X11), ClipboardRoute::X11First);
    EXPECT_EQ(clipboard_route(false, true, GLFW_PLATFORM_X11), ClipboardRoute::X11First);
    // A native Wayland window (SPECTRA_WAYLAND_NATIVE): wl-copy.
    EXPECT_EQ(clipboard_route(true, true, GLFW_PLATFORM_WAYLAND), ClipboardRoute::WaylandFirst);
    // No window: by the session.
    EXPECT_EQ(clipboard_route(true, true, 0), ClipboardRoute::WaylandFirst);
    EXPECT_EQ(clipboard_route(false, true, 0), ClipboardRoute::X11First);
}

// The user's desktop: a Wayland session (WAYLAND_DISPLAY and DISPLAY set)
// without wl-copy, Spectra's window on XWayland.  Copy as Image went to
// wl-copy because WAYLAND_DISPLAY was set, and failed.
TEST_F(X11Clipboard, CopyAsImageFromAnXWaylandWindowWorksWithoutWlCopy)
{
    ScopedEnv wayland("WAYLAND_DISPLAY", "spectra-test-no-compositor");
    ScopedEnv no_tools("PATH", empty_path_dir().c_str());
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);   // as configure_glfw_platform() does
    ASSERT_TRUE(glfwInit());
    ASSERT_EQ(glfwGetPlatform(), GLFW_PLATFORM_X11);

    const std::string png = fake_png(150 * 1024);
    std::string       error;
    const bool        copied =
        spectra::platform::copy_image_to_clipboard(reinterpret_cast<const uint8_t*>(png.data()),
                                                   png.size(),
                                                   &error);
    EXPECT_TRUE(copied) << error;
    if (copied)
    {
        const auto pasted = paste_like_tk("image/png");
        ASSERT_TRUE(pasted.has_value()) << "another X11 app could not paste the copied image";
        EXPECT_TRUE(*pasted == png);
    }
    glfwTerminate();
}

    #endif   // GLFW >= 3.4

    #if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
// The in-app owner serves the app's text only on GLFW 3.4 (text_clipboard.cpp).
// The path ImGui::SetClipboardText takes in the app (Copy Data, Ctrl+Shift+D).
TEST_F(X11Clipboard, LargeCopyFromTheAppPastesInOtherX11Apps)
{
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
    ASSERT_TRUE(glfwInit());

    const std::string text = big_table(3 * 1024 * 1024);   // ~50k rows of 3 columns
    spectra::platform::set_clipboard_text(text.c_str());

    // GLFW answers selection requests only while its events are polled.
    std::optional<std::string> pasted;
    std::atomic<bool>          done{false};
    std::thread                reader(
        [&]
        {
            pasted = paste_like_tk();
            done   = true;
        });
    const auto deadline = Clock::now() + std::chrono::seconds(15);
    while (!done && Clock::now() < deadline)
    {
        glfwPollEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    reader.join();
    ASSERT_TRUE(pasted.has_value())
        << "another X11 app could not paste a " << text.size() / 1024 << " KB copy";
    EXPECT_EQ(pasted->size(), text.size());
    EXPECT_TRUE(*pasted == text);

    // Pasting inside Spectra (GLFW reads it back) still works.
    const char* own = glfwGetClipboardString(nullptr);
    ASSERT_NE(own, nullptr);
    EXPECT_EQ(std::strlen(own), text.size());

    // A later small copy takes the selection over; the server stops.
    spectra::platform::set_clipboard_text("small");
    for (int i = 0; i < 400 && spectra::platform::x11_clipboard_server_active(); ++i)
    {
        glfwPollEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_FALSE(spectra::platform::x11_clipboard_server_active());
    EXPECT_STREQ(glfwGetClipboardString(nullptr), "small");

    glfwTerminate();
}
    #endif   // GLFW >= 3.4

#else

TEST(X11Clipboard, NeedsX11AndGlfw)
{
    GTEST_SKIP() << "built without X11 headers or GLFW";
}

#endif
