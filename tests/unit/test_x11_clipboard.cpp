// Large text on the X11 clipboard: other apps must be able to paste it.
//
// The reader below behaves like Tk (clipboard_get): it reads at most 400 KB
// from one property and needs INCR for anything larger.  GLFW writes the whole
// text into one property, so a large Copy Data could not be pasted there.
// Needs an X display (xvfb-run); skips without one.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>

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
                   nitems * static_cast<unsigned long>(format / 8));
    if (data)
        XFree(data);
    return fits;
}

// Paste the CLIPBOARD as UTF8_STRING the way another X11 app does.
std::optional<std::string> paste_like_tk()
{
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return std::nullopt;
    const Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);
    const Atom clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    const Atom utf8      = XInternAtom(dpy, "UTF8_STRING", False);
    const Atom incr      = XInternAtom(dpy, "INCR", False);
    const Atom prop      = XInternAtom(dpy, "SPECTRA_TEST_PASTE", False);
    XConvertSelection(dpy, clipboard, utf8, prop, win, CurrentTime);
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

std::string big_table(size_t bytes)
{
    std::string s;
    s.reserve(bytes + 64);
    for (int row = 0; s.size() < bytes; ++row)
        s += std::to_string(row) + "\t" + std::to_string(row * 0.25) + "\t-1.5e-3\n";
    return s;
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
    static void SetUpTestSuite() { XInitThreads(); }
    void        SetUp() override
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

#else

TEST(X11Clipboard, NeedsX11AndGlfw)
{
    GTEST_SKIP() << "built without X11 headers or GLFW";
}

#endif
